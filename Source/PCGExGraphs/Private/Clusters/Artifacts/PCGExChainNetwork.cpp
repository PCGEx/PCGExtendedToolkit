// Copyright 2026 Timothé Lapetite and contributors
// Released under the MIT license https://opensource.org/license/MIT/

#include "Clusters/Artifacts/PCGExChainNetwork.h"

#include "Clusters/PCGExCluster.h"
#include "Clusters/PCGExEdgeDirectionDetails.h"

namespace PCGExChainNetwork
{
	using PCGExClusters::FCluster;
	using PCGExClusters::FNodeChain;

	bool IsUsable(const TSharedPtr<FNodeChain>& InChain)
	{
		return InChain && !InChain->Links.IsEmpty();
	}

	/** One end of a chain, seen from the node it sits on. */
	struct FChainEnd
	{
		int32 Chain = -1;
		int32 OtherNode = -1;
		/** Whether the node it sits on is the chain's seed. */
		bool bSeed = true;
	};

	/** Where one end of a chain leaves its node. */
	struct FChainSide
	{
		int32 At = -1;
		int32 Toward = -1;
		int32 Edge = -1;
	};

	struct FPendingArm
	{
		PCGExClusters::FChainArm Arm;
		double Yaw = 0;
	};

	/**
	 * Leaf chains run inward; from every junction reached, the chains not oriented yet run away from it, breadth first.
	 * What no leaf reaches is seeded one chain at a time from InHint, else from node order.
	 */
	void ComputeFlow(const FCluster& InCluster, const TConstArrayView<TSharedPtr<FNodeChain>> InChains, const FVector& InHint, TBitArray<>& OutReversed)
	{
		const int32 NumChains = InChains.Num();

		TMap<int32, TArray<FChainEnd, TInlineAllocator<4>>> NodeEnds;
		for (int32 i = 0; i < NumChains; i++)
		{
			if (!IsUsable(InChains[i]))
			{
				continue;
			}

			const int32 SeedNode = InChains[i]->Seed.Node;
			const int32 LastNode = InChains[i]->Links.Last().Node;
			NodeEnds.FindOrAdd(SeedNode).Add(FChainEnd{i, LastNode, true});
			NodeEnds.FindOrAdd(LastNode).Add(FChainEnd{i, SeedNode, false});
		}

		TBitArray<> Oriented(false, NumChains);
		TBitArray<> Queued(false, InCluster.Nodes->Num());
		TArray<int32> Queue;
		int32 Head = 0;

		auto Enqueue = [&](const int32 NodeIndex)
		{
			if (!InCluster.GetNode(NodeIndex)->IsLeaf() && !Queued[NodeIndex])
			{
				Queued[NodeIndex] = true;
				Queue.Add(NodeIndex);
			}
		};

		auto Propagate = [&]()
		{
			while (Head < Queue.Num())
			{
				const TArray<FChainEnd, TInlineAllocator<4>>* Ends = NodeEnds.Find(Queue[Head++]);
				if (!Ends)
				{
					continue;
				}

				for (const FChainEnd& End : *Ends)
				{
					if (Oriented[End.Chain] || InCluster.GetNode(End.OtherNode)->IsLeaf())
					{
						continue;
					}

					OutReversed[End.Chain] = !End.bSeed;
					Oriented[End.Chain] = true;
					Enqueue(End.OtherNode);
				}
			}
		};

		for (int32 i = 0; i < NumChains; i++)
		{
			if (!IsUsable(InChains[i]))
			{
				continue;
			}

			const int32 SeedNode = InChains[i]->Seed.Node;
			const int32 LastNode = InChains[i]->Links.Last().Node;
			const bool bSeedLeaf = InCluster.GetNode(SeedNode)->IsLeaf();
			if (bSeedLeaf == InCluster.GetNode(LastNode)->IsLeaf())
			{
				continue;
			}

			OutReversed[i] = !bSeedLeaf;
			Oriented[i] = true;
			Enqueue(bSeedLeaf ? LastNode : SeedNode);
		}

		Propagate();

		const bool bUseHint = !InHint.IsNearlyZero();
		for (int32 i = 0; i < NumChains; i++)
		{
			if (Oriented[i] || !IsUsable(InChains[i]))
			{
				continue;
			}

			Oriented[i] = true;

			const int32 SeedNode = InChains[i]->Seed.Node;
			const int32 LastNode = InChains[i]->Links.Last().Node;
			if (InCluster.GetNode(SeedNode)->IsLeaf() && InCluster.GetNode(LastNode)->IsLeaf())
			{
				continue;
			}

			// GetDir, not the raw delta: coincident ends have no direction and must not read as against the hint.
			const bool bReverse = bUseHint
				? FVector::DotProduct(InCluster.GetDir(SeedNode, LastNode), InHint) < 0
				: SeedNode > LastNode;

			OutReversed[i] = bReverse;
			Enqueue(bReverse ? SeedNode : LastNode);
			Propagate();
		}
	}
}

#pragma region FPCGExChainOrientationDetails

void FPCGExChainOrientationDetails::Orient(
	const PCGExClusters::FCluster& InCluster,
	const TConstArrayView<TSharedPtr<PCGExClusters::FNodeChain>> InChains,
	const FPCGExEdgeDirectionSettings* InDirectionSettings,
	TBitArray<>& OutReversed) const
{
	const int32 NumChains = InChains.Num();
	OutReversed.Init(false, NumChains);

	switch (Mode)
	{
	case EPCGExChainOrientationMode::DirectionSettings:
		if (!ensureMsgf(InDirectionSettings, TEXT("Chain orientation: Direction Settings mode needs initialized direction settings.")))
		{
			return;
		}

		for (int32 i = 0; i < NumChains; i++)
		{
			if (PCGExChainNetwork::IsUsable(InChains[i]))
			{
				const PCGExClusters::FNodeChain& Chain = *InChains[i];
				OutReversed[i] = InDirectionSettings->SortExtrapolation(&InCluster, Chain.Seed.Edge, Chain.Seed.Node, Chain.Links.Last().Node);
			}
		}
		return;

	case EPCGExChainOrientationMode::GlobalDirection:
		for (int32 i = 0; i < NumChains; i++)
		{
			if (PCGExChainNetwork::IsUsable(InChains[i]))
			{
				const PCGExClusters::FNodeChain& Chain = *InChains[i];
				OutReversed[i] = FVector::DotProduct(InCluster.GetDir(Chain.Seed.Node, Chain.Links.Last().Node), Direction) < 0;
			}
		}
		break;

	case EPCGExChainOrientationMode::Flow:
		PCGExChainNetwork::ComputeFlow(InCluster, InChains, Direction, OutReversed);
		break;

	default:
		ensureMsgf(false, TEXT("Unresolvable EPCGExChainOrientationMode (%d)"), static_cast<int32>(Mode));
		return;
	}

	if (bInvert)
	{
		for (int32 i = 0; i < NumChains; i++)
		{
			if (PCGExChainNetwork::IsUsable(InChains[i]))
			{
				OutReversed[i] = !OutReversed[i];
			}
		}
	}
}

#pragma endregion

namespace PCGExClusters
{
#pragma region FChainNetwork

	bool FChainNetwork::Build(
		const TSharedRef<FCluster>& InCluster,
		const TConstArrayView<TSharedPtr<FNodeChain>> InChains,
		const TBitArray<>& InReversed,
		const FVector& InUpAxis)
	{
		using PCGExChainNetwork::FChainSide;
		using PCGExChainNetwork::FPendingArm;

		Cluster = InCluster;
		UpAxis = InUpAxis.GetSafeNormal(UE_SMALL_NUMBER, FVector::UpVector);

		Chains.Reset(InChains.Num());
		Chains.Append(InChains.GetData(), InChains.Num());

		Spans.Reset(InChains.Num());
		Junctions.Reset();
		Arms.Reset();
		NodeToJunction.Init(-1, InCluster->Nodes->Num());

		// Yaw frame: with world up, AxisX is +X and AxisY is +Y.
		FVector AxisX = FVector::VectorPlaneProject(FVector::XAxisVector, UpAxis);
		if (!AxisX.Normalize())
		{
			AxisX = FVector::VectorPlaneProject(FVector::YAxisVector, UpAxis).GetSafeNormal();
		}
		const FVector AxisY = FVector::CrossProduct(UpAxis, AxisX);

		TArray<FPendingArm> Pending;
		Pending.Reserve(InChains.Num() * 2);

		auto AddArm = [&](const int32 SpanIndex, const bool bSpanStart, const FChainSide& Side)
		{
			int32& JunctionIndex = NodeToJunction[Side.At];
			if (JunctionIndex == -1)
			{
				JunctionIndex = Junctions.Num();
				Junctions.Emplace_GetRef().Node = Side.At;
			}
			Junctions[JunctionIndex].NumArms++;

			FPendingArm& NewArm = Pending.Emplace_GetRef();
			NewArm.Arm.Junction = JunctionIndex;
			NewArm.Arm.Span = SpanIndex;
			NewArm.Arm.Edge = Side.Edge;
			NewArm.Arm.Direction = InCluster->GetDir(Side.At, Side.Toward);
			NewArm.Arm.bSpanStart = bSpanStart;

			NewArm.Yaw = FMath::Atan2(FVector::DotProduct(NewArm.Arm.Direction, AxisY), FVector::DotProduct(NewArm.Arm.Direction, AxisX));
			if (NewArm.Yaw < 0)
			{
				NewArm.Yaw += UE_DOUBLE_TWO_PI;
			}
		};

		for (int32 i = 0; i < Chains.Num(); i++)
		{
			if (!PCGExChainNetwork::IsUsable(Chains[i]))
			{
				continue;
			}

			const FNodeChain& Chain = *Chains[i];
			const int32 NumLinks = Chain.Links.Num();
			const FLink& Last = Chain.Links.Last();

			// Links[0].Edge, not Seed.Edge: a closed loop's Seed.Edge is its closing edge.
			const FChainSide SeedSide{Chain.Seed.Node, Chain.Links[0].Node, Chain.Links[0].Edge};
			const FChainSide LastSide = Chain.bIsClosedLoop
				? FChainSide{Chain.Seed.Node, Last.Node, Chain.Seed.Edge}
				: FChainSide{Last.Node, NumLinks > 1 ? Chain.Links[NumLinks - 2].Node : Chain.Seed.Node, Last.Edge};

			const int32 SpanIndex = Spans.Num();
			FChainSpan& Span = Spans.Emplace_GetRef();
			Span.Chain = i;
			Span.bReversed = InReversed.IsValidIndex(i) && InReversed[i];
			Span.bClosedLoop = Chain.bIsClosedLoop;

			const FChainSide& StartSide = Span.bReversed ? LastSide : SeedSide;
			const FChainSide& EndSide = Span.bReversed ? SeedSide : LastSide;
			Span.StartNode = StartSide.At;
			Span.EndNode = EndSide.At;

			// A loop running through binary nodes only meets no other span.
			if (Chain.bIsClosedLoop && InCluster->GetNode(Chain.Seed.Node)->IsBinary() && InCluster->GetNode(Last.Node)->IsBinary())
			{
				continue;
			}

			if (!InCluster->GetNode(StartSide.At)->IsLeaf())
			{
				AddArm(SpanIndex, true, StartSide);
			}

			if (!InCluster->GetNode(EndSide.At)->IsLeaf())
			{
				AddArm(SpanIndex, false, EndSide);
			}
		}

		// Span then end break ties, so the order never depends on the sort's stability.
		Pending.Sort([](const FPendingArm& A, const FPendingArm& B)
		{
			if (A.Arm.Junction != B.Arm.Junction)
			{
				return A.Arm.Junction < B.Arm.Junction;
			}
			if (A.Yaw != B.Yaw)
			{
				return A.Yaw < B.Yaw;
			}
			if (A.Arm.Span != B.Arm.Span)
			{
				return A.Arm.Span < B.Arm.Span;
			}
			return A.Arm.bSpanStart && !B.Arm.bSpanStart;
		});

		int32 FirstArm = 0;
		for (FChainJunction& Junction : Junctions)
		{
			Junction.FirstArm = FirstArm;
			FirstArm += Junction.NumArms;
		}

		Arms.Reserve(Pending.Num());
		for (int32 ArmIndex = 0; ArmIndex < Pending.Num(); ArmIndex++)
		{
			const FChainArm& Arm = Arms.Add_GetRef(Pending[ArmIndex].Arm);
			FChainSpan& Span = Spans[Arm.Span];
			(Arm.bSpanStart ? Span.StartArm : Span.EndArm) = ArmIndex;
		}

		return !Spans.IsEmpty();
	}

	int32 FChainNetwork::GetNodes(const int32 InSpanIndex, TArray<int32>& OutNodes) const
	{
		const FChainSpan& Span = Spans[InSpanIndex];
		const FNodeChain& Chain = *Chains[Span.Chain];
		const int32 NumLinks = Chain.Links.Num();

		OutNodes.Reset(NumLinks + 1);

		// A closed loop's Links never hold its seed, so the seed leads in either direction.
		if (Span.bClosedLoop || !Span.bReversed)
		{
			OutNodes.Add(Chain.Seed.Node);
		}

		if (Span.bReversed)
		{
			for (int32 i = NumLinks - 1; i >= 0; i--)
			{
				OutNodes.Add(Chain.Links[i].Node);
			}
		}
		else
		{
			for (int32 i = 0; i < NumLinks; i++)
			{
				OutNodes.Add(Chain.Links[i].Node);
			}
		}

		if (!Span.bClosedLoop && Span.bReversed)
		{
			OutNodes.Add(Chain.Seed.Node);
		}

		return OutNodes.Num();
	}

	int32 FChainNetwork::GetEdges(const int32 InSpanIndex, TArray<int32>& OutEdges) const
	{
		const FChainSpan& Span = Spans[InSpanIndex];
		const FNodeChain& Chain = *Chains[Span.Chain];
		const int32 NumLinks = Chain.Links.Num();

		OutEdges.Reset(NumLinks + 1);

		if (Span.bReversed)
		{
			// Reversed, a closed loop leaves its anchor through the closing edge.
			if (Span.bClosedLoop)
			{
				OutEdges.Add(Chain.Seed.Edge);
			}

			for (int32 i = NumLinks - 1; i >= 0; i--)
			{
				OutEdges.Add(Chain.Links[i].Edge);
			}
		}
		else
		{
			for (int32 i = 0; i < NumLinks; i++)
			{
				OutEdges.Add(Chain.Links[i].Edge);
			}

			if (Span.bClosedLoop)
			{
				OutEdges.Add(Chain.Seed.Edge);
			}
		}

		return OutEdges.Num();
	}

#pragma endregion
}
