// Copyright 2026 Timothé Lapetite and contributors
// Released under the MIT license https://opensource.org/license/MIT/

#include "Selectors/PCGExSelectorClosestMatch.h"

#include "Containers/PCGExManagedObjects.h"
#include "Core/PCGExContext.h"
#include "Selectors/PCGExSelectorRuleBased.h"

namespace PCGExSelectorClosestMatch
{
	/** The same selection as Rule-Based rules: one Nearest rule per axis; the nearest entry wins, the first one on a tie. */
	FPCGExSelectorRuleBasedConfig ToRuleConfig(const FPCGExSelectorClosestMatchConfig& Config)
	{
		FPCGExSelectorRuleBasedConfig RuleConfig;
		RuleConfig.Pick = EPCGExSelectorRulePick::Nearest;
		RuleConfig.Pool = EPCGExSelectorRulePool::Best;

		RuleConfig.Rules.Reset(Config.Axes.Num());
		for (const FPCGExSelectorClosestMatchAxis& Axis : Config.Axes)
		{
			FPCGExSelectorRule& Rule = RuleConfig.Rules.AddDefaulted_GetRef();
			Rule.Type = EPCGExSelectorRuleType::Nearest;
			Rule.PropertyName = Axis.PropertyName;
			// The name goes through a selector, as FFacade::GetBroadcaster(FName) does: domain prefixes in it still apply.
			Rule.Attribute.Update(Axis.AttributeName.ToString());
			Rule.Weight = Axis.Weight;
			Rule.bNormalize = Axis.bNormalize;
		}

		return RuleConfig;
	}
}

#pragma region UPCGExSelectorClosestMatchFactoryData

TSharedPtr<FPCGExEntryPickerOperation> UPCGExSelectorClosestMatchFactoryData::CreateEntryOperation(FPCGExContext* InContext) const
{
	const TSharedPtr<FPCGExEntryRuleBasedPickerOpBase> NewOp = PCGExSelectorRuleBased::CreateOperation(PCGExSelectorClosestMatch::ToRuleConfig(Config), InContext);
	if (NewOp.IsValid())
	{
		NewOp->LogLabel = TEXT("Selector : Closest Match");
		NewOp->SharedDataMissingText = FTEXT("Selector : Closest Match -- no entries resolved every configured axis. Check axis property names / types in the collection.");
	}
	return NewOp;
}

TSharedPtr<PCGExCollections::FSelectorSharedData> UPCGExSelectorClosestMatchFactoryData::BuildSharedData(
	const UPCGExAssetCollection* Collection,
	const PCGExAssetCollection::FCategory* Target) const
{
	// No axis resolves nothing here, where a Rule-Based selection without a rule picks among every entry.
	if (Config.Axes.IsEmpty())
	{
		return nullptr;
	}

	return PCGExSelectorRuleBased::BuildSharedData(PCGExSelectorClosestMatch::ToRuleConfig(Config), Collection, Target);
}

#pragma endregion

#pragma region UPCGExSelectorClosestMatchFactoryProviderSettings

UPCGExFactoryData* UPCGExSelectorClosestMatchFactoryProviderSettings::CreateFactory(FPCGExContext* InContext, UPCGExFactoryData* InFactory) const
{
	UPCGExSelectorClosestMatchFactoryData* NewFactory = InContext->ManagedObjects->New<UPCGExSelectorClosestMatchFactoryData>();
	NewFactory->BaseConfig = BaseConfig;
	NewFactory->Config = Config;
	return Super::CreateFactory(InContext, NewFactory);
}

#if WITH_EDITOR
FString UPCGExSelectorClosestMatchFactoryProviderSettings::GetDisplayName() const
{
	return TEXT("Select : Closest Match");
}
#endif

#pragma endregion
