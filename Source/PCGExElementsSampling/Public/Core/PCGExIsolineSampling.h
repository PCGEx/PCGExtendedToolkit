// Copyright 2026 Timothé Lapetite and contributors
// Released under the MIT license https://opensource.org/license/MIT/

#pragma once

#include "CoreMinimal.h"
#include "Core/PCGExDensitySampling.h"
#include "Core/PCGExIsolineContouring.h"
#include "Core/PCGExSurfaceSamplingCommon.h"
#include "Elements/PCGProjectionParams.h"
#include "Metadata/PCGAttributePropertySelector.h"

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

/** What isolines are drawn from and how they come out: the settings a node shows and a surface job reads. */
USTRUCT(BlueprintType)
struct PCGEXELEMENTSSAMPLING_API FPCGExIsolineDetails
{
	GENERATED_BODY()

	/** The value the lines follow. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta = (PCG_Overridable))
	EPCGExIsolineSource ScalarSource = EPCGExIsolineSource::Elevation;

	/** Attribute or point property of the projected point, such as a landscape layer or $Color.R. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta = (PCG_Overridable, DisplayName = " └─ Attribute", EditCondition = "ScalarSource == EPCGExIsolineSource::Attribute", EditConditionHides))
	FPCGAttributePropertyInputSelector SourceAttribute = FPCGAttributePropertySelector::CreateAttributeSelector<FPCGAttributePropertyInputSelector>(NAME_None);

	/** Spacing of the sampled lattice, in cm: the size of the smallest feature a line can follow. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta = (ClampMin = "1", PCG_Overridable))
	double Resolution = 100;

	/** On a landscape, lattice nodes sit on its vertices and Resolution rounds to whole quads. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta = (PCG_Overridable, DisplayName = "Align to Landscape"))
	bool bAlignToLandscapeVertices = true;

	/** How the values to draw lines at are chosen. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Settings|Levels", meta = (PCG_Overridable, DisplayName = "Mode"))
	EPCGExIsolineLevelMode LevelMode = EPCGExIsolineLevelMode::Range;

	/** First level. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Settings|Levels", meta = (PCG_Overridable, DisplayName = " ├─ Start", EditCondition = "LevelMode == EPCGExIsolineLevelMode::Range", EditConditionHides))
	double RangeStart = 0;

	/** Last level, included when a step lands on it. Below Start, the levels run downward from Start. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Settings|Levels", meta = (PCG_Overridable, DisplayName = " ├─ End", EditCondition = "LevelMode == EPCGExIsolineLevelMode::Range", EditConditionHides))
	double RangeEnd = 1000;

	/** Levels are this value plus whole multiples of Increment, so every partition draws the same ones. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Settings|Levels", meta = (PCG_Overridable, DisplayName = " ├─ Offset", EditCondition = "LevelMode == EPCGExIsolineLevelMode::AutoIncrement", EditConditionHides))
	double LevelOffset = 0;

	/** Distance between two consecutive levels. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Settings|Levels", meta = (PCG_Overridable, DisplayName = " └─ Increment", EditCondition = "LevelMode == EPCGExIsolineLevelMode::Range || LevelMode == EPCGExIsolineLevelMode::AutoIncrement", EditConditionHides))
	double LevelIncrement = 100;

	/** The values to draw lines at, in any order. Duplicates are drawn once. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Settings|Levels", meta = (PCG_NotOverridable, DisplayName = " └─ Levels", EditCondition = "LevelMode == EPCGExIsolineLevelMode::List", EditConditionHides))
	TArray<double> LevelList;

	/** Number of levels, evenly spread strictly inside the values sampled on each surface. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Settings|Levels", meta = (ClampMin = "1", PCG_Overridable, DisplayName = " └─ Count", EditCondition = "LevelMode == EPCGExIsolineLevelMode::AutoCount", EditConditionHides))
	int32 LevelCount = 10;

	/** Toggles Major Every. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Settings|Levels", meta = (PCG_NotOverridable, InlineEditConditionToggle))
	bool bUseMajorLevels = false;

	/** When enabled, every Nth level is major, counted from Start, from Offset, or from the first value of the list. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Settings|Levels", meta = (ClampMin = "1", PCG_Overridable, DisplayName = "Major Every", EditCondition = "bUseMajorLevels"))
	int32 MajorEvery = 5;

	/** Toggles Min Point Count. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Settings|Filtering", meta = (PCG_NotOverridable, InlineEditConditionToggle))
	bool bUseMinPointCount = false;

	/** When enabled, lines with fewer points are dropped. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Settings|Filtering", meta = (ClampMin = "2", PCG_Overridable, DisplayName = "Min Point Count", EditCondition = "bUseMinPointCount"))
	int32 MinPointCount = 3;

	/** Toggles Min Length. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Settings|Filtering", meta = (PCG_NotOverridable, InlineEditConditionToggle))
	bool bUseMinLength = false;

	/** When enabled, lines shorter than this are dropped, in cm. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Settings|Filtering", meta = (ClampMin = "0", PCG_Overridable, DisplayName = "Min Length", EditCondition = "bUseMinLength"))
	double MinLength = 100;

	/** Cut lines exactly at the bounds they are drawn in. Off, they stop on whole lattice cells: partitions still meet
	 *  without overlap or gap, but a line can end up to one cell off the bounds. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Settings|Filtering", meta = (PCG_Overridable))
	bool bCutAtBounds = false;

	/** Drop the parts of a line outside the Bounding Shape itself, not only outside its bounds; lines end within one
	 *  cell of the shape. On partitions, turn Cut at Bounds on with it, or their seams can show gaps. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Settings|Filtering", meta = (PCG_Overridable))
	bool bClipToBoundingShape = false;

	/** What the lines come out as. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Settings|Output", meta = (PCG_Overridable))
	EPCGExIsolineOutputMode OutputMode = EPCGExIsolineOutputMode::Paths;

	/** Extents of the points to create (half their size). */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Settings|Output", meta = (PCG_Overridable))
	FVector PointExtents = FVector(50.0);

	/** How the points are rotated. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Settings|Output", meta = (PCG_Overridable))
	EPCGExIsolineOrientation Orientation = EPCGExIsolineOrientation::AlongLine;

	/** Copy the surface's attributes onto the points and snap them onto the surface. Costs a projection per point. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Settings|Output", meta = (PCG_Overridable))
	bool bOutputSurfaceAttributes = false;

	/** Toggles Level. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Settings|Output", meta = (PCG_NotOverridable, InlineEditConditionToggle))
	bool bWriteLevel = true;

	/** When enabled, writes the value a line follows: a @Data attribute and a tag in Paths, a point attribute in Merged. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Settings|Output", meta = (PCG_Overridable, DisplayName = "Level", EditCondition = "bWriteLevel"))
	FName LevelAttributeName = FName("Level");

	/** Toggles Level Index. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Settings|Output", meta = (PCG_NotOverridable, InlineEditConditionToggle))
	bool bWriteLevelIndex = false;

	/** When enabled, writes the index of a line's level among the levels, lowest first, the same way as Level. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Settings|Output", meta = (PCG_Overridable, DisplayName = "Level Index", EditCondition = "bWriteLevelIndex"))
	FName LevelIndexAttributeName = FName("LevelIndex");

	/** Toggles Line Index. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Settings|Output", meta = (PCG_NotOverridable, InlineEditConditionToggle))
	bool bWriteLineIndex = false;

	/** When enabled, writes the index of a line on its surface, the same way as Level. Tells lines apart in Merged. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Settings|Output", meta = (PCG_Overridable, DisplayName = "Line Index", EditCondition = "bWriteLineIndex"))
	FName LineIndexAttributeName = FName("LineIndex");

	/** Marks the lines of major levels, written the same way as Level. In Paths, only major lines get the tag. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Settings|Output", meta = (PCG_Overridable, DisplayName = "Major", EditCondition = "bUseMajorLevels", EditConditionHides))
	FName MajorAttributeName = FName("Major");

	/** Toggles Enclosure. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Settings|Output", meta = (PCG_NotOverridable, InlineEditConditionToggle))
	bool bWriteEnclosure = false;

	/** When enabled, writes 1 for a loop around higher values, -1 around lower ones and 0 for an open line, the same
	 *  way as Level. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Settings|Output", meta = (PCG_Overridable, DisplayName = "Enclosure", EditCondition = "bWriteEnclosure"))
	FName EnclosureAttributeName = FName("Enclosure");

	/** Toggles Steepness. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Settings|Output", meta = (PCG_NotOverridable, InlineEditConditionToggle))
	bool bWriteSteepness = false;

	/** When enabled, writes how fast the value changes at each point: the slope in degrees for Elevation, else the
	 *  change per meter. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Settings|Output", meta = (PCG_Overridable, DisplayName = "Steepness", EditCondition = "bWriteSteepness"))
	FName SteepnessAttributeName = FName("Steepness");

	/** Toggles Uphill. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Settings|Output", meta = (PCG_NotOverridable, InlineEditConditionToggle))
	bool bWriteUphill = false;

	/** When enabled, writes the horizontal direction in which the value rises fastest at each point. Zero where it
	 *  is flat. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Settings|Output", meta = (PCG_Overridable, DisplayName = "Uphill", EditCondition = "bWriteUphill"))
	FName UphillAttributeName = FName("Uphill");

	/** Toggles Normal. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Settings|Output", meta = (PCG_NotOverridable, InlineEditConditionToggle))
	bool bWriteNormal = false;

	/** When enabled, writes the surface's normal at each point. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Settings|Output", meta = (PCG_Overridable, DisplayName = "Normal", EditCondition = "bWriteNormal"))
	FName NormalAttributeName = FName("Normal");
};

/** Isolines of a scalar read off a surface: the per-surface job that samples the lattice, contours it and writes the lines. */
namespace PCGExIsolines
{
	/** Everything a surface job reads: the details, and what is resolved from them once per execution. */
	struct PCGEXELEMENTSSAMPLING_API FConfig : FPCGExIsolineDetails
	{
		/** Attribute source only: one channel, no factor. */
		PCGExDensitySampling::FDensityModel Model;

		/** Range and List only, resolved once. The auto modes resolve theirs per surface. */
		FLevelSet Levels;

		FName OutputPin = NAME_None;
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
		int32 GetHalo() const { return Config->NeedsSurfaceFrame() ? 1 : 0; }

		/** Grid-space position of world lattice node (InI, InJ). */
		FVector2D GetNodePosition(const int32 InI, const int32 InJ) const { return GetVertexGridPosition(FVector2D(InI, InJ)); }

		/** Whether this job contours world lattice cell (InI, InJ). */
		bool TakesCell(int32 InI, int32 InJ) const;

		bool BuildLattice(FPCGExContext* InContext, FSurfaceLattice& OutLattice);
		bool Sample(FPCGExContext* InContext, FSurfaceLattice& InOutLattice);
		const FLevelSet* ResolveLevels(FPCGExContext* InContext, const FSurfaceLattice& InLattice, FLevelSet& OutAutoLevels) const;

		/** Grid-space position of a contour vertex. */
		FVector2D GetVertexGridPosition(const FVector2D& InVertex) const { return Frame.Origin + Frame.AxisU * (Frame.Step.X * InVertex.X) + Frame.AxisV * (Frame.Step.Y * InVertex.Y); }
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
