// Copyright 2026 Timothé Lapetite and contributors
// Released under the MIT license https://opensource.org/license/MIT/

#pragma once

#include "CoreMinimal.h"
#include "Clusters/PCGExEdge.h"
#include "Core/PCGExClustersProcessor.h"
#include "Details/PCGExSettingsMacros.h"
#include "Details/PCGExSubdivisionDetails.h"

#include "PCGExSubdivideEdges.generated.h"

class UPCGExPointFilterFactoryData;
class UPCGExSubPointsBlendInstancedFactory;
class FPCGExSubPointsBlendOperation;

namespace PCGExMT
{
	template <typename T>
	class TScopedArray;
}

/**
 * Inserts vtx along cluster edges, in place: connectivity and existing vtx are left as they are.
 */
UCLASS(MinimalAPI, BlueprintType, ClassGroup = (Procedural), Category="PCGEx|Clusters", meta=(PCGExNodeLibraryDoc="clusters/refine/cluster-subdivide-edges"))
class UPCGExSubdivideEdgesSettings : public UPCGExClustersProcessorSettings
{
	GENERATED_BODY()

public:
	//~Begin UPCGSettings
#if WITH_EDITOR
	PCGEX_NODE_INFOS(SubdivideEdges, "Cluster : Subdivide Edges", "Insert vtx along cluster edges, keeping the cluster connectivity.");
#endif

#if WITH_EDITORONLY_DATA
	// UObject interface
	virtual void PostInitProperties() override;
	// End of UObject interface
#endif

protected:
	virtual TArray<FPCGPinProperties> InputPinProperties() const override;
	virtual FPCGElementPtr CreateElement() const override;
	//~End UPCGSettings

	//~Begin UPCGExClustersProcessorSettings interface
public:
	virtual PCGExData::EIOInit GetMainOutputInitMode() const override;
	virtual PCGExData::EIOInit GetEdgeOutputInitMode() const override;

	virtual bool SupportsEdgeSorting() const override
	{
		return DirectionSettings.RequiresSortingRules();
	}

	//~End UPCGExClustersProcessorSettings interface

	/** How the number and position of the new vtx is resolved for each edge. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta=(PCG_Overridable))
	EPCGExSubdivideMode SubdivideMethod = EPCGExSubdivideMode::Distance;

	/** Whether the amount is a constant or read from the edges. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta=(PCG_NotOverridable, EditCondition="SubdivideMethod != EPCGExSubdivideMode::Manhattan", EditConditionHides))
	EPCGExInputValueType AmountInput = EPCGExInputValueType::Constant;

	/** Distance between two consecutive vtx along an edge. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta=(PCG_Overridable, DisplayName="Amount (Distance)", EditCondition="SubdivideMethod == EPCGExSubdivideMode::Distance && AmountInput == EPCGExInputValueType::Constant", EditConditionHides, ClampMin=0.1))
	double Distance = 10;

	/** Number of vtx inserted in each edge. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta=(PCG_Overridable, DisplayName="Amount (Count)", EditCondition="SubdivideMethod == EPCGExSubdivideMode::Count && AmountInput == EPCGExInputValueType::Constant", EditConditionHides, ClampMin=1))
	int32 Count = 10;

	/** Edge attribute the amount is read from: a distance or a count, depending on the method. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta=(PCG_Overridable, DisplayName="Amount (Attr)", EditCondition="SubdivideMethod != EPCGExSubdivideMode::Manhattan && AmountInput != EPCGExInputValueType::Constant", EditConditionHides))
	FPCGAttributePropertyInputSelector SubdivisionAmount;

	PCGEX_SETTING_VALUE_DECL(SubdivisionAmount, double)

	/** How the subdivision count is rounded. Applies to Count as well, whose amount is read as a double. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta = (PCG_NotOverridable))
	EPCGExTruncateMode TruncateMethod = EPCGExTruncateMode::Floor;

	/** Spread the vtx evenly over the edge instead of leaving the remainder at its end. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta=(PCG_Overridable, EditCondition="SubdivideMethod == EPCGExSubdivideMode::Distance", EditConditionHides))
	bool bRedistributeEvenly = false;

	/** Manhattan subdivision settings. Attributes are read from the edges. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta=(PCG_Overridable, DisplayName="Manhattan", EditCondition="SubdivideMethod == EPCGExSubdivideMode::Manhattan", EditConditionHides))
	FPCGExManhattanDetails ManhattanDetails;

	/** Which endpoint an edge is subdivided from. Drives where a distance remainder lands, the alpha and the blending sides. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta=(PCG_Overridable))
	FPCGExEdgeDirectionSettings DirectionSettings;

	/** How the two endpoints of an edge are blended into its new vtx. */
	UPROPERTY(BlueprintReadOnly, EditAnywhere, Category = Settings, Instanced, meta=(PCG_Overridable, ShowOnlyInnerProperties, NoResetToDefault))
	TObjectPtr<UPCGExSubPointsBlendInstancedFactory> Blending;

	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Settings|Additional Outputs", meta=(PCG_Overridable, InlineEditConditionToggle))
	bool bFlagSubVtx = false;

	/** Name of the boolean vtx attribute set to true on the vtx this node creates. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Settings|Additional Outputs", meta=(PCG_Overridable, EditCondition="bFlagSubVtx"))
	FName SubVtxFlagName = "IsSubVtx";

	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Settings|Additional Outputs", meta=(PCG_Overridable, InlineEditConditionToggle))
	bool bWriteAlpha = false;

	/** Name of the vtx attribute holding the 0..1 position of a new vtx along its edge. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Settings|Additional Outputs", meta=(PCG_Overridable, EditCondition="bWriteAlpha"))
	FName AlphaAttributeName = "Alpha";

	/** Alpha written on the vtx that were already there. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Settings|Additional Outputs", meta=(PCG_Overridable, EditCondition="bWriteAlpha", EditConditionHides, HideEditConditionToggle))
	double DefaultAlpha = 1;

	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Settings|Additional Outputs", meta=(PCG_Overridable, InlineEditConditionToggle))
	bool bFlagSubEdges = false;

	/** Name of the boolean edge attribute set to true on every piece of a subdivided edge. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Settings|Additional Outputs", meta=(PCG_Overridable, EditCondition="bFlagSubEdges"))
	FName SubEdgeFlagName = "IsSubEdge";

	/** Graph & Edges output properties */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta = (PCG_Overridable, DisplayName="Cluster Output Settings"))
	FPCGExGraphBuilderDetails GraphBuilderDetails;
};

struct FPCGExSubdivideEdgesContext final : FPCGExClustersProcessorContext
{
	friend class FPCGExSubdivideEdgesElement;

	UPCGExSubPointsBlendInstancedFactory* Blending = nullptr;

	TArray<TObjectPtr<const UPCGExPointFilterFactoryData>> EdgeFilterFactories;

protected:
	PCGEX_ELEMENT_BATCH_EDGE_DECL
};

class FPCGExSubdivideEdgesElement final : public FPCGExClustersProcessorElement
{
protected:
	PCGEX_ELEMENT_CREATE_CONTEXT(SubdivideEdges)

	virtual bool Boot(FPCGExContext* InContext) const override;
	virtual bool AdvanceWork(FPCGExContext* InContext, const UPCGExSettings* InSettings) const override;
};

namespace PCGExSubdivideEdges
{
	struct FSubdivision
	{
		int32 NumSubdivisions = 0;
		// First new vtx of this edge, relative to its processor's first new vtx.
		int32 OutStart = 0;

		// Length the alpha is measured against: the edge length, or the staircase length in Manhattan.
		double Dist = 0;
		double StepSize = 0;
		double StartOffset = 0;

		// Manhattan only: where the first pass stored this edge's positions.
		int32 PositionsScope = -1;
		int32 PositionsStart = 0;

		// The new vtx are laid from the edge's End toward its Start.
		bool bReversed = false;
	};

	class FBatch;

	class FProcessor final : public PCGExClusterMT::TProcessor<FPCGExSubdivideEdgesContext, UPCGExSubdivideEdgesSettings>
	{
		friend class FBatch;

	protected:
		TArray<FSubdivision> Subdivisions;

		TSharedPtr<PCGExDetails::TSettingValue<double>> AmountGetter;

		bool bUseCount = false;
		bool bIsManhattan = false;
		FPCGExManhattanDetails ManhattanDetails;
		TSharedPtr<PCGExMT::TScopedArray<FVector>> ManhattanPositions;

		// Summed in 64 bits: an attribute-driven amount can ask for more vtx than a point data can hold.
		int64 NumSubVtx = 0;

		// Handed out by the batch once every processor of the vtx group knows its count.
		int32 VtxOffset = 0;
		int32 EdgeOffset = 0;
		TArrayView<PCGExGraphs::FEdge> OutEdges;
		TArrayView<int8> OutSubEdgeMask;

		TSharedPtr<FPCGExSubPointsBlendOperation> SubBlending;
		TSharedPtr<PCGExData::TBuffer<bool>> FlagWriter;
		TSharedPtr<PCGExData::TBuffer<double>> AlphaWriter;

	public:
		FProcessor(const TSharedRef<PCGExData::FFacade>& InVtxDataFacade, const TSharedRef<PCGExData::FFacade>& InEdgeDataFacade)
			: TProcessor(InVtxDataFacade, InEdgeDataFacade)
		{
		}

		virtual bool Process(const TSharedPtr<PCGExMT::FTaskManager>& InTaskManager) override;

		virtual void PrepareLoopScopesForEdges(const TArray<PCGExMT::FScope>& Loops) override;
		virtual void ProcessEdges(const PCGExMT::FScope& Scope) override;
		virtual void OnEdgesProcessingComplete() override;

		virtual void CompleteWork() override;
		virtual void ProcessRange(const PCGExMT::FScope& Scope) override;
		virtual void OnRangeProcessingComplete() override;

		virtual void Cleanup() override;

	protected:
		void ReleaseWorkingData();
	};

	class FBatch final : public PCGExClusterMT::TBatch<FProcessor>
	{
		friend class FProcessor;

	protected:
		FPCGExEdgeDirectionSettings DirectionSettings;

		TSharedPtr<FPCGExSubPointsBlendOperation> SubBlending;
		TSet<FName> ProtectedAttributes;

		// One byte per output edge, indexed like the edge list handed to the graph: 1 on the pieces of a subdivided edge.
		TSharedPtr<TArray<int8>> SubEdgeMask;

		void Passthrough() const;
		bool PrepareOutput(const int32 NumNewVtx, const int32 NumOutEdges, TArray<PCGExGraphs::FEdge>& OutEdges);

	public:
		FBatch(FPCGExContext* InContext, const TSharedRef<PCGExData::FPointIO>& InVtx, const TArrayView<TSharedRef<PCGExData::FPointIO>> InEdges)
			: TBatch(InContext, InVtx, InEdges)
		{
		}

		virtual void RegisterBuffersDependencies(PCGExData::FFacadePreloader& FacadePreloader) override;
		virtual void OnProcessingPreparationComplete() override;
		virtual void CompleteWork() override;
		virtual void Output() override;
	};
}
