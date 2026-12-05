// Copyright 2026 Timothé Lapetite and contributors
// Released under the MIT license https://opensource.org/license/MIT/

#pragma once

#include "CoreMinimal.h"
#include "Selectors/PCGExSelectorFactoryProvider.h"

#include "PCGExSelectorClosestMatch.generated.h"

#pragma region Axis + Config

/**
 * One axis: pairs a collection-side property name with a point-side attribute name.
 * The property's declared EPCGMetadataType determines the resolution type on both sides
 * (point attribute is broadcast to that type via FFacade::GetBroadcaster<T>).
 *
 * Weight scales the axis contribution to the total per-entry distance. bNormalize remaps
 * each side to [0, 1] independently using its own observed range -- see the field comment.
 */
USTRUCT(BlueprintType)
struct PCGEXCOLLECTIONS_API FPCGExSelectorClosestMatchAxis
{
	GENERATED_BODY()

	/** Collection property to read on the entry side. Drives the comparison type. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta=(PCG_Overridable))
	FName PropertyName = NAME_None;

	/** Point attribute to read on the query side. Broadcast to the property type. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta=(PCG_Overridable))
	FName AttributeName = NAME_None;

	/** Multiplier applied to this axis's per-entry distance before summing into the total. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta=(PCG_Overridable, ClampMin=0, UIMin=0))
	double Weight = 1.0;

	/**
	 * When true, each side is remapped to [0, 1] using its own observed range before distance
	 * is computed. Point side scans the broadcaster's min/max once at init; entry side uses the
	 * captured per-category min/max. Components with degenerate range contribute zero.
	 *
	 * Only effective for normalizable types (float/double/FVector/FRotator). Integer / bool /
	 * categorical / quaternion axes silently use raw distance regardless of this flag.
	 */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta=(PCG_Overridable))
	bool bNormalize = false;
};

USTRUCT(BlueprintType)
struct PCGEXCOLLECTIONS_API FPCGExSelectorClosestMatchConfig
{
	GENERATED_BODY()

	FPCGExSelectorClosestMatchConfig()
		: Axes({FPCGExSelectorClosestMatchAxis()})
	{
	}

	/** One or more axes summed (with weights) into the per-entry distance score. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta=(PCG_Overridable, TitleProperty="{PropertyName}"))
	TArray<FPCGExSelectorClosestMatchAxis> Axes;
};

#pragma endregion

#pragma region Factory + provider

/**
 * Factory data for Closest Match selection.
 * Runs as a Selector : Rule-Based selection: one Nearest rule per axis, under the Nearest pick.
 */
UCLASS(BlueprintType, ClassGroup = (Procedural), Category="PCGEx|Data")
class PCGEXCOLLECTIONS_API UPCGExSelectorClosestMatchFactoryData : public UPCGExSelectorFactoryData
{
	GENERATED_BODY()

public:
	UPROPERTY()
	FPCGExSelectorClosestMatchConfig Config;

	virtual TSharedPtr<FPCGExEntryPickerOperation> CreateEntryOperation(FPCGExContext* InContext) const override;
	virtual TSharedPtr<PCGExCollections::FSelectorSharedData> BuildSharedData(
		const UPCGExAssetCollection* Collection,
		const PCGExAssetCollection::FCategory* Target) const override;
};

// Hidden from the palette: Selector : Rule-Based covers it (Nearest rules under the Nearest pick).
UCLASS(Hidden, BlueprintType, ClassGroup = (Procedural), Category="PCGEx|Collections|Distribution", meta=(PCGExNodeLibraryDoc="staging/selectors/selector-closest-match"))
class PCGEXCOLLECTIONS_API UPCGExSelectorClosestMatchFactoryProviderSettings : public UPCGExSelectorFactoryProviderSettings
{
	GENERATED_BODY()

public:
	//~Begin UPCGSettings
#if WITH_EDITOR
	PCGEX_NODE_INFOS_CUSTOM_SUBTITLE(
		SelectorClosestMatch, "Selector : Closest Match",
		"Pick the entry whose weighted multi-axis distance to per-point query values is smallest.",
		FName(GetDisplayName()))
#endif
	//~End UPCGSettings

	/** Selector-specific configuration. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta=(PCG_Overridable, ShowOnlyInnerProperties))
	FPCGExSelectorClosestMatchConfig Config;

	/** Shared distribution configuration (seed, entry distribution, categories). */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta=(PCG_Overridable, ShowOnlyInnerProperties))
	FPCGExSelectorFactoryBaseConfig BaseConfig;

	virtual UPCGExFactoryData* CreateFactory(FPCGExContext* InContext, UPCGExFactoryData* InFactory) const override;

#if WITH_EDITOR
	virtual FString GetDisplayName() const override;
#endif
};

#pragma endregion
