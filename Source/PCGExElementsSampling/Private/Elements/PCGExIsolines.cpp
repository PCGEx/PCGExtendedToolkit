// Copyright 2026 Timothé Lapetite and contributors
// Released under the MIT license https://opensource.org/license/MIT/

#include "Elements/PCGExIsolines.h"

#include "PCGGraphExecutionStateInterface.h"
#include "PCGPin.h"
#include "Containers/PCGExManagedObjects.h"
#include "Core/PCGExSurfaceSamplingCommon.h"
#include "Data/PCGExDataTags.h"
#include "Data/PCGExPointIO.h"
#include "Data/PCGPointArrayData.h"
#include "Data/PCGSurfaceData.h"
#include "Helpers/PCGExMetaHelpers.h"
#include "Helpers/PCGSettingsHelpers.h"

#define LOCTEXT_NAMESPACE "PCGExIsolinesElement"
#define PCGEX_NAMESPACE Isolines

PCGEX_INITIALIZE_ELEMENT(Isolines)

namespace PCGExIsolines
{
	PCGEX_CTX_STATE(State_PrimingIsolineSurfaces)

	/** Resolves what the lines follow into the config's model. False, logged, when the attribute cannot be read. */
	bool BuildSource(FPCGExContext* InContext, const UPCGExIsolinesSettings* InSettings, FConfig& InOutConfig)
	{
		switch (InSettings->ScalarSource)
		{
		case EPCGExIsolineSource::Elevation:
			return true;
		case EPCGExIsolineSource::Attribute:
			{
				const FPCGAttributePropertyInputSelector& Selector = InSettings->SourceAttribute;
				if (Selector.GetSelection() == EPCGAttributePropertySelection::Attribute && Selector.GetAttributeName().IsNone())
				{
					PCGE_LOG_C(Error, GraphAndLog, InContext, LOCTEXT("MissingSourceAttribute", "Attribute is empty."));
					return false;
				}

				if (InOutConfig.Model.AddChannel(Selector) == INDEX_NONE)
				{
					PCGE_LOG_C(Error, GraphAndLog, InContext, FText::Format(
						LOCTEXT("InvalidSourceAttribute", "Attribute '{0}' is not an attribute or a point property of the projected point."),
						Selector.GetDisplayText()));
					return false;
				}
			}
			return true;
		default:
			PCGE_LOG_C(Error, GraphAndLog, InContext, LOCTEXT("UnknownSource", "Scalar Source holds a value this node does not know; pick it again."));
			return false;
		}
	}

	/** Checks the level settings and resolves the levels that do not depend on the samples. False, logged, on a bad setting. */
	bool BuildLevels(FPCGExContext* InContext, const UPCGExIsolinesSettings* InSettings, FConfig& InOutConfig)
	{
		// Every numeric check below also refuses NaN and infinity, which an override can bring in.
		const bool bValidIncrement = InSettings->LevelIncrement > 0 && FMath::IsFinite(InSettings->LevelIncrement);

		switch (InSettings->LevelMode)
		{
		case EPCGExIsolineLevelMode::Range:
			if (!bValidIncrement || !FMath::IsFinite(InSettings->RangeStart) || !FMath::IsFinite(InSettings->RangeEnd))
			{
				PCGE_LOG_C(Error, GraphAndLog, InContext, LOCTEXT("InvalidRange", "Start and End must be numbers, and Increment greater than 0."));
				return false;
			}

			if (!InOutConfig.Levels.InitRange(InSettings->RangeStart, InSettings->RangeEnd, InSettings->LevelIncrement))
			{
				PCGE_LOG_C(Error, GraphAndLog, InContext, LOCTEXT("TooManyRangeLevels", "Too many levels between Start and End: raise Increment."));
				return false;
			}
			return true;
		case EPCGExIsolineLevelMode::List:
			if (!InOutConfig.Levels.InitList(InSettings->LevelList))
			{
				PCGE_LOG_C(Error, GraphAndLog, InContext, LOCTEXT("TooManyListLevels", "Levels holds too many values."));
				return false;
			}

			if (InOutConfig.Levels.Num() == 0)
			{
				PCGE_LOG_C(Error, GraphAndLog, InContext, LOCTEXT("EmptyLevelList", "Levels holds no value to draw a line at."));
				return false;
			}
			return true;
		case EPCGExIsolineLevelMode::AutoIncrement:
			if (!bValidIncrement || !FMath::IsFinite(InSettings->LevelOffset))
			{
				PCGE_LOG_C(Error, GraphAndLog, InContext, LOCTEXT("InvalidAutoIncrement", "Offset must be a number, and Increment greater than 0."));
				return false;
			}
			return true;
		case EPCGExIsolineLevelMode::AutoCount:
			if (InSettings->LevelCount < 1 || InSettings->LevelCount > MaxLevels)
			{
				PCGE_LOG_C(Error, GraphAndLog, InContext, FText::Format(LOCTEXT("InvalidCount", "Count must be between 1 and {0}."), FText::AsNumber(MaxLevels)));
				return false;
			}
			return true;
		default:
			PCGE_LOG_C(Error, GraphAndLog, InContext, LOCTEXT("UnknownLevelMode", "Levels Mode holds a value this node does not know; pick it again."));
			return false;
		}
	}

	/** Checks every attribute name the settings turn on. False, logged, on the first that cannot be written or that
	 *  another output already uses. */
	bool ValidateOutputNames(FPCGExContext* InContext, const UPCGExIsolinesSettings* InSettings)
	{
		struct FNamedOutput
		{
			bool bUsed = false;
			FName Name = NAME_None;
			FText Label;
		};

		const FNamedOutput NamedOutputs[] = {
			{InSettings->bWriteLevel, InSettings->LevelAttributeName, LOCTEXT("LevelLabel", "Level")},
			{InSettings->bWriteLevelIndex, InSettings->LevelIndexAttributeName, LOCTEXT("LevelIndexLabel", "Level Index")},
			{InSettings->bWriteLineIndex, InSettings->LineIndexAttributeName, LOCTEXT("LineIndexLabel", "Line Index")},
			{InSettings->bUseMajorLevels, InSettings->MajorAttributeName, LOCTEXT("MajorLabel", "Major")},
			{InSettings->bWriteEnclosure, InSettings->EnclosureAttributeName, LOCTEXT("EnclosureLabel", "Enclosure")},
			{InSettings->bWriteSteepness, InSettings->SteepnessAttributeName, LOCTEXT("SteepnessLabel", "Steepness")},
			{InSettings->bWriteUphill, InSettings->UphillAttributeName, LOCTEXT("UphillLabel", "Uphill")},
			{InSettings->bWriteNormal, InSettings->NormalAttributeName, LOCTEXT("NormalLabel", "Normal")},
		};

		for (const FNamedOutput& NamedOutput : NamedOutputs)
		{
			if (!NamedOutput.bUsed)
			{
				continue;
			}

			if (!PCGExMetaHelpers::IsWritableAttributeName(NamedOutput.Name))
			{
				PCGE_LOG_C(Error, GraphAndLog, InContext, FText::Format(LOCTEXT("InvalidOutputName", "{0} is not a valid attribute name."), NamedOutput.Label));
				return false;
			}

			// Two outputs under one name would overwrite each other.
			for (const FNamedOutput* Earlier = NamedOutputs; Earlier != &NamedOutput; Earlier++)
			{
				if (Earlier->bUsed && Earlier->Name == NamedOutput.Name)
				{
					PCGE_LOG_C(Error, GraphAndLog, InContext, FText::Format(
						LOCTEXT("DuplicateOutputName", "{0} and {1} are both written to '{2}': give each its own attribute name."),
						Earlier->Label, NamedOutput.Label, FText::FromName(NamedOutput.Name)));
					return false;
				}
			}
		}

		return true;
	}
}

#pragma region UPCGExIsolinesSettings

bool UPCGExIsolinesSettings::IsPinUsedByNodeExecution(const UPCGPin* InPin) const
{
	if (bUnbounded && InPin && InPin->Properties.Label == PCGExIsolines::BoundingShapeLabel)
	{
		return false;
	}

	return Super::IsPinUsedByNodeExecution(InPin);
}

TArray<FPCGPinProperties> UPCGExIsolinesSettings::InputPinProperties() const
{
	TArray<FPCGPinProperties> PinProperties;

	{
		FPCGPinProperties& Pin = PinProperties.Emplace_GetRef(PCGExIsolines::SurfaceLabel, FPCGDataTypeInfoSurface::AsId());
		PCGEX_PIN_TOOLTIP("Surfaces to contour, such as a landscape.")
		PCGEX_PIN_STATUS(Required)
	}

	PCGEX_PIN_SPATIAL(PCGExIsolines::BoundingShapeLabel, "Lines are drawn inside this shape's bounds, or inside the shape itself with Clip to Bounding Shape. Without one, the component bounds are used unless Unbounded is on.", Normal)

	return PinProperties;
}

TArray<FPCGPinProperties> UPCGExIsolinesSettings::OutputPinProperties() const
{
	TArray<FPCGPinProperties> PinProperties;
	PCGEX_PIN_POINTS(PCGPinConstants::DefaultOutputLabel, "The lines: one path each, or one point data per surface in Merged.", Normal)
	return PinProperties;
}

#pragma endregion

#pragma region FPCGExIsolinesElement

void FPCGExIsolinesElement::GetDependenciesCrc(const FPCGGetDependenciesCrcParams& InParams, FPCGCrc& OutCrc) const
{
	FPCGCrc Crc;
	IPCGElement::GetDependenciesCrc(InParams, Crc);

	if (const UPCGExIsolinesSettings* Settings = Cast<UPCGExIsolinesSettings>(InParams.Settings))
	{
		bool bUnbounded = Settings->bUnbounded;
		PCGSettingsHelpers::GetOverrideValue(*InParams.InputData, Settings, GET_MEMBER_NAME_CHECKED(UPCGExIsolinesSettings, bUnbounded), Settings->bUnbounded, bUnbounded);
		const bool bBoundsConnected = InParams.InputData->GetInputsByPin(PCGExIsolines::BoundingShapeLabel).Num() > 0;

		if (!bUnbounded && !bBoundsConnected && InParams.ExecutionSource)
		{
			if (const UPCGData* SelfData = InParams.ExecutionSource->GetExecutionState().GetSelfData())
			{
				Crc.Combine(SelfData->GetOrComputeCrc(/*bFullDataCrc=*/false));
			}
		}
	}

	OutCrc = Crc;
}

bool FPCGExIsolinesElement::Boot(FPCGExContext* InContext) const
{
	if (!IPCGExElement::Boot(InContext))
	{
		return false;
	}

	PCGEX_CONTEXT_AND_SETTINGS(Isolines)

	// Every numeric check below also refuses NaN and infinity, which an override can bring in.
	if (!(Settings->Resolution > 0 && FMath::IsFinite(Settings->Resolution)))
	{
		PCGE_LOG(Error, GraphAndLog, LOCTEXT("InvalidResolution", "Resolution must be greater than 0."));
		return false;
	}

	if (!(Settings->PointExtents.X > 0 && Settings->PointExtents.Y > 0 && FMath::IsFinite(Settings->PointExtents.X) && FMath::IsFinite(Settings->PointExtents.Y)))
	{
		PCGE_LOG(Error, GraphAndLog, LOCTEXT("InvalidExtents", "Point Extents must be greater than 0 on X and Y."));
		return false;
	}

	switch (Settings->OutputMode)
	{
	case EPCGExIsolineOutputMode::Paths:
	case EPCGExIsolineOutputMode::Merged:
		break;
	default:
		PCGE_LOG(Error, GraphAndLog, LOCTEXT("UnknownOutputMode", "Output Mode holds a value this node does not know; pick it again."));
		return false;
	}

	switch (Settings->Orientation)
	{
	case EPCGExIsolineOrientation::None:
	case EPCGExIsolineOrientation::AlongLine:
	case EPCGExIsolineOrientation::AlongLineAndNormal:
		break;
	default:
		PCGE_LOG(Error, GraphAndLog, LOCTEXT("UnknownOrientation", "Orientation holds a value this node does not know; pick it again."));
		return false;
	}

	if (Settings->bUseMajorLevels && Settings->MajorEvery < 1)
	{
		PCGE_LOG(Error, GraphAndLog, LOCTEXT("InvalidMajorEvery", "Major Every must be 1 or more."));
		return false;
	}

	if (Settings->bUseMinLength && !(Settings->MinLength >= 0 && FMath::IsFinite(Settings->MinLength)))
	{
		PCGE_LOG(Error, GraphAndLog, LOCTEXT("InvalidMinLength", "Min Length must be 0 or more."));
		return false;
	}

	if (!PCGExIsolines::ValidateOutputNames(Context, Settings))
	{
		return false;
	}

	PCGEX_MAKE_SHARED(Config, PCGExIsolines::FConfig)
	Config->Source = Settings->ScalarSource;
	Config->Resolution = Settings->Resolution;
	Config->bAlignToLandscapeVertices = Settings->bAlignToLandscapeVertices;
	Config->LevelMode = Settings->LevelMode;
	Config->Increment = Settings->LevelIncrement;
	Config->Offset = Settings->LevelOffset;
	Config->Count = Settings->LevelCount;
	Config->bMarkMajor = Settings->bUseMajorLevels;
	Config->MajorEvery = Settings->MajorEvery;
	Config->bUseMinPointCount = Settings->bUseMinPointCount;
	Config->MinPointCount = Settings->MinPointCount;
	Config->bUseMinLength = Settings->bUseMinLength;
	Config->MinLength = Settings->MinLength;
	Config->bCutAtDomain = Settings->bCutAtBounds;
	Config->bClipToBoundingShape = Settings->bClipToBoundingShape;
	Config->OutputMode = Settings->OutputMode;
	Config->Orientation = Settings->Orientation;
	Config->bOutputSurfaceAttributes = Settings->bOutputSurfaceAttributes;
	Config->OutputPin = PCGPinConstants::DefaultOutputLabel;
	Config->PointExtents = Settings->PointExtents;
	Config->bWriteLevel = Settings->bWriteLevel;
	Config->LevelAttributeName = Settings->LevelAttributeName;
	Config->bWriteLevelIndex = Settings->bWriteLevelIndex;
	Config->LevelIndexAttributeName = Settings->LevelIndexAttributeName;
	Config->bWriteLineIndex = Settings->bWriteLineIndex;
	Config->LineIndexAttributeName = Settings->LineIndexAttributeName;
	Config->MajorAttributeName = Settings->MajorAttributeName;
	Config->bWriteEnclosure = Settings->bWriteEnclosure;
	Config->EnclosureAttributeName = Settings->EnclosureAttributeName;
	Config->bWriteSteepness = Settings->bWriteSteepness;
	Config->SteepnessAttributeName = Settings->SteepnessAttributeName;
	Config->bWriteUphill = Settings->bWriteUphill;
	Config->UphillAttributeName = Settings->UphillAttributeName;
	Config->bWriteNormal = Settings->bWriteNormal;
	Config->NormalAttributeName = Settings->NormalAttributeName;

	if (!PCGExIsolines::BuildSource(Context, Settings, *Config) || !PCGExIsolines::BuildLevels(Context, Settings, *Config))
	{
		return false;
	}

	Context->Config = Config;

	// Without a bounding shape, a bounded run falls back to the component bounds; no valid bounds means nothing to contour.
	const UPCGSpatialData* BoundingShape = nullptr;
	FBox BoundingShapeBounds(EForceInit::ForceInit);
	bool bNoOperation = false;

	if (!Settings->bUnbounded)
	{
		bool bUnionWasCreated = false;
		BoundingShape = PCGSettingsHelpers::ComputeBoundingShape(Context, PCGExIsolines::BoundingShapeLabel, bUnionWasCreated);
		if (BoundingShape)
		{
			if (bUnionWasCreated)
			{
				Context->ManagedObjects->Add(const_cast<UPCGSpatialData*>(BoundingShape));
			}

			BoundingShapeBounds = BoundingShape->GetBounds();
		}

		bNoOperation = !BoundingShapeBounds.IsValid;
	}
	else if (!Context->InputData.GetInputsByPin(PCGExIsolines::BoundingShapeLabel).IsEmpty())
	{
		PCGE_LOG(Verbose, LogOnly, LOCTEXT("BoundsIgnored", "The Bounding Shape input is ignored because Unbounded is on."));
	}

	const bool bMerged = Config->OutputMode == EPCGExIsolineOutputMode::Merged;
	const TArray<FPCGTaggedData> Inputs = Context->InputData.GetInputsByPin(PCGExIsolines::SurfaceLabel);
	int32 OutputIndex = 0;

	for (const FPCGTaggedData& TaggedData : Inputs)
	{
		const UPCGSurfaceData* Surface = Cast<UPCGSurfaceData>(TaggedData.Data);
		if (!Surface)
		{
			continue;
		}

		PCGEX_MAKE_SHARED(Job, PCGExIsolines::FSurfaceJob)
		Job->Config = Config;
		Job->Surface = Surface;
		Job->BoundingShape = BoundingShape;
		Job->Tags = TaggedData.Tags;

		if (bMerged)
		{
			// Every surface gets an output in Merged, empty when no line crosses it.
			const TSharedPtr<PCGExData::FPointIO> Output = PCGExData::NewPointIO(Context, PCGPinConstants::DefaultOutputLabel, OutputIndex++);
			if (!Output->InitializeOutput<UPCGPointArrayData>(PCGExData::EIOInit::New))
			{
				return false;
			}

			Job->InitializeOutputData(Output);
			Output->bAllowEmptyOutput = true;
			Output->Tags->Append(TaggedData.Tags);
			Job->Outputs.Add(Output);
		}

		if (!bNoOperation)
		{
			const FBox Domain = PCGExSurfaceSampling::GetDomain(Surface, BoundingShapeBounds);
			if (!Domain.IsValid && !Surface->IsBounded())
			{
				PCGE_LOG(Warning, GraphAndLog, LOCTEXT("UnboundedSurface", "A surface has no bounds of its own: turn Unbounded off so it is contoured inside the Bounding Shape or the component bounds."));
			}
			else
			{
				Job->Prepare(Context, Domain);
			}
		}

		Context->Jobs.Add(Job);
	}

	if (Context->Jobs.IsEmpty())
	{
		PCGEX_LOG_MISSING_INPUT(Context, LOCTEXT("NoSurface", "No surface to contour."))
		return false;
	}

	return true;
}

bool FPCGExIsolinesElement::AdvanceWork(FPCGExContext* InContext, const UPCGExSettings* InSettings) const
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FPCGExIsolinesElement::AdvanceWork);

	PCGEX_CONTEXT_AND_SETTINGS(Isolines)
	PCGEX_EXECUTION_CHECK

	PCGEX_ON_INITIAL_EXECUTION
	{
		Context->SetState(PCGExIsolines::State_PrimingIsolineSurfaces);

		// In editor, landscape cache entries are only created on the game thread: the surface schedules that, we wait.
		TArray<FPCGTaskId> PrimingTasks;
		for (const TSharedPtr<PCGExIsolines::FSurfaceJob>& Job : Context->Jobs)
		{
			if (Job->IsPrepared())
			{
				PrimingTasks.Append(Job->Surface->PrepareForSpatialQuery(Context, Job->GetQueryBounds()));
			}
		}

		if (!PrimingTasks.IsEmpty())
		{
			Context->DynamicDependencies.Append(PrimingTasks);
			Context->bIsPaused = true;
			return false;
		}
	}

	PCGEX_ON_STATE(PCGExIsolines::State_PrimingIsolineSurfaces)
	{
		Context->SetState(PCGExCommon::States::State_WaitingOnAsyncWork);

		bool bAnyPrepared = false;
		for (const TSharedPtr<PCGExIsolines::FSurfaceJob>& Job : Context->Jobs)
		{
			bAnyPrepared |= Job->IsPrepared();
		}

		// A group with no work never ends: only start one when a surface has something to contour.
		if (bAnyPrepared)
		{
			PCGEX_ASYNC_GROUP_CHKD_RET(Context->GetTaskManager(), ContourSurfaces, true)

			const TWeakPtr<FPCGContextHandle> WeakHandle = Context->GetWeakSelfHandle();
			for (int32 i = 0; i < Context->Jobs.Num(); i++)
			{
				if (!Context->Jobs[i]->IsPrepared())
				{
					continue;
				}

				ContourSurfaces->AddSimpleCallback([WeakHandle, Index = i]()
				{
					FPCGContext::FSharedContext<FPCGExIsolinesContext> SharedContext(WeakHandle);
					FPCGExIsolinesContext* SharedCtx = SharedContext.Get();
					if (!SharedCtx)
					{
						return;
					}

					SharedCtx->Jobs[Index]->Run(SharedCtx);
				});
			}

			ContourSurfaces->StartSimpleCallbacks();
		}
	}

	PCGEX_ON_ASYNC_STATE_READY(PCGExCommon::States::State_WaitingOnAsyncWork)
	{
		TSet<FName> MissingAttributes;
		bool bAnyDomainHoldsNoNode = false;
		for (const TSharedPtr<PCGExIsolines::FSurfaceJob>& Job : Context->Jobs)
		{
			MissingAttributes.Append(Job->MissingAttributes);
			bAnyDomainHoldsNoNode |= Job->bDomainHoldsNoNode;
			for (const TSharedPtr<PCGExData::FPointIO>& Output : Job->Outputs)
			{
				if (Output)
				{
					(void)Output->StageOutput(Context);
				}
			}
		}

		if (bAnyDomainHoldsNoNode)
		{
			PCGE_LOG(Warning, GraphAndLog, LOCTEXT("NoLatticeNode", "No lattice node falls inside the bounds of a surface, so no line was drawn there: lower Resolution or turn Cut at Bounds on."));
		}

		if (!MissingAttributes.IsEmpty() && !Context->bQuietMissingAttributeError)
		{
			TArray<FString> Names;
			for (const FName& Name : MissingAttributes)
			{
				Names.Add(Name.ToString());
			}

			PCGE_LOG(Warning, GraphAndLog, FText::Format(LOCTEXT("MissingAttributes", "Not found on the surface, or not numeric (read as 0): {0}"), FText::FromString(FString::Join(Names, TEXT(", ")))));
		}

		Context->Done();
	}

	return Context->TryComplete();
}

#pragma endregion

#undef LOCTEXT_NAMESPACE
#undef PCGEX_NAMESPACE
