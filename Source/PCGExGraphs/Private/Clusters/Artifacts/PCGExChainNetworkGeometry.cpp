// Copyright 2026 Timothé Lapetite and contributors
// Released under the MIT license https://opensource.org/license/MIT/

#include "Clusters/Artifacts/PCGExChainNetworkGeometry.h"

#include "PCGExCoreMacros.h"
#include "Clusters/PCGExCluster.h"
#include "Clusters/PCGExClustersHelpers.h"
#include "Core/PCGExMT.h"
#include "Data/PCGExData.h"
#include "Data/PCGExPointIO.h"
#include "Helpers/PCGExPointArrayDataHelpers.h"
#include "Paths/PCGExPathsHelpers.h"

namespace PCGExChainNetworkGeometry
{
	using PCGExClusters::FSpanPoint;

	/** Pitch and yaw look along InForward; roll then leans Z toward InUp. */
	FRotator MakeRotation(const FVector& InForward, const FVector& InUp)
	{
		FRotator Rotation = InForward.Rotation();
		const FVector LocalUp = Rotation.Quaternion().UnrotateVector(InUp);
		Rotation.Roll = FMath::RadiansToDegrees(FMath::Atan2(LocalUp.Y, LocalUp.Z));
		return Rotation;
	}

	using PCGExClusters::FSpanStop;

	/** The point of the stop that lies on the way out. */
	FVector GetSnap(const FSpanStop& InStop)
	{
		return InStop.Center + InStop.Direction * InStop.Radius;
	}

	FSpanStop MakeStop(const PCGExClusters::FChainNetwork& InNetwork, const int32 InArmIndex, const TConstArrayView<double> InArmRadii)
	{
		const PCGExClusters::FChainArm& Arm = InNetwork.Arms[InArmIndex];

		FSpanStop Stop;
		Stop.Center = InNetwork.GetCluster()->GetPos(InNetwork.Junctions[Arm.Junction].Node);
		Stop.Direction = Arm.Direction;
		Stop.Radius = InArmRadii[InArmIndex];
		return Stop;
	}

	/** Drops the points next to the end point that sit closer to it than the buffer. Two points always remain. */
	void ApplyBuffer(TArray<FSpanPoint>& InOutPoints, const bool bStartSide, const double InBufferSquared)
	{
		if (InBufferSquared <= 0)
		{
			return;
		}

		if (bStartSide)
		{
			while (InOutPoints.Num() > 2 && (InOutPoints[1].Position - InOutPoints[0].Position).SizeSquared() < InBufferSquared)
			{
				InOutPoints.RemoveAt(1);
			}
		}
		else
		{
			while (InOutPoints.Num() > 2 && (InOutPoints[InOutPoints.Num() - 2].Position - InOutPoints.Last().Position).SizeSquared() < InBufferSquared)
			{
				InOutPoints.RemoveAt(InOutPoints.Num() - 2);
			}
		}
	}

	/**
	 * Cuts one end of an open run where it crosses the boundary and puts a point on the crossing.
	 * With no crossing, true when that end already sits outside the boundary, false when the run lies inside it.
	 */
	bool TrimEnd(
		TArray<FSpanPoint>& InOutPoints,
		const bool bStartSide,
		const FSpanStop& InBoundary,
		const PCGExClusters::ESpanBoundary InShape,
		const double InBufferSquared,
		const bool bInterpolateTangentLength,
		const FVector& InUpAxis)
	{
		// Nothing to cut against: the run reaches the junction's node. Without this, a run that comes back across
		// the junction would be cut there instead.
		if (InBoundary.Radius <= 0)
		{
			return true;
		}

		const int32 NumPoints = InOutPoints.Num();
		const bool bSphere = InShape == PCGExClusters::ESpanBoundary::Sphere;

		// How far out a position is, in the terms the radius is given in.
		auto Measure = [&](const FVector& InPosition) -> double
		{
			return bSphere
				? FVector::Dist(InPosition, InBoundary.Center)
				: ((InPosition - InBoundary.Center) | InBoundary.Direction);
		};

		int32 CrossingIndex = -1;
		double PrevTangentLength = 0;
		double CrossingTangentLength = 0;
		double Alpha = 0;
		FVector Snap = GetSnap(InBoundary);

		// Point j is the first one past the boundary, coming from the junction.
		auto TryMatch = [&](const int32 j) -> bool
		{
			const double Projection = Measure(InOutPoints[j].Position);
			const double PrevProjection = Measure(InOutPoints[j - 1].Position);

			const bool bMatch = bStartSide
				? (Projection >= InBoundary.Radius && PrevProjection < InBoundary.Radius)
				: (Projection < InBoundary.Radius && PrevProjection >= InBoundary.Radius);

			if (bMatch)
			{
				CrossingIndex = j;
				PrevTangentLength = InOutPoints[j - 1].TangentLength;
				CrossingTangentLength = InOutPoints[j].TangentLength;

				if (bSphere)
				{
					// Where the edge from j - 1 to j goes through the sphere: the far root leaving it, the near one entering it.
					const FVector Edge = InOutPoints[j].Position - InOutPoints[j - 1].Position;
					const FVector FromCenter = InOutPoints[j - 1].Position - InBoundary.Center;
					const double A = Edge | Edge;
					const double B = FromCenter | Edge;
					const double C = (FromCenter | FromCenter) - InBoundary.Radius * InBoundary.Radius;
					const double Root = FMath::Sqrt(FMath::Max(0.0, B * B - A * C));

					Alpha = A > UE_DOUBLE_SMALL_NUMBER ? FMath::Clamp((bStartSide ? -B + Root : -B - Root) / A, 0.0, 1.0) : 0.0;
					Snap = InOutPoints[j - 1].Position + Edge * Alpha;
				}
				else
				{
					Alpha = (InBoundary.Radius - PrevProjection) / (Projection - PrevProjection);
				}
			}

			return bMatch;
		};

		if (bStartSide)
		{
			for (int32 j = 1; j < NumPoints; j++)
			{
				if (TryMatch(j))
				{
					break;
				}
			}
		}
		else
		{
			// From the end backward: a dip back inside the boundary earlier on the run must not strip the points after it.
			for (int32 j = NumPoints - 1; j > 0; j--)
			{
				if (TryMatch(j))
				{
					break;
				}
			}
		}

		if (CrossingIndex == -1)
		{
			return Measure(bStartSide ? InOutPoints[0].Position : InOutPoints.Last().Position) >= InBoundary.Radius;
		}

		FSpanPoint Crossing;
		Crossing.Position = Snap;
		if (bInterpolateTangentLength)
		{
			Crossing.TangentLength = static_cast<float>(FMath::Lerp(PrevTangentLength, CrossingTangentLength, Alpha));
		}

		if (bStartSide)
		{
			InOutPoints.RemoveAt(0, CrossingIndex);

			FVector Heading = (InOutPoints[0].Position - Snap).GetSafeNormal();
			if (Heading.IsNearlyZero())
			{
				Heading = InBoundary.Direction;
			}
			Crossing.Rotation = MakeRotation(Heading, InUpAxis);

			InOutPoints.Insert(Crossing, 0);
		}
		else
		{
			InOutPoints.RemoveAt(CrossingIndex, InOutPoints.Num() - CrossingIndex);

			FVector Heading = (Snap - InOutPoints.Last().Position).GetSafeNormal();
			if (Heading.IsNearlyZero())
			{
				Heading = -InBoundary.Direction;
			}
			Crossing.Rotation = MakeRotation(Heading, InUpAxis);

			InOutPoints.Add(Crossing);
		}

		ApplyBuffer(InOutPoints, bStartSide, InBufferSquared);
		return true;
	}
}

namespace PCGExChainNetworkGeometry
{
	/** Writes a path of InNumPoints points straight into the data: InFill gives each point's transform and two tangents. */
	template <typename FillType>
	void WritePath(
		const TSharedRef<PCGExData::FPointIO>& InPathIO,
		const int32 InNumPoints,
		const FName InArriveName,
		const FName InLeaveName,
		const TSharedPtr<PCGExMT::FTaskManager>& InTaskManager,
		FillType&& InFill)
	{
		PCGExPointArrayDataHelpers::SetNumPointsAllocated(InPathIO->GetOut(), InNumPoints);
		PCGExClusters::Helpers::CleanupClusterData(InPathIO);

		PCGEX_MAKE_SHARED(PathFacade, PCGExData::FFacade, InPathIO)

		const TSharedPtr<PCGExData::TBuffer<FVector>> ArriveWriter = PathFacade->GetWritable<FVector>(InArriveName, FVector::ZeroVector, true, PCGExData::EBufferInit::New);
		const TSharedPtr<PCGExData::TBuffer<FVector>> LeaveWriter = PathFacade->GetWritable<FVector>(InLeaveName, FVector::ZeroVector, true, PCGExData::EBufferInit::New);

		TPCGValueRange<FTransform> Transforms = InPathIO->GetOut()->GetTransformValueRange();

		for (int32 i = 0; i < InNumPoints; i++)
		{
			FVector Arrive;
			FVector Leave;
			InFill(i, Transforms[i], Arrive, Leave);

			ArriveWriter->SetValue(i, Arrive);
			LeaveWriter->SetValue(i, Leave);
		}

		PathFacade->WriteFastest(InTaskManager);
	}
}

#pragma region FPCGExJunctionRadiusDetails

void FPCGExJunctionRadiusDetails::Resolve(
	const PCGExClusters::FChainNetwork& InNetwork,
	const TConstArrayView<double> InArmWidths,
	const TConstArrayView<double> InJunctionRadii,
	TArray<double>& OutArmRadii) const
{
	const int32 NumArms = InNetwork.Arms.Num();
	check(InArmWidths.Num() == NumArms);
	check(InJunctionRadii.Num() == InNetwork.Junctions.Num());

	OutArmRadii.SetNumUninitialized(NumArms);

	// Below this sine two arms run parallel and put no constraint on each other.
	constexpr double SinEpsilon = 1e-3;

	for (int32 JunctionIndex = 0; JunctionIndex < InNetwork.Junctions.Num(); JunctionIndex++)
	{
		const PCGExClusters::FChainJunction& Junction = InNetwork.Junctions[JunctionIndex];
		const double OwnRadius = InJunctionRadii[JunctionIndex];
		const int32 FirstArm = Junction.FirstArm;
		const int32 LastArm = FirstArm + Junction.NumArms;

		double SmallestWidth = TNumericLimits<double>::Max();
		double LargestWidth = 0;
		for (int32 ArmIndex = FirstArm; ArmIndex < LastArm; ArmIndex++)
		{
			SmallestWidth = FMath::Min(SmallestWidth, InArmWidths[ArmIndex]);
			LargestWidth = FMath::Max(LargestWidth, InArmWidths[ArmIndex]);
		}

		const double FitCap = LargestWidth > 0 ? Fit.Clamp * LargestWidth : 0;
		const double FitFallback = Fit.Fallback == EPCGExJunctionFitFallback::Smallest ? SmallestWidth : LargestWidth;
		const bool bFitEdges = Fit.Target == EPCGExJunctionFitTarget::Edges;

		for (int32 ArmIndex = FirstArm; ArmIndex < LastArm; ArmIndex++)
		{
			double Computed = 0;

			switch (Source)
			{
			case EPCGExJunctionRadiusSource::Manual:
				OutArmRadii[ArmIndex] = OwnRadius;
				continue;

			case EPCGExJunctionRadiusSource::ArmWidth:
				Computed = InArmWidths[ArmIndex];
				break;

			case EPCGExJunctionRadiusSource::LargestWidth:
				Computed = LargestWidth;
				break;

			case EPCGExJunctionRadiusSource::Fit:
				{
					const FVector& Direction = InNetwork.Arms[ArmIndex].Direction;
					bool bConstrained = false;

					for (int32 OtherIndex = FirstArm; OtherIndex < LastArm; OtherIndex++)
					{
						if (OtherIndex == ArmIndex)
						{
							continue;
						}

						const FVector& OtherDirection = InNetwork.Arms[OtherIndex].Direction;
						const double SinTheta = FVector::CrossProduct(Direction, OtherDirection).Size();
						if (SinTheta < SinEpsilon)
						{
							continue;
						}

						// Centerline: where the other strip's edge crosses this arm's centerline. Edges: where it crosses this strip's edge.
						const double Reach = bFitEdges
							? (InArmWidths[OtherIndex] + InArmWidths[ArmIndex] * FVector::DotProduct(Direction, OtherDirection)) / SinTheta
							: InArmWidths[OtherIndex] / SinTheta;

						Computed = FMath::Max(Computed, Reach);
						bConstrained = true;
					}

					if (!bConstrained)
					{
						Computed = FitFallback;
					}

					if (FitCap > 0)
					{
						Computed = FMath::Min(Computed, FitCap);
					}
				}
				break;

			default:
				ensureMsgf(false, TEXT("Unresolvable EPCGExJunctionRadiusSource (%d)"), static_cast<int32>(Source));
				OutArmRadii[ArmIndex] = OwnRadius;
				continue;
			}

			switch (Policy)
			{
			case EPCGExJunctionRadiusPolicy::Replace:
				OutArmRadii[ArmIndex] = Computed;
				break;
			case EPCGExJunctionRadiusPolicy::Min:
				OutArmRadii[ArmIndex] = FMath::Max(OwnRadius, Computed);
				break;
			case EPCGExJunctionRadiusPolicy::Max:
				OutArmRadii[ArmIndex] = FMath::Min(OwnRadius, Computed);
				break;
			case EPCGExJunctionRadiusPolicy::Offset:
				OutArmRadii[ArmIndex] = Computed + OwnRadius;
				break;
			default:
				ensureMsgf(false, TEXT("Unresolvable EPCGExJunctionRadiusPolicy (%d)"), static_cast<int32>(Policy));
				OutArmRadii[ArmIndex] = OwnRadius;
				break;
			}
		}
	}
}

#pragma endregion

namespace PCGExClusters
{
#pragma region FSpanPolyline

	void FSpanPolyline::Init(const FChainNetwork& InNetwork, const int32 InSpanIndex)
	{
		TArray<int32> Nodes;
		InNetwork.GetNodes(InSpanIndex, Nodes);
		Init(*InNetwork.GetCluster(), Nodes, InNetwork.Spans[InSpanIndex].bClosedLoop, InNetwork.GetUpAxis());
	}

	void FSpanPolyline::Init(const FCluster& InCluster, const TConstArrayView<int32> InNodes, const bool bInClosedLoop, const FVector& InUpAxis)
	{
		UpAxis = InUpAxis;
		bClosedLoop = bInClosedLoop;

		const int32 NumNodes = InNodes.Num();
		Points.SetNum(NumNodes);

		for (int32 i = 0; i < NumNodes; i++)
		{
			const FVector Position = InCluster.GetPos(InNodes[i]);

			FVector Forward = FVector::ForwardVector;
			if (NumNodes > 1)
			{
				if (i == 0 && !bClosedLoop)
				{
					Forward = (InCluster.GetPos(InNodes[1]) - Position).GetSafeNormal();
				}
				else if (i == NumNodes - 1 && !bClosedLoop)
				{
					Forward = (Position - InCluster.GetPos(InNodes[i - 1])).GetSafeNormal();
				}
				else
				{
					const FVector FromPrev = (Position - InCluster.GetPos(InNodes[i == 0 ? NumNodes - 1 : i - 1])).GetSafeNormal();
					const FVector ToNext = (InCluster.GetPos(InNodes[(i + 1) % NumNodes]) - Position).GetSafeNormal();
					Forward = (FromPrev + ToNext).GetSafeNormal();

					// A full turn back has no average heading.
					if (Forward.IsNearlyZero())
					{
						Forward = ToNext;
					}
				}
			}

			FSpanPoint& Point = Points[i];
			Point.Position = Position;
			Point.Rotation = PCGExChainNetworkGeometry::MakeRotation(Forward, UpAxis);
			Point.TangentLength = 0;
			Point.Node = InNodes[i];
		}
	}

	bool FSpanPolyline::FitEnds(const FSpanStop* InStart, const FSpanStop* InEnd, const FSpanFitSettings& InSettings)
	{
		if (Points.IsEmpty())
		{
			return false;
		}

		const double BufferSquared = InSettings.TrimBuffer * InSettings.TrimBuffer;

		if (InStart)
		{
			if (!InSettings.bTrim)
			{
				Points[0].Position += Points[0].Rotation.RotateVector(FVector::ForwardVector) * InStart->Radius;
			}
			else if (!PCGExChainNetworkGeometry::TrimEnd(Points, true, *InStart, InSettings.Boundary, BufferSquared, InSettings.bInterpolateTangentLength, UpAxis))
			{
				return false;
			}
		}

		if (InEnd)
		{
			if (!InSettings.bTrim)
			{
				Points.Last().Position += Points.Last().Rotation.RotateVector(FVector::BackwardVector) * InEnd->Radius;
			}
			else if (!PCGExChainNetworkGeometry::TrimEnd(Points, false, *InEnd, InSettings.Boundary, BufferSquared, InSettings.bInterpolateTangentLength, UpAxis))
			{
				return false;
			}
		}

		return Points.Num() >= 2;
	}

	bool FSpanPolyline::FitToJunctions(const FChainNetwork& InNetwork, const int32 InSpanIndex, const TConstArrayView<double> InArmRadii, const FSpanFitSettings& InSettings)
	{
		const FChainSpan& Span = InNetwork.Spans[InSpanIndex];

		if (Points.IsEmpty())
		{
			return false;
		}

		if (!Span.bClosedLoop)
		{
			FSpanStop StartStop;
			FSpanStop EndStop;

			if (Span.StartArm != -1)
			{
				StartStop = PCGExChainNetworkGeometry::MakeStop(InNetwork, Span.StartArm, InArmRadii);
			}

			if (Span.EndArm != -1)
			{
				EndStop = PCGExChainNetworkGeometry::MakeStop(InNetwork, Span.EndArm, InArmRadii);
			}

			return FitEnds(Span.StartArm != -1 ? &StartStop : nullptr, Span.EndArm != -1 ? &EndStop : nullptr, InSettings);
		}

		if (Span.StartArm == -1 && Span.EndArm == -1)
		{
			return Points.Num() >= 2;
		}

		// Anchored on a junction, the loop is an open run from the junction's boundary back to it.
		bClosedLoop = false;

		if (!InSettings.bTrim)
		{
			return Points.Num() >= 2;
		}

		const double BufferSquared = InSettings.TrimBuffer * InSettings.TrimBuffer;

		if (Span.StartArm != -1)
		{
			// Point 0 sits on the junction's node: moving it onto the boundary cuts the first edge there.
			Points[0].Position = PCGExChainNetworkGeometry::GetSnap(PCGExChainNetworkGeometry::MakeStop(InNetwork, Span.StartArm, InArmRadii));
			PCGExChainNetworkGeometry::ApplyBuffer(Points, true, BufferSquared);
		}

		if (Span.EndArm != -1)
		{
			// The last point is a node of its own, so the edge coming back gets a new point on the boundary.
			const FSpanStop Stop = PCGExChainNetworkGeometry::MakeStop(InNetwork, Span.EndArm, InArmRadii);
			const FVector Snap = PCGExChainNetworkGeometry::GetSnap(Stop);

			FVector Heading = (Snap - Points.Last().Position).GetSafeNormal();
			if (Heading.IsNearlyZero())
			{
				Heading = -Stop.Direction;
			}

			FSpanPoint Crossing;
			Crossing.Position = Snap;
			Crossing.Rotation = PCGExChainNetworkGeometry::MakeRotation(Heading, UpAxis);
			Crossing.TangentLength = Points.Last().TangentLength;
			Points.Add(Crossing);

			PCGExChainNetworkGeometry::ApplyBuffer(Points, false, BufferSquared);
		}

		return Points.Num() >= 2;
	}

	void FSpanPolyline::ComputeTangents(const ESpanTangentMode InMode, const double InScale, const bool bClampToShortNeighbor)
	{
		const int32 NumPoints = Points.Num();
		if (NumPoints < 2)
		{
			return;
		}

		const bool bCatmullRom = InMode == ESpanTangentMode::CatmullRom;
		const bool bNeedNeighborDistances = !bCatmullRom || bClampToShortNeighbor;

		for (int32 i = 0; i < NumPoints; i++)
		{
			const FVector& Position = Points[i].Position;

			FVector Prev;
			FVector Next;
			if (bClosedLoop)
			{
				Prev = Points[(i - 1 + NumPoints) % NumPoints].Position;
				Next = Points[(i + 1) % NumPoints].Position;
			}
			else if (i == 0)
			{
				Next = Points[1].Position;
				Prev = Position - (Next - Position);
			}
			else if (i == NumPoints - 1)
			{
				Prev = Points[NumPoints - 2].Position;
				Next = Position + (Position - Prev);
			}
			else
			{
				Prev = Points[i - 1].Position;
				Next = Points[i + 1].Position;
			}

			const FVector Heading = (Next - Prev).GetSafeNormal();
			if (!Heading.IsNearlyZero())
			{
				Points[i].Rotation = PCGExChainNetworkGeometry::MakeRotation(Heading, UpAxis);
			}

			const double DistanceToPrev = bNeedNeighborDistances ? FVector::Dist(Position, Prev) : 0.0;
			const double DistanceToNext = bNeedNeighborDistances ? FVector::Dist(Position, Next) : 0.0;

			double Length = bCatmullRom
				? FVector::Dist(Prev, Next) / 6.0
				: (DistanceToPrev + DistanceToNext) * 0.5 / 3.0;

			// One length serves both tangents: a third of the shorter neighbour is the most that cannot overshoot it.
			if (bClampToShortNeighbor)
			{
				Length = FMath::Min(Length, FMath::Min(DistanceToPrev, DistanceToNext) / 3.0);
			}

			Points[i].TangentLength = static_cast<float>(Length * InScale);
		}
	}

#pragma endregion

#pragma region Paths

	void WriteTangentPath(
		const TSharedRef<PCGExData::FPointIO>& InPathIO,
		const TConstArrayView<FTransform> InTransforms,
		const TConstArrayView<FVector> InArrive,
		const TConstArrayView<FVector> InLeave,
		const FName InArriveName,
		const FName InLeaveName,
		const TSharedPtr<PCGExMT::FTaskManager>& InTaskManager)
	{
		check(InArrive.Num() == InTransforms.Num() && InLeave.Num() == InTransforms.Num());

		PCGExChainNetworkGeometry::WritePath(
			InPathIO, InTransforms.Num(), InArriveName, InLeaveName, InTaskManager,
			[&](const int32 Index, FTransform& OutTransform, FVector& OutArrive, FVector& OutLeave)
			{
				OutTransform = InTransforms[Index];
				OutArrive = InArrive[Index];
				OutLeave = InLeave[Index];
			});
	}

	void WriteSpanPath(
		const TSharedRef<PCGExData::FPointIO>& InPathIO,
		const TConstArrayView<FSpanPoint> InPoints,
		const FName InArriveName,
		const FName InLeaveName,
		const TSharedPtr<PCGExMT::FTaskManager>& InTaskManager)
	{
		PCGExChainNetworkGeometry::WritePath(
			InPathIO, InPoints.Num(), InArriveName, InLeaveName, InTaskManager,
			[&](const int32 Index, FTransform& OutTransform, FVector& OutArrive, FVector& OutLeave)
			{
				const FSpanPoint& Point = InPoints[Index];

				// A Bezier handle is a third of the Hermite tangent a spline point stores, and both tangents run along travel.
				const FVector Tangent = Point.Rotation.RotateVector(FVector::ForwardVector) * (3.0 * Point.TangentLength);

				OutTransform = FTransform(Point.Rotation, Point.Position);
				OutArrive = Tangent;
				OutLeave = Tangent;
			});
	}

	void WriteJunctionPath(const TSharedRef<PCGExData::FPointIO>& InPathIO, const TConstArrayView<FJunctionMouth> InMouths)
	{
		const int32 NumMouths = InMouths.Num();

		PCGExPointArrayDataHelpers::SetNumPointsAllocated(InPathIO->GetOut(), NumMouths * 2);
		TPCGValueRange<FTransform> Transforms = InPathIO->GetOut()->GetTransformValueRange();

		for (int32 i = 0; i < NumMouths; i++)
		{
			const FJunctionMouth& Mouth = InMouths[i];

			const FVector Left = Mouth.Position + Mouth.Rotation.RotateVector(FVector::LeftVector) * Mouth.HalfWidth;
			const FVector Right = Mouth.Position + Mouth.Rotation.RotateVector(FVector::RightVector) * Mouth.HalfWidth;

			Transforms[i * 2] = FTransform(Mouth.Rotation, Right);
			Transforms[i * 2 + 1] = FTransform(Mouth.Rotation, Left);
		}

		Helpers::CleanupClusterData(InPathIO);
		PCGExPaths::Helpers::SetClosedLoop(InPathIO->GetOut(), true);
	}

#pragma endregion
}
