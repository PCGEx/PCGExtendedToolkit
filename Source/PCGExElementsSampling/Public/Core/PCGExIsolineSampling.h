// Copyright 2026 Timothé Lapetite and contributors
// Released under the MIT license https://opensource.org/license/MIT/

#pragma once

#include "CoreMinimal.h"
#include "Core/PCGExDensitySampling.h"
#include "Core/PCGExIsolineContouring.h"
#include "Core/PCGExSurfaceSamplingCommon.h"
#include "Elements/PCGProjectionParams.h"

#include "PCGExIsolineSampling.generated.h"

class UPCGBasePointData;
class UPCGSpatialData;
class UPCGSurfaceData;
struct FPCGExContext;

namespace PCGExData
{
	class FPointIO;
}

UENUM()
enum class EPCGExIsolineSource : uint8
{
	Elevation = 0 UMETA(DisplayName = "Elevation", ToolTip="World Z of the surface."),
	Attribute = 1 UMETA(DisplayName = "Attribute", ToolTip="An attribute or point property of the projected point, such as a landscape layer or $Color.R."),
};

UENUM()
enum class EPCGExIsolineLevelMode : uint8
{
	Range         = 0 UMETA(DisplayName = "Range", ToolTip="Every Start + K x Increment up to End, End included."),
	List          = 1 UMETA(DisplayName = "List", ToolTip="An explicit list of values."),
	AutoIncrement = 2 UMETA(DisplayName = "Auto (Increment)", ToolTip="Every Offset + K x Increment inside the sampled values. Partitions agree on the levels."),
	AutoCount     = 3 UMETA(DisplayName = "Auto (Count)", ToolTip="A number of levels evenly spread inside the sampled values. Each partition picks its own."),
};

UENUM()
enum class EPCGExIsolineOutputMode : uint8
{
	Paths  = 0 UMETA(DisplayName = "Paths", ToolTip="One path per line. Line values are @Data attributes and tags."),
	Merged = 1 UMETA(DisplayName = "Merged", ToolTip="One point data per surface, lines back to back. Line values are point attributes."),
};

UENUM()
enum class EPCGExIsolineOrientation : uint8
{
	None               = 0 UMETA(DisplayName = "None", ToolTip="Points keep the world's axes."),
	AlongLine          = 1 UMETA(DisplayName = "Along Line", ToolTip="X follows the line, with the higher side on the point's left (-Y). Z stays up."),
	AlongLineAndNormal = 2 UMETA(DisplayName = "Along Line + Surface Normal", ToolTip="Z is the surface normal; X follows the line as closely as that allows."),
};

/** Isolines of a scalar read off a surface: the per-surface job that samples the lattice, contours it and writes the lines. */
namespace PCGExIsolines
{
	/** Everything a surface job reads; built once per execution. */
	struct PCGEXELEMENTSSAMPLING_API FConfig
	{
		EPCGExIsolineSource Source = EPCGExIsolineSource::Elevation;

		/** Attribute source only: one channel, no factor. */
		PCGExDensitySampling::FDensityModel Model;

		/** Lattice step, in cm. Aligned to a landscape, it rounds to whole landscape quads. */
		double Resolution = 100;
		bool bAlignToLandscapeVertices = true;

		EPCGExIsolineLevelMode LevelMode = EPCGExIsolineLevelMode::Range;

		/** Range and List only, resolved once. The auto modes resolve theirs per surface from the three fields below. */
		FLevelSet Levels;
		double Increment = 100;
		double Offset = 0;
		int32 Count = 10;

		/** A level is major when its step from the levels' anchor is a multiple of MajorEvery. */
		bool bMarkMajor = false;
		int32 MajorEvery = 5;

		/** Lines with fewer points, or shorter than MinLength (cm, measured before any surface re-projection), are dropped. */
		bool bUseMinPointCount = false;
		int32 MinPointCount = 3;
		bool bUseMinLength = false;
		double MinLength = 100;

		/** Contours every cell the domain touches and cuts the lines at the domain's border, instead of whole cells. */
		bool bCutAtDomain = false;

		/** Drops the pieces of line whose middle lies outside the job's bounding shape. */
		bool bClipToBoundingShape = false;

		EPCGExIsolineOutputMode OutputMode = EPCGExIsolineOutputMode::Paths;
		FName OutputPin = NAME_None;
		EPCGExIsolineOrientation Orientation = EPCGExIsolineOrientation::AlongLine;
		FVector PointExtents = FVector(50);

		/** Projects every output point again, into the output's metadata: the surface's attributes and the exact position. */
		bool bOutputSurfaceAttributes = false;

		/** Line values: @Data attributes and tags in Paths, point attributes in Merged. */
		bool bWriteLevel = true;
		FName LevelAttributeName = FName("Level");
		bool bWriteLevelIndex = false;
		FName LevelIndexAttributeName = FName("LevelIndex");
		bool bWriteLineIndex = false;
		FName LineIndexAttributeName = FName("LineIndex");
		FName MajorAttributeName = FName("Major");
		bool bWriteEnclosure = false;
		FName EnclosureAttributeName = FName("Enclosure");

		/** Point values, from the lattice around each point. */
		bool bWriteSteepness = false;
		FName SteepnessAttributeName = FName("Steepness");
		bool bWriteUphill = false;
		FName UphillAttributeName = FName("Uphill");
		bool bWriteNormal = false;
		FName NormalAttributeName = FName("Normal");

		FPCGProjectionParams ProjectionParams;

		bool WritesPointValues() const { return bWriteSteepness || bWriteUphill || bWriteNormal; }

		/** Whether points need the gradient and the normal of the surface around them. */
		bool NeedsSurfaceFrame() const { return WritesPointValues() || Orientation == EPCGExIsolineOrientation::AlongLineAndNormal; }
	};

	struct FSurfaceLattice;
	struct FOutputLine;
	struct FPointWriters;

	/** Contours one surface into its outputs. Run() is self-contained and may run on any thread. */
	class PCGEXELEMENTSSAMPLING_API FSurfaceJob : public TSharedFromThis<FSurfaceJob>
	{
	public:
		TSharedPtr<const FConfig> Config;
		const UPCGSurfaceData* Surface = nullptr;

		/** Read only with Clip to Bounding Shape on; null clips nothing. */
		const UPCGSpatialData* BoundingShape = nullptr;

		/** Tags of the surface's input, forwarded to every output. */
		TSet<FString> Tags;

		/** Merged: the one data, set by the owner before Run(). Paths: one per line, in line order, created by Run(); an
		 *  entry is null when its data could not be created. */
		TArray<TSharedPtr<PCGExData::FPointIO>> Outputs;

		/** Contoured area in grid space. A lattice cell belongs to this job when its (I, J) node lies in [Min, Max) in XY, so
		 *  jobs over adjacent domains share no cell and leave none out. Cutting at the domain instead takes every cell the
		 *  domain touches and cuts the lines at its border. */
		FBox Domain = FBox(EForceInit::ForceInit);

		/** Initializes an output from the surface; its metadata is inherited only with surface attributes on. */
		void InitializeOutputData(const TSharedPtr<PCGExData::FPointIO>& InOutput) const;

		/** Sets up the lattice frame and the pre-projection. False leaves the outputs as they are. */
		bool Prepare(FPCGExContext* InContext, const FBox& InDomain);

		/** Same, on a lattice frame the caller chose instead of the surface's own. */
		bool Prepare(FPCGExContext* InContext, const FBox& InDomain, const PCGExSurfaceSampling::FLatticeFrame& InFrame);

		bool IsPrepared() const { return bPrepared; }

		/** Box to prime the surface's spatial queries over before Run(). */
		FBox GetQueryBounds() const;

		void Run(FPCGExContext* InContext);

		/** Attributes the source asked for and never found, gathered by Run(). */
		TSet<FName> MissingAttributes;

		/** Set by Run() when no lattice node lies in the domain, so the job had no cell to contour. Never set when cutting
		 *  at the domain. */
		bool bDomainHoldsNoNode = false;

	private:
		FBox2D DomainXY = FBox2D(EForceInit::ForceInit);
		PCGExDensitySampling::FPreProjection PreProjection;
		PCGExSurfaceSampling::FLatticeFrame Frame;

		/** World lattice cells that may belong to the domain: [CandidateMin, CandidateMax) on each axis. */
		FIntPoint CandidateMin = FIntPoint::ZeroValue;
		FIntPoint CandidateMax = FIntPoint::ZeroValue;

		/** Subtracted from stored world Z. Derived from the surface, not the domain, so partitions round a node alike. */
		double ElevationBias = 0;

		/** Tilted surfaces: a projected node's XY is not its lattice XY, so the whole position is kept. */
		bool bKeepNodePositions = false;

		bool bPrepared = false;

		mutable FCriticalSection MissingLock;

		/** Nodes sampled around the owned cells and never contoured: with them, the surface frame of a node on a domain's
		 *  border reads the same neighbors from both sides. */
		int32 GetHalo() const;

		/** Grid-space position of world lattice node (InI, InJ). */
		FVector2D GetNodePosition(int32 InI, int32 InJ) const;

		/** Whether this job contours world lattice cell (InI, InJ). */
		bool TakesCell(int32 InI, int32 InJ) const;

		bool BuildLattice(FPCGExContext* InContext, FSurfaceLattice& OutLattice);
		bool Sample(FPCGExContext* InContext, FSurfaceLattice& InOutLattice);
		const FLevelSet* ResolveLevels(FPCGExContext* InContext, const FSurfaceLattice& InLattice, FLevelSet& OutAutoLevels) const;

		/** Grid-space position of a contour vertex. */
		FVector2D GetVertexGridPosition(const FVector2D& InVertex) const;
		FVector GetVertexPosition(const FSurfaceLattice& InLattice, const FVector2D& InVertex, double InLevel) const;
		void BuildPositions(const FSurfaceLattice& InLattice, const FLevelSet& InLevels, const FContours& InContours, TArray<FVector>& OutPositions) const;

		/** Position of a lattice node, less the elevation bias on Z: only differences between nodes are read. */
		FVector GetNodeSurfacePosition(const FSurfaceLattice& InLattice, int32 InNode) const;

		/** Horizontal gradient of the contoured value, per cm, and the surface's up-facing normal. */
		void GetNodeFrame(const FSurfaceLattice& InLattice, int32 InNode, FVector2D& OutGradient, FVector& OutNormal) const;
		void GetVertexFrame(const FSurfaceLattice& InLattice, const FVector2D& InVertex, FVector2D& OutGradient, FVector& OutNormal) const;

		/** Cuts the lines at the domain's border. A cut point is no longer on a lattice edge. */
		void CutAtDomain(const FSurfaceLattice& InLattice, FContours& InOutContours, TArray<FVector>& InOutPositions) const;

		/** Drops the segments whose middle the bounding shape does not hold. Lines end within a segment of the shape. */
		void ClipToBoundingShape(FContours& InOutContours, TArray<FVector>& InOutPositions) const;

		/** Applies the minimum filters and resolves each kept line's values. */
		void SelectLines(const FLevelSet& InLevels, const FContours& InContours, TConstArrayView<FVector> InPositions, TArray<FOutputLine>& OutLines) const;

		/** Writes one line's points into OutData from InOffset on. Surface attributes move InOutPositions onto the surface. */
		void FillLine(
			const FSurfaceLattice& InLattice, const FContours& InContours, const FOutputLine& InLine, int32 InLineIndex, int32 InOffset,
			TArrayView<FVector> InOutPositions, UPCGBasePointData* OutData, const FPointWriters& InWriters) const;

		void WritePaths(FPCGExContext* InContext, const FSurfaceLattice& InLattice, const FContours& InContours, const TArray<FOutputLine>& InLines, TArrayView<FVector> InOutPositions);
		void WriteMerged(const FSurfaceLattice& InLattice, const FContours& InContours, const TArray<FOutputLine>& InLines, TArrayView<FVector> InOutPositions) const;
	};
}
