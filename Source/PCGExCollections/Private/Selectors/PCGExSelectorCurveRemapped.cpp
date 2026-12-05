// Copyright 2026 Timothé Lapetite and contributors
// Released under the MIT license https://opensource.org/license/MIT/

#include "Selectors/PCGExSelectorCurveRemapped.h"

#include "Containers/PCGExManagedObjects.h"
#include "Core/PCGExContext.h"
#include "Selectors/PCGExSelectorRuleBased.h"

namespace PCGExSelectorCurveRemapped
{
	/** The same selection as Rule-Based rules: one Curve rule, drawn by the entry weight or uniformly. */
	FPCGExSelectorRuleBasedConfig ToRuleConfig(const FPCGExSelectorCurveRemappedConfig& Config)
	{
		FPCGExSelectorRuleBasedConfig RuleConfig;
		RuleConfig.Pick = EPCGExSelectorRulePick::Random;
		RuleConfig.WeightSource = Config.bMultiplyByEntryWeight ? EPCGExSelectorRuleWeightSource::EntryWeight : EPCGExSelectorRuleWeightSource::Uniform;
		RuleConfig.CurveLookup = Config.CurveLookup;

		RuleConfig.Rules.Reset(1);
		FPCGExSelectorRule& Rule = RuleConfig.Rules.AddDefaulted_GetRef();
		Rule.Type = EPCGExSelectorRuleType::Curve;
		Rule.PropertyName = Config.CurvePropertyName;
		Rule.Value = Config.TimeSource;

		return RuleConfig;
	}
}

#pragma region UPCGExSelectorCurveRemappedFactoryData

TSharedPtr<FPCGExEntryPickerOperation> UPCGExSelectorCurveRemappedFactoryData::CreateEntryOperation(FPCGExContext* InContext) const
{
	const TSharedPtr<FPCGExEntryRuleBasedPickerOpBase> NewOp = PCGExSelectorRuleBased::CreateOperation(PCGExSelectorCurveRemapped::ToRuleConfig(Config), InContext);
	if (NewOp.IsValid())
	{
		NewOp->LogLabel = TEXT("Selector : Curve-Remapped Weight");
		NewOp->SharedDataMissingText = FTEXT("Selector : Curve-Remapped Weight -- no entry resolved the configured Float Curve property. Check the property name and that entries (or the collection) author a curve.");
	}
	return NewOp;
}

TSharedPtr<PCGExCollections::FSelectorSharedData> UPCGExSelectorCurveRemappedFactoryData::BuildSharedData(
	const UPCGExAssetCollection* Collection,
	const PCGExAssetCollection::FCategory* Target) const
{
	return PCGExSelectorRuleBased::BuildSharedData(PCGExSelectorCurveRemapped::ToRuleConfig(Config), Collection, Target);
}

#pragma endregion

#pragma region UPCGExSelectorCurveRemappedFactoryProviderSettings

UPCGExFactoryData* UPCGExSelectorCurveRemappedFactoryProviderSettings::CreateFactory(FPCGExContext* InContext, UPCGExFactoryData* InFactory) const
{
	UPCGExSelectorCurveRemappedFactoryData* NewFactory = InContext->ManagedObjects->New<UPCGExSelectorCurveRemappedFactoryData>();
	NewFactory->BaseConfig = BaseConfig;
	NewFactory->Config = Config;
	return Super::CreateFactory(InContext, NewFactory);
}

#if WITH_EDITOR
FString UPCGExSelectorCurveRemappedFactoryProviderSettings::GetDisplayName() const
{
	return Config.CurvePropertyName.IsNone()
		       ? TEXT("Select : Curve-Remapped")
		       : TEXT("Select : Curve ") + Config.CurvePropertyName.ToString();
}
#endif

#pragma endregion
