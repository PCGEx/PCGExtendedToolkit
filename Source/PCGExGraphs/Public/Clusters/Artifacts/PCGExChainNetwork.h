// Copyright 2026 Timothé Lapetite and contributors
// Released under the MIT license https://opensource.org/license/MIT/

#pragma once

#include "CoreMinimal.h"
#include "Containers/BitArray.h"
#include "Clusters/Artifacts/PCGExChain.h"

#include "PCGExChainNetwork.generated.h"

struct FPCGExEdgeDirectionSettings;

UENUM()
enum class EPCGExChainOrientationMode : uint8
{
	DirectionSettings = 0 UMETA(DisplayName = "Direction Settings", ToolTip="Each chain follows the node's Direction settings, read between its two ends."),
	GlobalDirection   = 1 UMETA(DisplayName = "Global Direction", ToolTip="Each chain runs along the direction vector."),
	Flow              = 2 UMETA(DisplayName = "Flow", ToolTip="Chains run from leaves inward and carry on through every junction they reach. Loops no leaf reaches take the direction vector as a hint."),
};

/**
 * Picks a direction of travel for each chain of a cluster.
 * Embedded by chain-consuming nodes next to their FPCGExEdgeDirectionSettings, which the Direction Settings mode reads.
 */
USTRUCT(BlueprintType)
struct PCGEXGRAPHS_API FPCGExChainOrientationDetails
{
	GENERATED_BODY()

	FPCGExChainOrientationDetails() = default;

	/** How each chain's direction of travel is chosen. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Settings, meta=(PCG_Overridable))
	EPCGExChainOrientationMode Mode = EPCGExChainOrientationMode::Flow;

	/** Vector chains run along in Global Direction; in Flow, the hint for loops no leaf reaches. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Settings, meta=(PCG_Overridable, EditCondition="Mode != EPCGExChainOrientationMode::DirectionSettings", EditConditionHides))
	FVector Direction = FVector::ForwardVector;

	/** Flip every chain. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Settings, meta=(PCG_Overridable, EditCondition="Mode != EPCGExChainOrientationMode::DirectionSettings", EditConditionHides))
	bool bInvert = false;

	bool RequiresDirectionSettings() const
	{
		return Mode == EPCGExChainOrientationMode::DirectionSettings;
	}

	/**
	 * OutReversed is parallel to InChains: true when travel runs from the chain's last node to its seed. Null chains stay false.
	 * InDirectionSettings must be initialized for the cluster's edges in Direction Settings mode; it is not read otherwise.
	 */
	void Orient(
		const PCGExClusters::FCluster& InCluster,
		TConstArrayView<TSharedPtr<PCGExClusters::FNodeChain>> InChains,
		const FPCGExEdgeDirectionSettings* InDirectionSettings,
		TBitArray<>& OutReversed) const;
};

namespace PCGExClusters
{
	/** One chain with a direction of travel. */
	struct PCGEXGRAPHS_API FChainSpan
	{
		/** Index of the chain in the array the network was built from. */
		int32 Chain = -1;

		/** Node each end sits on. A closed loop has both on its anchor: its junction, else the chain's seed. */
		int32 StartNode = -1;
		int32 EndNode = -1;

		/** Arm at each end, -1 where that end is a leaf. A closed loop with no junction has neither. */
		int32 StartArm = -1;
		int32 EndArm = -1;

		/** Travel runs against the chain's own seed-to-last order. */
		bool bReversed = false;
		bool bClosedLoop = false;
	};

	/** One end of a span, seen from the junction it sits on. */
	struct PCGEXGRAPHS_API FChainArm
	{
		int32 Junction = -1;
		int32 Span = -1;

		/** Cluster edge the span takes out of the junction. */
		int32 Edge = -1;

		/** Unit vector from the junction along that edge. */
		FVector Direction = FVector::ForwardVector;

		/** Whether the span starts here, so travel leaves along Direction. */
		bool bSpanStart = true;
	};

	/** A node where spans meet. Its arms are contiguous in FChainNetwork::Arms, in the order they run around it. */
	struct PCGEXGRAPHS_API FChainJunction
	{
		int32 Node = -1;
		int32 FirstArm = -1;
		int32 NumArms = 0;
	};

	/**
	 * The chains of a cluster as spans meeting at junctions.
	 * A junction sits on every non-leaf node a span ends on: complex nodes and breakpoints. A closed loop that comes back
	 * to a junction holds two arms there. Spans, junctions and arms are plain indexed arrays so a consumer keeps what it
	 * resolves for each in arrays of its own. Read-only once built.
	 */
	class PCGEXGRAPHS_API FChainNetwork : public TSharedFromThis<FChainNetwork>
	{
	public:
		TArray<FChainSpan> Spans;
		TArray<FChainJunction> Junctions;
		TArray<FChainArm> Arms;

		/**
		 * InReversed is parallel to InChains, as FPCGExChainOrientationDetails::Orient fills it. Null chains yield no span.
		 * Arms run around their junction by ascending yaw about InUpAxis, from +X toward +Y, then by span index.
		 * False when no span was built.
		 */
		bool Build(
			const TSharedRef<FCluster>& InCluster,
			TConstArrayView<TSharedPtr<FNodeChain>> InChains,
			const TBitArray<>& InReversed,
			const FVector& InUpAxis = FVector::UpVector);

		const TSharedPtr<FCluster>& GetCluster() const
		{
			return Cluster;
		}

		const FNodeChain& GetChain(const FChainSpan& InSpan) const
		{
			return *Chains[InSpan.Chain];
		}

		/** Index of the junction on that node, -1 for none. */
		int32 FindJunction(const int32 InNodeIndex) const
		{
			return NodeToJunction.IsValidIndex(InNodeIndex) ? NodeToJunction[InNodeIndex] : -1;
		}

		TConstArrayView<FChainArm> GetArms(const FChainJunction& InJunction) const
		{
			return MakeArrayView(Arms.GetData() + InJunction.FirstArm, InJunction.NumArms);
		}

		/** The span's nodes in travel order. A closed loop starts at its anchor and does not repeat it. Returns their count. */
		int32 GetNodes(int32 InSpanIndex, TArray<int32>& OutNodes) const;

		/** The span's edges in travel order: edge i joins node i to the next, and a closed loop's last edge returns to its anchor. Returns their count. */
		int32 GetEdges(int32 InSpanIndex, TArray<int32>& OutEdges) const;

		const FVector& GetUpAxis() const
		{
			return UpAxis;
		}

	private:
		TSharedPtr<FCluster> Cluster;
		TArray<TSharedPtr<FNodeChain>> Chains;
		TArray<int32> NodeToJunction;
		FVector UpAxis = FVector::UpVector;
	};
}
