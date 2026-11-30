// Copyright 2026 Timothé Lapetite and contributors
// Released under the MIT license https://opensource.org/license/MIT/

#include "Elements/Bounds/PCGExPointsToTextureFrame.h"

#include "PCGParamData.h"
#include "PCGPin.h"
#include "CompGeom/FitOrientedBox2.h"
#include "Data/PCGBasePointData.h"
#include "Metadata/PCGMetadata.h"
#include "Metadata/PCGMetadataAttributeTpl.h"

#include "Containers/PCGExManagedObjects.h"
#include "Data/PCGExPointElements.h"
#include "Math/PCGExMathBounds.h"

#define LOCTEXT_NAMESPACE "PCGExPointsToTextureFrameElement"
#define PCGEX_NAMESPACE PointsToTextureFrame

#pragma region PCGExPointsToTextureFrame

namespace PCGExPointsToTextureFrame
{
	/** Outputs InValue on InLabel, as a new attribute set holding one row of one attribute named after the pin. */
	template <typename T>
	void StageValue(FPCGExContext* InContext, const FName InLabel, const T& InValue)
	{
		UPCGParamData* ParamData = InContext->ManagedObjects->New<UPCGParamData>();
		check(ParamData && ParamData->Metadata);

		FPCGMetadataAttribute<T>* Attribute = ParamData->Metadata->CreateAttribute<T>(InLabel, InValue, /*bAllowsInterpolation=*/false, /*bOverrideParent=*/false);
		check(Attribute);

		// An override pin reads a row, not the attribute's default value.
		Attribute->SetValue(ParamData->Metadata->AddEntry(), InValue);

		InContext->StageOutput(ParamData, InLabel, PCGExData::EStaging::Managed);
	}
}

#pragma endregion

#pragma region UPCGExPointsToTextureFrameSettings

TArray<FPCGPinProperties> UPCGExPointsToTextureFrameSettings::InputPinProperties() const
{
	TArray<FPCGPinProperties> PinProperties;
	PCGEX_PIN_POINTS(PCGPinConstants::DefaultInputLabel, "Points to frame. Several inputs are fitted together, as one frame.", Required)
	return PinProperties;
}

TArray<FPCGPinProperties> UPCGExPointsToTextureFrameSettings::OutputPinProperties() const
{
	TArray<FPCGPinProperties> PinProperties;

	// Same order as the override pins of a texture generator, so the wires run straight.
	{
		FPCGPinProperties& Pin = PinProperties.Emplace_GetRef(PCGExPointsToTextureFrame::OutputElementsXLabel, FPCGDataTypeInfoParam::AsId());
		PCGEX_PIN_TOOLTIP("Element count along the frame's X axis.")
		Pin.AllowedTypes.CustomSubtype = static_cast<int32>(EPCGMetadataTypes::Integer32);
	}

	{
		FPCGPinProperties& Pin = PinProperties.Emplace_GetRef(PCGExPointsToTextureFrame::OutputElementsYLabel, FPCGDataTypeInfoParam::AsId());
		PCGEX_PIN_TOOLTIP("Element count along the frame's Y axis.")
		Pin.AllowedTypes.CustomSubtype = static_cast<int32>(EPCGMetadataTypes::Integer32);
	}

	{
		FPCGPinProperties& Pin = PinProperties.Emplace_GetRef(PCGExPointsToTextureFrame::OutputTransformLabel, FPCGDataTypeInfoParam::AsId());
		PCGEX_PIN_TOOLTIP("Transform of a texture covering the frame: its center, its yaw, and half its size as scale.")
		Pin.AllowedTypes.CustomSubtype = static_cast<int32>(EPCGMetadataTypes::Transform);
	}

	return PinProperties;
}

PCGEX_INITIALIZE_ELEMENT(PointsToTextureFrame)

#pragma endregion

#pragma region FPCGExPointsToTextureFrameElement

bool FPCGExPointsToTextureFrameElement::AdvanceWork(FPCGExContext* InContext, const UPCGExSettings* InSettings) const
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FPCGExPointsToTextureFrameElement::Execute);

	PCGEX_CONTEXT()
	PCGEX_SETTINGS(PointsToTextureFrame)
	PCGEX_EXECUTION_CHECK

	TArray<const UPCGBasePointData*> Sources;
	int32 NumPoints = 0;
	for (const FPCGTaggedData& TaggedData : Context->InputData.GetInputsByPin(PCGPinConstants::DefaultInputLabel))
	{
		const UPCGBasePointData* PointData = Cast<UPCGBasePointData>(TaggedData.Data);
		if (!PointData || PointData->GetNumPoints() <= 0)
		{
			continue;
		}

		Sources.Add(PointData);
		NumPoints += PointData->GetNumPoints();
	}

	if (NumPoints <= 0)
	{
		PCGEX_LOG_INVALID_INPUT(Context, LOCTEXT("NoPoints", "No points to frame; nothing is output."))
		Context->Done();
		return Context->TryComplete();
	}

	TArray<FVector2D> Positions;
	Positions.Reserve(NumPoints);
	for (const UPCGBasePointData* PointData : Sources)
	{
		const TConstPCGValueRange<FTransform> Transforms = PointData->GetConstTransformValueRange();
		for (const FTransform& Transform : Transforms)
		{
			Positions.Emplace(Transform.GetLocation());
		}
	}

	FVector2D AxisX = UE::Geometry::FitOrientedBox2Points<double>(TArrayView<const FVector2D>(Positions)).UnitAxisX;

	// The fitted rectangle is the same under any quarter turn: keep the one closest to world X.
	if (FMath::Abs(AxisX.X) < FMath::Abs(AxisX.Y))
	{
		AxisX = FVector2D(AxisX.Y, -AxisX.X);
	}
	if (AxisX.X < 0)
	{
		AxisX = -AxisX;
	}

	const FQuat Rotation(FVector::UpVector, FMath::Atan2(AxisX.Y, AxisX.X));
	const FTransform FrameInverse = FTransform(Rotation).Inverse();

	// Only the orientation comes from the fit: the box itself has to hold the point bounds.
	FBox Box(ForceInit);
	for (const UPCGBasePointData* PointData : Sources)
	{
		const int32 Num = PointData->GetNumPoints();
		for (int32 Index = 0; Index < Num; ++Index)
		{
			Box += PCGExMath::GetPointBounds(PCGExData::FConstPoint(PointData, Index), Settings->BoundsSource, FrameInverse);
		}
	}

	FVector2D HalfSize = FVector2D(Box.GetExtent()) + Settings->BoundsExpansion;

	// Written this way so a NaN fails too.
	if (!(HalfSize.X > UE_KINDA_SMALL_NUMBER && HalfSize.Y > UE_KINDA_SMALL_NUMBER))
	{
		PCGEX_LOG_INVALID_INPUT(Context, LOCTEXT("NoArea", "The frame has no area once Bounds Expansion is applied; nothing is output."))
		Context->Done();
		return Context->TryComplete();
	}

	// An override can go under the property's own clamp.
	const int32 MaxElements = FMath::Max(1, Settings->MaxElements);
	FIntPoint NumElements(MaxElements, MaxElements);

	switch (Settings->Aspect)
	{
	case EPCGExTextureFrameAspect::BestFit:
		if (!Settings->bDesiredTexels)
		{
			const int32 ShortElements = FMath::Max(1, FMath::RoundToInt32(MaxElements * (HalfSize.GetMin() / HalfSize.GetMax())));
			if (HalfSize.X < HalfSize.Y)
			{
				NumElements.X = ShortElements;
			}
			else
			{
				NumElements.Y = ShortElements;
			}
		}
		break;
	case EPCGExTextureFrameAspect::Square:
		HalfSize = FVector2D(HalfSize.GetMax());
		break;
	default:
		ensureMsgf(false, TEXT("Unresolvable EPCGExTextureFrameAspect (%d)"), static_cast<int32>(Settings->Aspect));
		return Context->CancelExecution(TEXT("Unresolvable aspect mode."));
	}

	if (Settings->bDesiredTexels)
	{
		// Square texels, coarser once the long side would need more than Max Elements or when an override is <= 0.
		const double TexelSize = FMath::Max(Settings->DesiredTexelSize, 2.0 * HalfSize.GetMax() / MaxElements);

		// The tolerance keeps a side that already spans a whole count of texels from gaining one.
		NumElements.X = FMath::Clamp(FMath::CeilToInt32(2.0 * HalfSize.X / TexelSize - UE_DOUBLE_SMALL_NUMBER), 1, MaxElements);
		NumElements.Y = FMath::Clamp(FMath::CeilToInt32(2.0 * HalfSize.Y / TexelSize - UE_DOUBLE_SMALL_NUMBER), 1, MaxElements);

		// Grown around its center to whole texels.
		HalfSize = FVector2D(NumElements) * (0.5 * TexelSize);
	}

	// A texture data's transform maps the [-1, 1] square onto the world, so its scale is half the frame's size.
	const FTransform TextureTransform(Rotation, Rotation.RotateVector(Box.GetCenter()), FVector(HalfSize.X, HalfSize.Y, 1.0));

	PCGExPointsToTextureFrame::StageValue<FTransform>(Context, PCGExPointsToTextureFrame::OutputTransformLabel, TextureTransform);
	PCGExPointsToTextureFrame::StageValue<int32>(Context, PCGExPointsToTextureFrame::OutputElementsXLabel, NumElements.X);
	PCGExPointsToTextureFrame::StageValue<int32>(Context, PCGExPointsToTextureFrame::OutputElementsYLabel, NumElements.Y);

	Context->Done();
	return Context->TryComplete();
}

#pragma endregion

#undef LOCTEXT_NAMESPACE
#undef PCGEX_NAMESPACE
