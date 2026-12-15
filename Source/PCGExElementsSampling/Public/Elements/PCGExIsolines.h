// Copyright 2026 Timothé Lapetite and contributors
// Released under the MIT license https://opensource.org/license/MIT/

#pragma once

#include "CoreMinimal.h"
#include "PCGExCoreSettingsCache.h"
#include "Core/PCGExContext.h"
#include "Core/PCGExElement.h"
#include "Core/PCGExIsolineSampling.h"
#include "Core/PCGExSettings.h"
#include "Metadata/PCGAttributePropertySelector.h"

#include "PCGExIsolines.generated.h"

namespace PCGExIsolines
{
	inline const FName SurfaceLabel = TEXT("Surface");
	inline const FName BoundingShapeLabel = TEXT("Bounding Shape");
}

/**
 * Draws the lines along which a value read off a surface is constant: its elevation, or any attribute such as a
 * landscape layer. All levels are found in one pass over a sampled lattice; lines never wrap missing samples.
 */
UCLASS(MinimalAPI, BlueprintType, ClassGroup = (Procedural), Category="PCGEx|Sampling", meta=(PCGExNodeLibraryDoc="sampling/isolines"))
class UPCGExIsolinesSettings : public UPCGExSettings
{
	GENERATED_BODY()

public:
	//~Begin UPCGSettings
#if WITH_EDITOR
	PCGEX_NODE_INFOS(Isolines, "Isolines", "Draws the lines of constant elevation, or of any constant attribute, over surfaces such as a landscape.");

	virtual FLinearColor GetNodeTitleColor() const override
	{
		return PCGEX_NODE_COLOR_NAME(Sampling);
	}

	virtual EPCGSettingsType GetType() const override
	{
		return EPCGSettingsType::Sampler;
	}
#endif

	virtual bool IsPinUsedByNodeExecution(const UPCGPin* InPin) const override;

protected:
	virtual TArray<FPCGPinProperties> InputPinProperties() const override;
	virtual TArray<FPCGPinProperties> OutputPinProperties() const override;
	virtual FPCGElementPtr CreateElement() const override;
	//~End UPCGSettings

public:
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

	/** Contour the whole surface, ignoring the Bounding Shape and the component bounds. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta = (PCG_Overridable))
	bool bUnbounded = false;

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
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Settings|Levels", meta = (DisplayName = " └─ Levels", EditCondition = "LevelMode == EPCGExIsolineLevelMode::List", EditConditionHides))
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

struct FPCGExIsolinesContext final : FPCGExContext
{
	friend class FPCGExIsolinesElement;

	TSharedPtr<PCGExIsolines::FConfig> Config;
	TArray<TSharedPtr<PCGExIsolines::FSurfaceJob>> Jobs;
};

class FPCGExIsolinesElement final : public IPCGExElement
{
public:
	/** Depends on the component bounds when it falls back to them. */
	virtual void GetDependenciesCrc(const FPCGGetDependenciesCrcParams& InParams, FPCGCrc& OutCrc) const override;

	/** Reads external data (landscapes): a full CRC lets unchanged results stop change propagation. */
	virtual bool ShouldComputeFullOutputDataCrc(FPCGContext* Context) const override
	{
		return true;
	}

protected:
	PCGEX_ELEMENT_CREATE_CONTEXT(Isolines)

	/** Waits on the surfaces' spatial-query preparation through DynamicDependencies, which must be set synchronously. */
	virtual bool SupportsDetachedExecute() const override
	{
		return false;
	}

	virtual bool Boot(FPCGExContext* InContext) const override;
	virtual bool AdvanceWork(FPCGExContext* InContext, const UPCGExSettings* InSettings) const override;
};
