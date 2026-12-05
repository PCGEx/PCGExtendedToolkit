// Copyright 2026 Timothé Lapetite and contributors
// Released under the MIT license https://opensource.org/license/MIT/

#include "Selectors/PCGExSelectorRangeBased.h"

#include "Containers/PCGExManagedObjects.h"
#include "Core/PCGExContext.h"
#include "Selectors/PCGExSelectorRuleBased.h"

namespace PCGExSelectorRangeBased
{
	/** The same selection as Rule-Based rules: one Range rule per axis, the overlap mode as the pick. False on an overlap mode this build doesn't know. */
	bool ToRuleConfig(const FPCGExSelectorRangeBasedConfig& Config, FPCGExSelectorRuleBasedConfig& OutConfig)
	{
		switch (Config.OverlapMode)
		{
		case EPCGExRangeOverlapMode::WeightedRandom:
			OutConfig.Pick = EPCGExSelectorRulePick::Random;
			break;
		case EPCGExRangeOverlapMode::FirstMatch:
			OutConfig.Pick = EPCGExSelectorRulePick::First;
			break;
		case EPCGExRangeOverlapMode::NarrowestWins:
			OutConfig.Pick = EPCGExSelectorRulePick::Narrowest;
			break;
		default:
			return false;
		}

		OutConfig.Rules.Reset(Config.Axes.Num());
		for (const FPCGExSelectorRangeAxis& Axis : Config.Axes)
		{
			FPCGExSelectorRule& Rule = OutConfig.Rules.AddDefaulted_GetRef();
			Rule.Type = EPCGExSelectorRuleType::Range;
			Rule.RangeSource = Axis.SourceMode;
			// A rule has one name for both sources: the start of an XX range, or the whole XY range.
			Rule.PropertyName = Axis.SourceMode == EPCGExRangeSourceMode::Vector2 ? Axis.RangePropertyName : Axis.MinPropertyName;
			Rule.MaxPropertyName = Axis.MaxPropertyName;
			Rule.Boundary = Axis.BoundaryMode;
			Rule.Value = Axis.ValueSource;
		}

		return true;
	}
}

#pragma region UPCGExSelectorRangeBasedFactoryData

TSharedPtr<FPCGExEntryPickerOperation> UPCGExSelectorRangeBasedFactoryData::CreateEntryOperation(FPCGExContext* InContext) const
{
	FPCGExSelectorRuleBasedConfig RuleConfig;
	if (!PCGExSelectorRangeBased::ToRuleConfig(Config, RuleConfig))
	{
		if (InContext)
		{
			PCGE_LOG_C(Error, GraphAndLog, InContext, FTEXT("Selector : Range-Based -- unknown Overlap Mode value."));
		}
		return nullptr;
	}

	const TSharedPtr<FPCGExEntryRuleBasedPickerOpBase> NewOp = PCGExSelectorRuleBased::CreateOperation(RuleConfig, InContext);
	if (NewOp.IsValid())
	{
		NewOp->LogLabel = TEXT("Selector : Range-Based");
		NewOp->SharedDataMissingText = FTEXT("Selector : Range-Based -- no entries resolved every configured axis. Check property names and types in the collection.");
	}
	return NewOp;
}

TSharedPtr<PCGExCollections::FSelectorSharedData> UPCGExSelectorRangeBasedFactoryData::BuildSharedData(
	const UPCGExAssetCollection* Collection,
	const PCGExAssetCollection::FCategory* Target) const
{
	// No axis resolves nothing here, where a Rule-Based selection without a rule picks among every entry.
	FPCGExSelectorRuleBasedConfig RuleConfig;
	if (Config.Axes.IsEmpty() || !PCGExSelectorRangeBased::ToRuleConfig(Config, RuleConfig))
	{
		return nullptr;
	}

	return PCGExSelectorRuleBased::BuildSharedData(RuleConfig, Collection, Target);
}

#pragma endregion

#pragma region UPCGExSelectorRangeBasedFactoryProviderSettings

UPCGExFactoryData* UPCGExSelectorRangeBasedFactoryProviderSettings::CreateFactory(FPCGExContext* InContext, UPCGExFactoryData* InFactory) const
{
	UPCGExSelectorRangeBasedFactoryData* NewFactory = InContext->ManagedObjects->New<UPCGExSelectorRangeBasedFactoryData>();
	NewFactory->BaseConfig = BaseConfig;
	NewFactory->Config = Config;
	return Super::CreateFactory(InContext, NewFactory);
}

#if WITH_EDITOR
FString UPCGExSelectorRangeBasedFactoryProviderSettings::GetDisplayName() const
{
	switch (Config.OverlapMode)
	{
	default:
	case EPCGExRangeOverlapMode::WeightedRandom:
		return TEXT("Select : Range Weighted");
	case EPCGExRangeOverlapMode::FirstMatch:
		return TEXT("Select : Range First");
	case EPCGExRangeOverlapMode::NarrowestWins:
		return TEXT("Select : Range Narrowest");
	}
}
#endif

#pragma endregion
