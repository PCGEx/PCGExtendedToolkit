// Copyright 2026 Timothé Lapetite and contributors
// Released under the MIT license https://opensource.org/license/MIT/

#pragma once

#include "CoreMinimal.h"
#include "Clusters/Artifacts/PCGExChainNetwork.h"

#include "PCGExChainNetworkGeometry.generated.h"

namespace PCGExData
{
	class FPointIO;
}

namespace PCGExMT
{
	class FTaskManager;
}

UENUM()
enum class EPCGExJunctionRadiusSource : uint8
{
	Manual       = 0 UMETA(DisplayName = "Manual", ToolTip="Every arm takes the junction's own radius."),
	ArmWidth     = 1 UMETA(DisplayName = "Arm Width", ToolTip="Each arm takes its own width."),
	LargestWidth = 2 UMETA(DisplayName = "Largest Width", ToolTip="Every arm takes the largest width found at the junction."),
	Fit          = 3 UMETA(DisplayName = "Fit", ToolTip="Each arm's radius is fitted to clear the strips of the other arms, from their widths and the angles between them."),
};

UENUM()
enum class EPCGExJunctionRadiusPolicy : uint8
{
	Replace = 0 UMETA(DisplayName = "Replace", ToolTip="The computed value replaces the junction's own radius."),
	Min     = 1 UMETA(DisplayName = "Use as Min", ToolTip="radius = max(own, computed). The computed value is a floor."),
	Max     = 2 UMETA(DisplayName = "Use as Max", ToolTip="radius = min(own, computed). The computed value is a ceiling."),
	Offset  = 3 UMETA(DisplayName = "Additive", ToolTip="radius = computed + own. The junction's own radius is a uniform margin."),
};

UENUM()
enum class EPCGExJunctionFitTarget : uint8
{
	Centerline = 0 UMETA(DisplayName = "Centerline", ToolTip="Far enough that no other arm's strip reaches this arm's centerline."),
	Edges      = 1 UMETA(DisplayName = "Edges", ToolTip="Far enough that this arm's strip and the other arms' strips no longer overlap."),
};

UENUM()
enum class EPCGExJunctionFitFallback : uint8
{
	Smallest = 0 UMETA(DisplayName = "Smallest Width", ToolTip="An arm no other arm constrains takes the smallest width found at the junction."),
	Largest  = 1 UMETA(DisplayName = "Largest Width", ToolTip="An arm no other arm constrains takes the largest width found at the junction."),
};

USTRUCT(BlueprintType)
struct PCGEXGRAPHS_API FPCGExJunctionFitDetails
{
	GENERATED_BODY()

	FPCGExJunctionFitDetails() = default;

	/** What a fitted radius has to clear. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Settings, meta=(PCG_Overridable))
	EPCGExJunctionFitTarget Target = EPCGExJunctionFitTarget::Centerline;

	/** Cap for fitted radii at acute angles, as a multiple of the largest width at the junction. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Settings, meta=(PCG_Overridable, ClampMin="1.0", UIMin="1.0"))
	double Clamp = 4.0;

	/** Radius of an arm no other arm constrains: a dead end, or arms that run parallel. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Settings, meta=(PCG_Overridable))
	EPCGExJunctionFitFallback Fallback = EPCGExJunctionFitFallback::Smallest;
};

/**
 * Sizes each arm of a junction: how far from the junction's node its span stops.
 * The junction's own radius and the arm widths are the caller's to read; this only combines them.
 */
USTRUCT(BlueprintType)
struct PCGEXGRAPHS_API FPCGExJunctionRadiusDetails
{
	GENERATED_BODY()

	FPCGExJunctionRadiusDetails() = default;

	/** Where each arm's radius comes from. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Settings, meta=(PCG_Overridable))
	EPCGExJunctionRadiusSource Source = EPCGExJunctionRadiusSource::Manual;

	/** How the computed value combines with the junction's own radius. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Settings, meta=(PCG_Overridable, EditCondition="Source != EPCGExJunctionRadiusSource::Manual", EditConditionHides))
	EPCGExJunctionRadiusPolicy Policy = EPCGExJunctionRadiusPolicy::Replace;

	/** Fit parameters. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Settings, meta=(PCG_Overridable, EditCondition="Source == EPCGExJunctionRadiusSource::Fit", EditConditionHides))
	FPCGExJunctionFitDetails Fit;

	/**
	 * InArmWidths is parallel to the network's arms: the half-width of what runs along each, or any other measure the caller
	 * sizes junctions by. InJunctionRadii is parallel to its junctions. OutArmRadii is parallel to its arms.
	 */
	void Resolve(
		const PCGExClusters::FChainNetwork& InNetwork,
		TConstArrayView<double> InArmWidths,
		TConstArrayView<double> InJunctionRadii,
		TArray<double>& OutArmRadii) const;
};

namespace PCGExClusters
{
	enum class ESpanTangentMode : uint8
	{
		/** A third of the average distance to the two neighbours. */
		Average,
		/** A sixth of the distance between the two neighbours. */
		CatmullRom,
	};

	/** One point of a span's polyline. */
	struct PCGEXGRAPHS_API FSpanPoint
	{
		FVector Position = FVector::ZeroVector;

		/** X runs along the direction of travel, Z leans toward the polyline's up axis. */
		FRotator Rotation = FRotator::ZeroRotator;

		/** Length of the Bezier handle on each side of the point, along X: a third of the spline tangent there. Zero until a caller or ComputeTangents sets it. */
		float TangentLength = 0;

		/** Cluster node the point sits on, -1 for a point added where the span crosses a junction's radius. */
		int32 Node = -1;
	};

	/** What a span is cut against at a junction. */
	enum class ESpanBoundary : uint8
	{
		/** The plane across the arm, a radius away along it: a flat mouth, however far the span strays sideways. */
		Plane,
		/** A radius away from the junction's node, in any direction. */
		Sphere,
	};

	struct PCGEXGRAPHS_API FSpanFitSettings
	{
		/** Cut the span where it crosses each junction's radius. Off, each end is only pushed out by its radius, along its heading. */
		bool bTrim = true;

		/** What the cut is made against. An arm whose radius is zero or less is never cut. */
		ESpanBoundary Boundary = ESpanBoundary::Plane;

		/** Once cut, points closer than this to the cut are dropped. */
		double TrimBuffer = 0;

		/** A point added by a cut takes a tangent length interpolated between the two points it falls between. */
		bool bInterpolateTangentLength = false;
	};

	/** Where one end of a polyline stops: Radius away from Center. */
	struct PCGEXGRAPHS_API FSpanStop
	{
		FVector Center = FVector::ZeroVector;

		/** Unit vector along which the polyline leaves Center. */
		FVector Direction = FVector::ForwardVector;
		double Radius = 0;
	};

	/**
	 * The points of one span, from its nodes to a polyline that stops at the junctions it ends on.
	 * Call order: Init, then whatever the caller sets per point through FSpanPoint::Node, then FitToJunctions, then ComputeTangents.
	 */
	class PCGEXGRAPHS_API FSpanPolyline
	{
	public:
		TArray<FSpanPoint> Points;

		/** The last point leads back to the first. FitToJunctions clears it for a loop anchored on a junction, which becomes an open run. */
		bool bClosedLoop = false;

		/** One point per node of the span, in travel order, each heading along the average of the two edges it sits between. */
		void Init(const FChainNetwork& InNetwork, int32 InSpanIndex);

		/** Same, over nodes the caller lists itself. */
		void Init(const FCluster& InCluster, TConstArrayView<int32> InNodes, bool bInClosedLoop, const FVector& InUpAxis = FVector::UpVector);

		/**
		 * Stops each end at its arm's radius; a leaf end is left alone. InArmRadii is parallel to the network's arms.
		 * False when nothing usable is left: the span lies inside a junction, or fewer than two points remain.
		 */
		bool FitToJunctions(const FChainNetwork& InNetwork, int32 InSpanIndex, TConstArrayView<double> InArmRadii, const FSpanFitSettings& InSettings);

		/**
		 * Stops each end of an open polyline at a stop the caller gives; a null stop leaves that end alone. For ends that
		 * are no arm of a network, or a loop the caller lays out as an open run. Returns as FitToJunctions does.
		 */
		bool FitEnds(const FSpanStop* InStart, const FSpanStop* InEnd, const FSpanFitSettings& InSettings);

		/** Turns every point to face from its previous neighbour to its next one and sets its tangent length. Ends mirror their only neighbour. */
		void ComputeTangents(ESpanTangentMode InMode, double InScale = 1, bool bClampToShortNeighbor = false);

	private:
		FVector UpAxis = FVector::UpVector;
	};

	/** Where one arm opens onto its junction. */
	struct PCGEXGRAPHS_API FJunctionMouth
	{
		FVector Position = FVector::ZeroVector;

		/** Y runs across the mouth. */
		FRotator Rotation = FRotator::ZeroRotator;
		double HalfWidth = 0;
	};

	/**
	 * Writes a path: one path point per transform, its arrive and leave tangents as two FVector attributes. The three views are parallel.
	 * The attributes' write is scheduled on InTaskManager: anything else written to the data must be written before the call.
	 */
	PCGEXGRAPHS_API void WriteTangentPath(
		const TSharedRef<PCGExData::FPointIO>& InPathIO,
		TConstArrayView<FTransform> InTransforms,
		TConstArrayView<FVector> InArrive,
		TConstArrayView<FVector> InLeave,
		FName InArriveName,
		FName InLeaveName,
		const TSharedPtr<PCGExMT::FTaskManager>& InTaskManager);

	/**
	 * WriteTangentPath over span points. Arrive and leave are spline tangents, both along the point's X at three times its handle
	 * length: a spline built from them follows the Bezier the handles describe. Same call-order contract.
	 */
	PCGEXGRAPHS_API void WriteSpanPath(
		const TSharedRef<PCGExData::FPointIO>& InPathIO,
		TConstArrayView<FSpanPoint> InPoints,
		FName InArriveName,
		FName InLeaveName,
		const TSharedPtr<PCGExMT::FTaskManager>& InTaskManager);

	/** Writes a junction's outline as a closed path: the right then the left corner of each mouth, in the order given. */
	PCGEXGRAPHS_API void WriteJunctionPath(const TSharedRef<PCGExData::FPointIO>& InPathIO, TConstArrayView<FJunctionMouth> InMouths);
}
