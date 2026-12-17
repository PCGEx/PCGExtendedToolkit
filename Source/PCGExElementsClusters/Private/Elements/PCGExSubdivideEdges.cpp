// Copyright 2026 Timothé Lapetite and contributors
// Released under the MIT license https://opensource.org/license/MIT/

#include "Elements/PCGExSubdivideEdges.h"

#include "PCGExBlendingCommon.h"
#include "PCGParamData.h"
#include "Clusters/PCGExCluster.h"
#include "Clusters/PCGExClusterCommon.h"
#include "Containers/PCGExScopedContainers.h"
#include "Core/PCGExFilterTypeSets.h"
#include "Core/PCGExPointFilter.h"
#include "Data/PCGExData.h"
#include "Data/PCGExPointIO.h"
#include "Details/PCGExSettingsDetails.h"
#include "Factories/PCGExFactories.h"
#include "Graphs/PCGExGraph.h"
#include "Graphs/PCGExGraphBuilder.h"
#include "Graphs/PCGExGraphCommon.h"
#include "Graphs/PCGExSubGraph.h"
#include "Helpers/PCGExMetaHelpers.h"
#include "Helpers/PCGExPointArrayDataHelpers.h"
#include "Helpers/PCGExRandomHelpers.h"
#include "Metadata/PCGMetadata.h"
#include "Paths/PCGExPathsCommon.h"
#include "SubPoints/DataBlending/PCGExSubPointsBlendInterpolate.h"

#define LOCTEXT_NAMESPACE "PCGExSubdivideEdges"
#define PCGEX_NAMESPACE SubdivideEdges

#pragma region UPCGExSubdivideEdgesSettings

PCGEX_SETTING_VALUE_IMPL(UPCGExSubdivideEdgesSettings, SubdivisionAmount, double, AmountInput, SubdivisionAmount, SubdivideMethod == EPCGExSubdivideMode::Count ? Count : Distance)

#if WITH_EDITOR
void UPCGExSubdivideEdgesSettings::PostInitProperties()
{
	if (!HasAnyFlags(RF_ClassDefaultObject) && IsInGameThread())
	{
		if (!Blending)
		{
			Blending = NewObject<UPCGExSubPointsBlendInterpolate>(this, TEXT("Blending"));
		}
	}
	Super::PostInitProperties();
}
#endif

TArray<FPCGPinProperties> UPCGExSubdivideEdgesSettings::InputPinProperties() const
{
	TArray<FPCGPinProperties> PinProperties = Super::InputPinProperties();
	PCGEX_PIN_FILTERS(PCGExClusters::Labels::SourceEdgeFiltersLabel, "Which edges are subdivided. Every edge is when nothing is connected.", Normal)
	PCGEX_PIN_OPERATION_OVERRIDES(PCGExBlending::Labels::SourceOverridesBlendingOps)
	return PinProperties;
}

// Both decided per vtx group once the subdivision counts are known: untouched groups are forwarded as they came.
PCGExData::EIOInit UPCGExSubdivideEdgesSettings::GetMainOutputInitMode() const
{
	return PCGExData::EIOInit::NoInit;
}

PCGExData::EIOInit UPCGExSubdivideEdgesSettings::GetEdgeOutputInitMode() const
{
	return PCGExData::EIOInit::NoInit;
}

#pragma endregion

#pragma region FPCGExSubdivideEdgesElement

PCGEX_INITIALIZE_ELEMENT(SubdivideEdges)
PCGEX_ELEMENT_BATCH_EDGE_IMPL_ADV(SubdivideEdges)

bool FPCGExSubdivideEdgesElement::Boot(FPCGExContext* InContext) const
{
	if (!FPCGExClustersProcessorElement::Boot(InContext))
	{
		return false;
	}

	PCGEX_CONTEXT_AND_SETTINGS(SubdivideEdges)

	if (Settings->bFlagSubVtx)
	{
		PCGEX_VALIDATE_NAME(Settings->SubVtxFlagName)
	}
	if (Settings->bWriteAlpha)
	{
		PCGEX_VALIDATE_NAME(Settings->AlphaAttributeName)
	}
	if (Settings->bFlagSubEdges)
	{
		PCGEX_VALIDATE_NAME(Settings->SubEdgeFlagName)
	}

	PCGEX_FWD(GraphBuilderDetails)

	PCGEX_BIND_INSTANCED_FACTORY(Blending, UPCGExSubPointsBlendInstancedFactory, PCGExBlending::Labels::SourceOverridesBlendingOps)

	PCGExFactories::GetInputFactories(Context, PCGExClusters::Labels::SourceEdgeFiltersLabel, Context->EdgeFilterFactories, PCGExFactories::ClusterEdgeFilters(), false);

	return true;
}

bool FPCGExSubdivideEdgesElement::AdvanceWork(FPCGExContext* InContext, const UPCGExSettings* InSettings) const
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FPCGExSubdivideEdgesElement::Execute);

	PCGEX_CONTEXT_AND_SETTINGS(SubdivideEdges)
	PCGEX_EXECUTION_CHECK
	PCGEX_ON_INITIAL_EXECUTION
	{
		if (!Context->StartProcessingClusters(
			[](const TSharedPtr<PCGExData::FPointIOTaggedEntries>& Entries)
			{
				return true;
			},
			[&](const TSharedPtr<PCGExClusterMT::IBatch>& NewBatch)
			{
				NewBatch->EdgeFilterFactories = &Context->EdgeFilterFactories;
			}))
		{
			return Context->CancelExecution(TEXT("Could not build any clusters."));
		}
	}

	PCGEX_CLUSTER_BATCH_PROCESSING(PCGExGraphs::States::State_ReadyToCompile)
	if (!Context->CompileGraphBuilders(true, PCGExCommon::States::State_Done))
	{
		return false;
	}

	// Compiled edges are staged by CompileGraphBuilders; this stages the vtx, and the edges of forwarded groups.
	Context->OutputBatches();
	Context->OutputPointsAndEdges();

	return Context->TryComplete();
}

#pragma endregion

namespace PCGExSubdivideEdges
{
#pragma region FProcessor

	bool FProcessor::Process(const TSharedPtr<PCGExMT::FTaskManager>& InTaskManager)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(PCGExSubdivideEdges::Process);

		// Must be set before process for filters
		EdgeDataFacade->bSupportsScopedGet = Context->bScopedAttributeGet;

		if (!IProcessor::Process(InTaskManager))
		{
			return false;
		}

		if (!DirectionSettings.InitFromParent(ExecutionContext, GetParentBatch<FBatch>()->DirectionSettings, EdgeDataFacade))
		{
			return false;
		}

		if (Settings->SubdivideMethod == EPCGExSubdivideMode::Manhattan)
		{
			ManhattanDetails = Settings->ManhattanDetails;
			if (!ManhattanDetails.Init(Context, EdgeDataFacade))
			{
				return false;
			}

			bIsManhattan = true;
		}
		else
		{
			AmountGetter = Settings->GetValueSettingSubdivisionAmount();
			if (!AmountGetter->Init(EdgeDataFacade))
			{
				return false;
			}
		}

		bUseCount = Settings->SubdivideMethod == EPCGExSubdivideMode::Count;

		// Default-constructed, not uninitialized: a cancelled first pass leaves records it never reached.
		Subdivisions.SetNum(NumEdges);

		StartParallelLoopForEdges();

		return true;
	}

	void FProcessor::PrepareLoopScopesForEdges(const TArray<PCGExMT::FScope>& Loops)
	{
		if (bIsManhattan)
		{
			ManhattanPositions = MakeShared<PCGExMT::TScopedArray<FVector>>(Loops);

			// ComputeSubdivisions reserves an exact size on each call: without headroom that is one reallocation per edge.
			for (int32 i = 0; i < Loops.Num(); i++)
			{
				ManhattanPositions->Arrays[i]->Reserve(Loops[i].Count * 2);
			}
		}
	}

	void FProcessor::ProcessEdges(const PCGExMT::FScope& Scope)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(PCGExSubdivideEdges::ProcessEdges);

		EdgeDataFacade->Fetch(Scope);
		FilterEdgeScope(Scope);

		const TArray<PCGExGraphs::FEdge>& ClusterEdges = *Cluster->Edges;
		const TConstPCGValueRange<FTransform>& VtxTransforms = Cluster->VtxTransforms;

		const EPCGExTruncateMode TruncateMode = Settings->TruncateMethod;
		const bool bRedistributeEvenly = Settings->bRedistributeEvenly;

		TArray<FVector>* Positions = bIsManhattan ? ManhattanPositions->Get(Scope).Get() : nullptr;

		PCGEX_SCOPE_LOOP(Index)
		{
			// Sorted as a copy: the cluster's edges can be shared with other consumers of a cached cluster.
			PCGExGraphs::FEdge Edge = ClusterEdges[Index];

			FSubdivision& Sub = Subdivisions[Index];

			if (!EdgeFilterCache[Index])
			{
				continue;
			}

			Sub.bReversed = DirectionSettings.SortEndpoints(Cluster.Get(), Edge);

			const FVector From = VtxTransforms[Edge.Start].GetLocation();
			const FVector To = VtxTransforms[Edge.End].GetLocation();

			Sub.Dist = FVector::Distance(From, To);

			// Endpoints closer than the end tolerance: any new vtx would sit on one of them.
			if (Sub.Dist <= PCGExSubdivision::EndTolerance)
			{
				continue;
			}

			if (bIsManhattan)
			{
				Sub.PositionsScope = Scope.LoopIndex;
				Sub.PositionsStart = Positions->Num();

				// ComputeSubdivisions accumulates onto its distance argument, so Dist becomes the
				// staircase length the Alpha output divides by -- not the straight-line distance.
				Sub.Dist = 0;
				Sub.NumSubdivisions = ManhattanDetails.ComputeSubdivisions(From, To, Edge.PointIndex, *Positions, Sub.Dist);

				continue;
			}

			// End guard on: a vtx on top of the end vtx would leave a zero-length edge behind.
			const PCGExSubdivision::FLinear Linear = PCGExSubdivision::ResolveLinear(Sub.Dist, AmountGetter->Read(Edge.PointIndex), bUseCount, bRedistributeEvenly, TruncateMode, true);
			Sub.NumSubdivisions = Linear.Num;
			Sub.StepSize = Linear.StepSize;
			Sub.StartOffset = Linear.StartOffset;
		}
	}

	void FProcessor::OnEdgesProcessingComplete()
	{
		// Offsets wrap once the total passes int32: the batch rejects the whole vtx group in that case and never reads them.
		for (FSubdivision& Sub : Subdivisions)
		{
			Sub.OutStart = static_cast<int32>(NumSubVtx);
			NumSubVtx += Sub.NumSubdivisions;
		}
	}

	void FProcessor::CompleteWork()
	{
		StartParallelLoopForRange(NumEdges);
	}

	void FProcessor::ProcessRange(const PCGExMT::FScope& Scope)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(PCGExSubdivideEdges::ProcessRange);

		const TArray<PCGExGraphs::FEdge>& ClusterEdges = *Cluster->Edges;
		const int32 EdgeIOIndex = EdgeDataFacade->Source->IOIndex;

		// Existing vtx sit at their input index in the output; this pass only ever writes the new ones.
		TPCGValueRange<FTransform> OutTransforms = VtxDataFacade->GetOut()->GetTransformValueRange(false);
		TPCGValueRange<int32> OutSeeds = VtxDataFacade->GetOut()->GetSeedValueRange(false);

		PCGEX_SCOPE_LOOP(Index)
		{
			const FSubdivision& Sub = Subdivisions[Index];
			const PCGExGraphs::FEdge& Edge = ClusterEdges[Index];

			// Each edge owns one row plus one per new vtx.
			const int32 Row = Index + Sub.OutStart;
			const int32 GraphEdgeIndex = EdgeOffset + Row;
			const int32 ParentPointIndex = Edge.PointIndex;
			const int32 NumSubs = Sub.NumSubdivisions;

			if (NumSubs == 0)
			{
				OutEdges[Row] = PCGExGraphs::FEdge(GraphEdgeIndex, Edge.Start, Edge.End, ParentPointIndex, EdgeIOIndex);
				OutSubEdgeMask[Row] = 0;
				continue;
			}

			const int32 FromIndex = static_cast<int32>(Sub.bReversed ? Edge.End : Edge.Start);
			const int32 ToIndex = static_cast<int32>(Sub.bReversed ? Edge.Start : Edge.End);

			const FVector From = OutTransforms[FromIndex].GetLocation();
			const FVector To = OutTransforms[ToIndex].GetLocation();

			const FVector* ManhattanSubdivs = bIsManhattan ? ManhattanPositions->Arrays[Sub.PositionsScope]->GetData() + Sub.PositionsStart : nullptr;

			// Linear only, where Dist is the edge length the first pass kept above the end tolerance.
			const FVector Dir = ManhattanSubdivs ? FVector::ZeroVector : (To - From) / Sub.Dist;

			PCGExPaths::FPathMetrics Metrics = PCGExPaths::FPathMetrics(From);

			const int32 SubStart = VtxOffset + Sub.OutStart;
			for (int32 s = 0; s < NumSubs; s++)
			{
				const int32 SubIndex = SubStart + s;

				const FVector Position = ManhattanSubdivs ? ManhattanSubdivs[s] : From + Dir * (Sub.StartOffset + s * Sub.StepSize);
				OutTransforms[SubIndex].SetLocation(Position);

				const double Alpha = Metrics.Add(Position) / Sub.Dist;

				if (FlagWriter)
				{
					FlagWriter->SetValue(SubIndex, true);
				}
				if (AlphaWriter)
				{
					AlphaWriter->SetValue(SubIndex, Alpha);
				}
			}

			Metrics.Add(To);

			PCGExData::FScope SubScope = VtxDataFacade->GetOutScope(SubStart, NumSubs);
			SubBlending->ProcessSubPoints(VtxDataFacade->GetOutPoint(FromIndex), VtxDataFacade->GetOutPoint(ToIndex), SubScope, Metrics);

			for (int32 s = 0; s < NumSubs; s++)
			{
				OutSeeds[SubStart + s] = PCGExRandomHelpers::ComputeSpatialSeed(OutTransforms[SubStart + s].GetLocation());
			}

			// Rows chain Start -> End as the input edge stored them, whichever end the vtx were laid from.
			uint32 Prev = Edge.Start;
			for (int32 k = 0; k < NumSubs; k++)
			{
				const uint32 Next = static_cast<uint32>(SubStart + (Sub.bReversed ? NumSubs - 1 - k : k));
				OutEdges[Row + k] = PCGExGraphs::FEdge(GraphEdgeIndex + k, Prev, Next, ParentPointIndex, EdgeIOIndex);
				OutSubEdgeMask[Row + k] = 1;
				Prev = Next;
			}

			OutEdges[Row + NumSubs] = PCGExGraphs::FEdge(GraphEdgeIndex + NumSubs, Prev, Edge.End, ParentPointIndex, EdgeIOIndex);
			OutSubEdgeMask[Row + NumSubs] = 1;
		}
	}

	void FProcessor::OnRangeProcessingComplete()
	{
		// Nothing reads these past this point, and the compile that follows is the memory-heavy part.
		ReleaseWorkingData();
	}

	void FProcessor::ReleaseWorkingData()
	{
		Subdivisions.Empty();
		ManhattanPositions.Reset();
		SubBlending.Reset();
		FlagWriter.Reset();
		AlphaWriter.Reset();
	}

	void FProcessor::Cleanup()
	{
		TProcessor<FPCGExSubdivideEdgesContext, UPCGExSubdivideEdgesSettings>::Cleanup();
		ReleaseWorkingData();
	}

#pragma endregion

#pragma region FBatch

	void FBatch::RegisterBuffersDependencies(PCGExData::FFacadePreloader& FacadePreloader)
	{
		TBatch<FProcessor>::RegisterBuffersDependencies(FacadePreloader);
		DirectionSettings.RegisterBuffersDependencies(ExecutionContext, FacadePreloader);
	}

	void FBatch::OnProcessingPreparationComplete()
	{
		PCGEX_TYPED_CONTEXT_AND_SETTINGS(SubdivideEdges)

		DirectionSettings = Settings->DirectionSettings;

		if (!DirectionSettings.Init(ExecutionContext, VtxDataFacade, Context->GetEdgeSortingRules()))
		{
			bIsBatchValid = false;
			return;
		}

		TBatch<FProcessor>::OnProcessingPreparationComplete();
	}

	void FBatch::CompleteWork()
	{
		if (!bIsBatchValid)
		{
			return;
		}

		PCGEX_CHECK_WORK_HANDLE_VOID

		const int32 NumInVtx = VtxDataFacade->GetNum(PCGExData::EIOSide::In);

		int64 NumNewVtx = 0;
		int64 NumOutEdges = 0;

		for (int32 i = 0; i < Processors.Num(); i++)
		{
			const TSharedRef<FProcessor> P = GetProcessorRef<FProcessor>(i);
			if (!P->bIsProcessorValid)
			{
				continue;
			}

			NumNewVtx += P->NumSubVtx;
			NumOutEdges += P->NumEdges + P->NumSubVtx;
		}

		if (NumNewVtx == 0)
		{
			Passthrough();
			return;
		}

		if (NumInVtx + NumNewVtx > MAX_int32 || NumOutEdges > MAX_int32)
		{
			PCGE_LOG_C(Error, GraphAndLog, ExecutionContext, FText::Format(FTEXT("Subdivide Edges aborted on a cluster: {0} new vtx exceed the point count limit. Check the subdivision amount."), FText::AsNumber(NumNewVtx)));
			bIsBatchValid = false;
			return;
		}

		TArray<PCGExGraphs::FEdge> OutEdges;
		if (!PrepareOutput(static_cast<int32>(NumNewVtx), static_cast<int32>(NumOutEdges), OutEdges))
		{
			VtxDataFacade->Source->InitializeOutput(PCGExData::EIOInit::NoInit);
			bIsBatchValid = false;
			return;
		}

		// Blocks until every processor has written its vtx and its rows.
		TBatch<FProcessor>::CompleteWork();

		SubBlending.Reset();

		PCGEX_CHECK_WORK_HANDLE_VOID

		GraphBuilder->Graph->AdoptEdges(OutEdges, false);

		// Before compile: it moves points whenever it prunes some, and these buffers are indexed by point.
		// No key validation: PrepareOutput gave every point a fresh entry of this metadata.
		VtxDataFacade->WriteFastest(TaskManager, false);
	}

	void FBatch::Passthrough() const
	{
		const UPCGExSubdivideEdgesSettings* Settings = ExecutionContext->GetInputSettings<UPCGExSubdivideEdgesSettings>();

		const TSharedRef<PCGExData::FPointIO>& VtxIO = VtxDataFacade->Source;

		if (Settings->bFlagSubVtx || Settings->bWriteAlpha)
		{
			PCGEX_INIT_IO_VOID(VtxIO, PCGExData::EIOInit::Duplicate)

			if (Settings->bFlagSubVtx)
			{
				PCGExData::WriteMark(VtxIO, Settings->SubVtxFlagName, false);
			}
			if (Settings->bWriteAlpha)
			{
				PCGExData::WriteMark(VtxIO, Settings->AlphaAttributeName, Settings->DefaultAlpha);
			}
		}
		else
		{
			PCGEX_INIT_IO_VOID(VtxIO, PCGExData::EIOInit::Forward)
		}

		for (const TSharedPtr<PCGExData::FPointIO>& EdgeIO : Edges)
		{
			if (Settings->bFlagSubEdges)
			{
				PCGEX_INIT_IO_VOID(EdgeIO, PCGExData::EIOInit::Duplicate)
				PCGExData::WriteMark(EdgeIO.ToSharedRef(), Settings->SubEdgeFlagName, false);
			}
			else
			{
				PCGEX_INIT_IO_VOID(EdgeIO, PCGExData::EIOInit::Forward)
			}
		}
	}

	bool FBatch::PrepareOutput(const int32 NumNewVtx, const int32 NumOutEdges, TArray<PCGExGraphs::FEdge>& OutEdges)
	{
		PCGEX_TYPED_CONTEXT_AND_SETTINGS(SubdivideEdges)

		const TSharedRef<PCGExData::FPointIO>& VtxIO = VtxDataFacade->Source;

		PCGEX_INIT_IO(VtxIO, PCGExData::EIOInit::New)

		const UPCGBasePointData* InVtx = VtxIO->GetIn();
		UPCGBasePointData* OutVtx = VtxIO->GetOut();

		const int32 NumInVtx = InVtx->GetNumPoints();
		const int32 NumOutVtx = NumInVtx + NumNewVtx;

		// New vtx get their own location and seed even when the input's are uniform (unallocated).
		EPCGPointNativeProperties AllocateProperties = InVtx->GetAllocatedProperties() | EPCGPointNativeProperties::Transform | EPCGPointNativeProperties::Seed | EPCGPointNativeProperties::MetadataEntry;
		(void)PCGExPointArrayDataHelpers::SetNumPointsAllocated(OutVtx, NumOutVtx, AllocateProperties);
		EnumRemoveFlags(AllocateProperties, EPCGPointNativeProperties::MetadataEntry);

		VtxIO->InheritProperties(0, 0, NumInVtx, AllocateProperties);

		{
			const TConstPCGValueRange<int64> InMetadataEntries = InVtx->GetConstMetadataEntryValueRange();
			const TPCGValueRange<int64> OutMetadataEntries = OutVtx->GetMetadataEntryValueRange();
			UPCGMetadata* Metadata = OutVtx->MutableMetadata();

			// Keys handed out by the metadata are sequential from its current item count, and this metadata
			// is ours alone here: synthesized and registered in one batch rather than one lock per point.
			const int64 EntryStart = Metadata->GetItemCountForChild();

			TArray<TTuple<int64, int64>> DelayedEntries;
			DelayedEntries.SetNumUninitialized(NumOutVtx);

			PCGExMT::ParallelOrSequentialScoped(
				NumOutVtx,
				[&](const PCGExMT::FScope& Scope)
				{
					PCGEX_SCOPE_LOOP(i)
					{
						const int64 Entry = EntryStart + i;
						OutMetadataEntries[i] = Entry;
						DelayedEntries[i] = MakeTuple(Entry, i < NumInVtx ? InMetadataEntries[i] : PCGInvalidEntryKey);
					}
				});

			Metadata->AddDelayedEntries(DelayedEntries);
		}

		// Writers and blending come after the resize: their buffers are sized from the output.
		TSharedPtr<PCGExData::TBuffer<bool>> FlagWriter;
		TSharedPtr<PCGExData::TBuffer<double>> AlphaWriter;

		ProtectedAttributes.Append(PCGExClusters::Labels::ProtectedClusterAttributes);

		if (Settings->bFlagSubVtx)
		{
			FlagWriter = VtxDataFacade->GetWritable<bool>(Settings->SubVtxFlagName, false, true, PCGExData::EBufferInit::New);
			ProtectedAttributes.Add(Settings->SubVtxFlagName);
		}

		if (Settings->bWriteAlpha)
		{
			AlphaWriter = VtxDataFacade->GetWritable<double>(Settings->AlphaAttributeName, Settings->DefaultAlpha, true, PCGExData::EBufferInit::New);
			ProtectedAttributes.Add(Settings->AlphaAttributeName);
		}

		SubBlending = Context->Blending->CreateOperation();
		if (!SubBlending || !SubBlending->PrepareForData(Context, VtxDataFacade, &ProtectedAttributes))
		{
			return false;
		}

		OutEdges.SetNumUninitialized(NumOutEdges);

		SubEdgeMask = MakeShared<TArray<int8>>();
		SubEdgeMask->SetNumUninitialized(NumOutEdges);

		int32 VtxOffset = NumInVtx;
		int32 EdgeOffset = 0;

		for (int32 i = 0; i < Processors.Num(); i++)
		{
			const TSharedRef<FProcessor> P = GetProcessorRef<FProcessor>(i);
			if (!P->bIsProcessorValid)
			{
				continue;
			}

			const int32 NumRows = P->NumEdges + static_cast<int32>(P->NumSubVtx);

			P->VtxOffset = VtxOffset;
			P->EdgeOffset = EdgeOffset;
			P->OutEdges = MakeArrayView(OutEdges.GetData() + EdgeOffset, NumRows);
			P->OutSubEdgeMask = MakeArrayView(SubEdgeMask->GetData() + EdgeOffset, NumRows);
			P->SubBlending = SubBlending;
			P->FlagWriter = FlagWriter;
			P->AlphaWriter = AlphaWriter;

			VtxOffset += static_cast<int32>(P->NumSubVtx);
			EdgeOffset += NumRows;
		}

		// Created only now: the builder re-tags the vtx, which a forwarded group must not go through.
		GraphBuilderDetails = Context->GraphBuilderDetails;
		GraphBuilder = MakeShared<PCGExGraphs::FGraphBuilder>(VtxDataFacade, &GraphBuilderDetails);
		GraphBuilder->SourceEdgeFacades = EdgesDataFacades;
		GraphBuilder->bInheritNodeData = false;
		GraphBuilder->bPreserveNodeOrder = true;
		// Rows are laid out from prefix sums, never from thread arrival order.
		GraphBuilder->bSortEdgeKeys = false;

		GraphBuilder->OnSubGraphPostProcess = [Mask = SubEdgeMask, bFlagSubEdges = Settings->bFlagSubEdges, FlagName = Settings->SubEdgeFlagName, EdgePosition = GraphBuilderDetails.EdgePosition](const TSharedRef<PCGExGraphs::FSubGraph>& SubGraph)
		{
			const TArray<PCGExGraphs::FEdge>& FlattenedEdges = SubGraph->FlattenedEdges;
			const TArray<int8>& MaskRef = *Mask;

			const TSharedPtr<PCGExData::TBuffer<bool>> SubEdgeFlag = bFlagSubEdges ? SubGraph->EdgesDataFacade->GetWritable<bool>(FlagName, false, true, PCGExData::EBufferInit::New) : nullptr;

			const TConstPCGValueRange<FTransform> VtxTransforms = SubGraph->VtxDataFacade->GetOut()->GetConstTransformValueRange();
			TPCGValueRange<int32> EdgeSeeds = SubGraph->EdgesDataFacade->GetOut()->GetSeedValueRange(false);
			const FVector SeedOffset = FVector(SubGraph->EdgesDataFacade->Source->IOIndex);

			PCGExMT::ParallelOrSequentialScoped(
				FlattenedEdges.Num(),
				[&](const PCGExMT::FScope& Scope)
				{
					PCGEX_SCOPE_LOOP(i)
					{
						const PCGExGraphs::FEdge& E = FlattenedEdges[i];
						if (!MaskRef[E.IOIndex])
						{
							continue;
						}

						if (SubEdgeFlag)
						{
							SubEdgeFlag->SetValue(E.Index, true);
						}

						// Pieces of one edge inherit its seed, and its location too when edge positions are not written:
						// seeded from where the piece sits, as the compile does for a seedless edge.
						EdgeSeeds[E.Index] = PCGExRandomHelpers::ComputeSpatialSeed(FMath::Lerp(VtxTransforms[E.Start].GetLocation(), VtxTransforms[E.End].GetLocation(), EdgePosition), SeedOffset);
					}
				});
		};

		return true;
	}

	void FBatch::Output()
	{
		// Nothing survived the cluster output limits: no edges were staged, so the vtx do not go out either.
		if (GraphBuilder && !GraphBuilder->bCompiledSuccessfully)
		{
			VtxDataFacade->Source->InitializeOutput(PCGExData::EIOInit::NoInit);
		}
	}

#pragma endregion
}

#undef LOCTEXT_NAMESPACE
#undef PCGEX_NAMESPACE
