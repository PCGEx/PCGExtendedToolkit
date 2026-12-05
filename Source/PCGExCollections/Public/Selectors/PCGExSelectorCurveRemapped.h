// Copyright 2026 Timothé Lapetite and contributors
// Released under the MIT license https://opensource.org/license/MIT/

#pragma once

#include "CoreMinimal.h"
#include "Details/PCGExInputShorthandsDetails.h"
#include "Selectors/PCGExSelectorFactoryProvider.h"
#include "Utils/PCGExCurveLookup.h"

#include "PCGExSelectorCurveRemapped.generated.h"

/**
 * Selector-specific configuration for Curve-Remapped Weight. Shared verbatim between the
 * palette node settings (EditAnywhere, drives the UI) and the FactoryData (UPROPERTY for
 * serialization).
 */
USTRUCT(BlueprintType)
struct PCGEXCOLLECTIONS_API FPCGExSelectorCurveRemappedConfig
{
	GENERATED_BODY()

	/** Name of the collection property (Float Curve type) supplying each entry's response curve. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta=(PCG_Overridable))
	FName CurvePropertyName = NAME_None;

	/** Per-point time value the curves are sampled at. Out-of-range values follow the curve's own extrapolation (clamped for LUT mode). */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta=(PCG_Overridable, ShowOnlyInnerProperties))
	FPCGExInputShorthandSelectorDouble TimeSource = FPCGExInputShorthandSelectorDouble(FName("$Density"), 1.0, true);

	/** If enabled, the curve response is multiplied by the entry's authored Weight; otherwise the curve alone drives probability. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta=(PCG_Overridable))
	bool bMultiplyByEntryWeight = true;

	/** Curve evaluation strategy (direct rich-curve eval vs baked lookup table). */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta=(PCG_NotOverridable, ShowOnlyInnerProperties))
	FPCGExCurveLookupDetails CurveLookup = FPCGExCurveLookupDetails(EPCGExCurveLUTMode::Lookup, 64);
};

/**
 * Factory data for Curve-Remapped Weight selection.
 * Runs as a Selector : Rule-Based selection: one Curve rule under the Random pick.
 */
UCLASS(BlueprintType, ClassGroup = (Procedural), Category="PCGEx|Data")
class PCGEXCOLLECTIONS_API UPCGExSelectorCurveRemappedFactoryData : public UPCGExSelectorFactoryData
{
	GENERATED_BODY()

public:
	UPROPERTY()
	FPCGExSelectorCurveRemappedConfig Config;

	virtual TSharedPtr<FPCGExEntryPickerOperation> CreateEntryOperation(FPCGExContext* InContext) const override;
	virtual TSharedPtr<PCGExCollections::FSelectorSharedData> BuildSharedData(
		const UPCGExAssetCollection* Collection,
		const PCGExAssetCollection::FCategory* Target) const override;
};

/**
 * Palette node: "Selector : Curve-Remapped Weight". Hidden from the palette: Selector : Rule-Based covers it (Curve rules).
 */
UCLASS(Hidden, BlueprintType, ClassGroup = (Procedural), Category="PCGEx|Collections|Distribution", meta=(PCGExNodeLibraryDoc="staging/selectors/selector-curve-remapped-weight"))
class PCGEXCOLLECTIONS_API UPCGExSelectorCurveRemappedFactoryProviderSettings : public UPCGExSelectorFactoryProviderSettings
{
	GENERATED_BODY()

public:
	//~Begin UPCGSettings
#if WITH_EDITOR
	PCGEX_NODE_INFOS_CUSTOM_SUBTITLE(
		SelectorCurveRemapped, "Selector : Curve-Remapped Weight",
		"Per-point t drives each entry's weight through that entry's authored Float Curve property. Curves double as range gates: entries whose curve is <= 0 at t drop out of the pool.",
		FName(GetDisplayName()))
#endif
	//~End UPCGSettings

	/** Selector-specific configuration. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta=(PCG_Overridable, ShowOnlyInnerProperties))
	FPCGExSelectorCurveRemappedConfig Config;

	/** Shared distribution configuration (seed, entry distribution, categories). */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta=(PCG_Overridable, ShowOnlyInnerProperties))
	FPCGExSelectorFactoryBaseConfig BaseConfig;

	virtual UPCGExFactoryData* CreateFactory(FPCGExContext* InContext, UPCGExFactoryData* InFactory) const override;

#if WITH_EDITOR
	virtual FString GetDisplayName() const override;
#endif
};
