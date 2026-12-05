// Copyright 2026 Timothé Lapetite and contributors
// Released under the MIT license https://opensource.org/license/MIT/

#pragma once

#include "CoreMinimal.h"
#include "Details/PCGExInputShorthandsDetails.h"
#include "Selectors/PCGExSelectorFactoryProvider.h"
#include "Selectors/PCGExSelectorRangeTypes.h"

#include "PCGExSelectorRangeBased.generated.h"

/** What to do when a point's value falls inside multiple entries' ranges. */
UENUM()
enum class EPCGExRangeOverlapMode : uint8
{
	WeightedRandom = 0 UMETA(DisplayName = "Weighted Random", ToolTip="Pick weighted-random by Entry.Weight among all entries whose range contains the value."),
	FirstMatch     = 1 UMETA(DisplayName = "First Match", ToolTip="Pick the first entry (in category order) whose range contains the value. Weight is ignored."),
	NarrowestWins  = 2 UMETA(DisplayName = "Narrowest Wins", ToolTip="Pick the entry with the smallest (Max - Min) among matches. Weight breaks ties on equal widths."),
};

/**
 * One range axis: per-point value driver + per-entry range property source(s) + boundary mode.
 *
 * Designed to be used both standalone (single-axis Range-Based selection) and inside a
 * TArray for multi-axis (N-D AND-policy) selection. Each axis is independent -- its own
 * value source, its own property sources, its own boundary mode.
 */
USTRUCT(BlueprintType)
struct PCGEXCOLLECTIONS_API FPCGExSelectorRangeAxis
{
	GENERATED_BODY()

	/** Per-point value matched against each entry's authored range on this axis. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta=(PCG_Overridable, ShowOnlyInnerProperties))
	FPCGExInputShorthandSelectorDouble ValueSource = FPCGExInputShorthandSelectorDouble(FName("$Density"), 1.0, true);

	/** How per-entry Min/Max are sourced from CollectionProperties. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta=(PCG_Overridable))
	EPCGExRangeSourceMode SourceMode = EPCGExRangeSourceMode::TwoNumerics;

	/** Name of the numeric property that defines each entry's Min. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta=(PCG_Overridable, EditCondition="SourceMode == EPCGExRangeSourceMode::TwoNumerics", EditConditionHides))
	FName MinPropertyName = NAME_None;

	/** Name of the numeric property that defines each entry's Max. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta=(PCG_Overridable, EditCondition="SourceMode == EPCGExRangeSourceMode::TwoNumerics", EditConditionHides))
	FName MaxPropertyName = NAME_None;

	/** Name of the Vector2D/Vector property whose X=Min, Y=Max. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta=(PCG_Overridable, EditCondition="SourceMode == EPCGExRangeSourceMode::Vector2", EditConditionHides))
	FName RangePropertyName = NAME_None;

	/** Inclusivity at range boundaries. Per-axis -- each axis can independently include/exclude its endpoints. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta=(PCG_Overridable))
	EPCGExRangeBoundaryMode BoundaryMode = EPCGExRangeBoundaryMode::OpenOpen;
};

/**
 * Selector-specific configuration for Range-Based selection. Shared verbatim between the
 * palette node settings (EditAnywhere, drives the UI) and the FactoryData (UPROPERTY for
 * serialization). Eliminates the field-by-field copy in CreateFactory.
 *
 * One or more axes form an AND-gated multidimensional range test: a candidate entry passes
 * only when the per-axis point value falls inside that entry's authored range on every axis.
 * With Axes.Num() == 1 this reduces to the classic single-axis range selector.
 */
USTRUCT(BlueprintType)
struct PCGEXCOLLECTIONS_API FPCGExSelectorRangeBasedConfig
{
	GENERATED_BODY()

	FPCGExSelectorRangeBasedConfig()
		: Axes({FPCGExSelectorRangeAxis()})
	{
	}

	/** One or more axes. With multiple axes, an entry must contain the point value on every axis (AND policy). */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta=(PCG_Overridable, TitleProperty="{MinPropertyName}"))
	TArray<FPCGExSelectorRangeAxis> Axes;

	/** What to do when the point value falls in multiple entries' ranges. For multi-axis, NarrowestWins scores by hypervolume (product of per-axis widths). */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta=(PCG_Overridable))
	EPCGExRangeOverlapMode OverlapMode = EPCGExRangeOverlapMode::WeightedRandom;
};

/**
 * Factory data for Range-Based selection. Per-entry ranges are sourced from
 * CollectionProperties (either two numeric properties for Min/Max, or a single
 * Vector2D property where X=Min, Y=Max). Per-point scalar value drives the pick.
 *
 * Runs as a Selector : Rule-Based selection: one Range rule per axis, the overlap mode as the pick.
 */
UCLASS(BlueprintType, ClassGroup = (Procedural), Category="PCGEx|Data")
class PCGEXCOLLECTIONS_API UPCGExSelectorRangeBasedFactoryData : public UPCGExSelectorFactoryData
{
	GENERATED_BODY()

public:
	UPROPERTY()
	FPCGExSelectorRangeBasedConfig Config;

	virtual TSharedPtr<FPCGExEntryPickerOperation> CreateEntryOperation(FPCGExContext* InContext) const override;
	virtual TSharedPtr<PCGExCollections::FSelectorSharedData> BuildSharedData(
		const UPCGExAssetCollection* Collection,
		const PCGExAssetCollection::FCategory* Target) const override;
};

/**
 * Palette node: "Selector : Range-Based". Hidden from the palette: Selector : Rule-Based covers it (Range rules).
 */
UCLASS(Hidden, BlueprintType, ClassGroup = (Procedural), Category="PCGEx|Collections|Distribution", meta=(PCGExNodeLibraryDoc="staging/selectors/selector-range-based"))
class PCGEXCOLLECTIONS_API UPCGExSelectorRangeBasedFactoryProviderSettings : public UPCGExSelectorFactoryProviderSettings
{
	GENERATED_BODY()

public:
	//~Begin UPCGSettings
#if WITH_EDITOR
	PCGEX_NODE_INFOS_CUSTOM_SUBTITLE(
		SelectorRangeBased, "Selector : Range-Based",
		"Pick entries whose authored range contains a per-point value. Supports two source modes and three overlap policies.",
		FName(GetDisplayName()))
#endif
	//~End UPCGSettings

	/** Selector-specific configuration. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta=(PCG_Overridable, ShowOnlyInnerProperties))
	FPCGExSelectorRangeBasedConfig Config;

	/** Shared distribution configuration (seed, entry distribution, categories). */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta=(PCG_Overridable, ShowOnlyInnerProperties))
	FPCGExSelectorFactoryBaseConfig BaseConfig;

	virtual UPCGExFactoryData* CreateFactory(FPCGExContext* InContext, UPCGExFactoryData* InFactory) const override;

#if WITH_EDITOR
	virtual FString GetDisplayName() const override;
#endif
};
