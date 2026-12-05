// Copyright 2026 Timothé Lapetite and contributors
// Released under the MIT license https://opensource.org/license/MIT/

#include "Elements/PCGExMutateExecutingComponent.h"

#include "PCGComponent.h"
#include "PCGModule.h"
#include "PCGPin.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"

#include "PCGExCoreSettingsCache.h"
#include "Data/PCGExDataValue.h"
#include "Helpers/PCGExArrayHelpers.h"
#include "Helpers/PCGExTrackingNotifyHelpers.h"
#include "Types/PCGExTypeOpsString.h"

#define LOCTEXT_NAMESPACE "PCGExMutateExecutingComponent"
#define PCGEX_NAMESPACE MutateExecutingComponent

#if WITH_EDITOR
namespace PCGExMutateExecutingComponent
{
	bool ResolveTrigger(const EPCGExComponentGenerationTrigger InTrigger, EPCGComponentGenerationTrigger& OutTrigger)
	{
		switch (InTrigger)
		{
		case EPCGExComponentGenerationTrigger::GenerateOnLoad:
			OutTrigger = EPCGComponentGenerationTrigger::GenerateOnLoad;
			return true;
		case EPCGExComponentGenerationTrigger::GenerateOnDemand:
			OutTrigger = EPCGComponentGenerationTrigger::GenerateOnDemand;
			return true;
		default:
			ensureMsgf(false, TEXT("Unresolvable EPCGExComponentGenerationTrigger (%d)"), static_cast<int32>(InTrigger));
			return false;
		}
	}

	// None unless InTag reads "Key:Value".
	FName GetValueTagKey(const FName InTag)
	{
		FString Key;
		return PCGExData::TryGetValueFromTag(InTag.ToString(), Key).IsValid() ? PCGExTypeOps::MakeNameChecked(Key) : FName();
	}

	struct FTagEntry
	{
		FName Tag = NAME_None;
		// None for a plain tag.
		FName Key = NAME_None;
	};

	TArray<FTagEntry> ParseTags(const FString& InCommaSeparatedTags)
	{
		TArray<FTagEntry> Entries;
		for (const FString& Tag : PCGExArrayHelpers::GetStringArrayFromCommaSeparatedList(InCommaSeparatedTags))
		{
			const FName Name = PCGExTypeOps::MakeNameChecked(Tag);
			if (Name.IsNone() || Entries.ContainsByPredicate([Name](const FTagEntry& Entry) { return Entry.Tag == Name; })) { continue; }
			Entries.Add(FTagEntry{Name, GetValueTagKey(Name)});
		}
		return Entries;
	}

	// False when InOutTags already holds the result. InHost is the object InOutTags belongs to.
	// Edited in place, not round-tripped through PCGExData::FTags: that reorders untouched tags (raw first, then valued).
	bool ApplyTags(UObject* InHost, TArray<FName>& InOutTags, const FString& InAdd, const FString& InRemove, const bool bRemoveValueTagsByKey)
	{
		const TArray<FTagEntry> Add = ParseTags(InAdd);
		const TArray<FTagEntry> Remove = ParseTags(InRemove);
		if (Add.IsEmpty() && Remove.IsEmpty()) { return false; }

		TArray<FName> Tags = InOutTags;

		Tags.RemoveAll([&](const FName Tag)
		{
			if (Add.ContainsByPredicate([Tag](const FTagEntry& Entry) { return Entry.Tag == Tag; })) { return false; }

			const FName Key = bRemoveValueTagsByKey ? GetValueTagKey(Tag) : FName();
			return Remove.ContainsByPredicate([Tag, Key](const FTagEntry& Entry)
			{
				// A plain entry is also the key of the value tags it removes; a "Key:Value" entry only matches itself.
				return Entry.Tag == Tag || (!Key.IsNone() && Entry.Key.IsNone() && Entry.Tag == Key);
			});
		});

		for (const FTagEntry& Entry : Add)
		{
			if (Entry.Key.IsNone())
			{
				Tags.AddUnique(Entry.Tag);
				continue;
			}

			// One value per key: the entry takes the slot of the first tag sharing its key, the others go.
			int32 Slot = INDEX_NONE;
			for (int32 i = 0; i < Tags.Num(); i++)
			{
				if (GetValueTagKey(Tags[i]) != Entry.Key) { continue; }

				if (Slot == INDEX_NONE)
				{
					Slot = i;
					Tags[i] = Entry.Tag;
				}
				else
				{
					Tags.RemoveAt(i--);
				}
			}

			if (Slot == INDEX_NONE) { Tags.Add(Entry.Tag); }
		}

		if (Tags == InOutTags) { return false; }

		// Before the write: FPCGActorTracker::OnObjectModified snapshots the actor's tags, which is how a removed tag is seen.
		InHost->Modify();
		InOutTags = MoveTemp(Tags);
		return true;
	}

	void Apply(FPCGExContext* InContext, const UPCGExMutateExecutingComponentSettings* InSettings)
	{
		// Null when the execution source isn't a UPCGComponent. Local components copy these from their original.
		UPCGComponent* Executing = InContext->GetMutableComponent();
		UPCGComponent* Component = Executing ? Executing->GetOriginalComponent() : nullptr;
		AActor* Owner = Component ? Component->GetOwner() : nullptr;
		if (!Owner) { return; }

		// This edits the setup saved with the level: a game world's copy (PIE included) is left alone.
		const UWorld* World = Owner->GetWorld();
		if (!World || World->IsGameWorld()) { return; }

		if (InSettings->bSetGenerationTrigger)
		{
			// Leaving GenerateAtRuntime needs a cleanup and an editing mode change (UPCGComponent::PostEditChangeProperty).
			if (Component->IsManagedByRuntimeGenSystem())
			{
				PCGE_LOG_C(Verbose, LogOnly, InContext, LOCTEXT("RuntimeManaged", "The component generates at runtime; its generation trigger was left untouched."));
			}
			else if (EPCGComponentGenerationTrigger Trigger = Component->GenerationTrigger; !ResolveTrigger(InSettings->GenerationTrigger, Trigger))
			{
				PCGE_LOG_C(Error, GraphAndLog, InContext, LOCTEXT("InvalidTrigger", "Unresolvable generation trigger; the component was left untouched."));
			}
			else if (Component->GenerationTrigger != Trigger)
			{
				Component->Modify();
				Component->GenerationTrigger = Trigger;
			}
		}

		if (InSettings->bSetGenerateOnDrop && Component->bGenerateOnDropWhenTriggerOnDemand != InSettings->bGenerateOnDropWhenOnDemand)
		{
			Component->Modify();
			Component->bGenerateOnDropWhenTriggerOnDemand = InSettings->bGenerateOnDropWhenOnDemand;
		}

		if (InSettings->bSetEditorOnly)
		{
			// Not among what SetPropertiesFromOriginal copies: a local component carries its own flag, written as it executes.
			for (UPCGComponent* Target : {Component, Executing})
			{
				if (static_cast<bool>(Target->bIsEditorOnly) == InSettings->bEditorOnly) { continue; }
				Target->Modify();
				Target->bIsEditorOnly = InSettings->bEditorOnly;
			}
		}

		// Both tracking flags are read on the original only: FPCGTrackingManager registers no local component.
		if (InSettings->bSetOnlyTrackItself && Component->bOnlyTrackItself != InSettings->bOnlyTrackItself)
		{
			Component->Modify();
			Component->bOnlyTrackItself = InSettings->bOnlyTrackItself;
		}

		if (InSettings->bSetIgnoreLandscapeTracking && Component->bIgnoreLandscapeTracking != InSettings->bIgnoreLandscapeTracking)
		{
			Component->Modify();
			Component->bIgnoreLandscapeTracking = InSettings->bIgnoreLandscapeTracking;
		}

		const bool bByKey = InSettings->bRemoveValueTagsByKey;
		const bool bComponentTagsChanged = ApplyTags(Component, Component->ComponentTags, InSettings->AddComponentTags, InSettings->RemoveComponentTags, bByKey);
		const bool bOwnerTagsChanged = ApplyTags(Owner, Owner->Tags, InSettings->AddOwnerTags, InSettings->RemoveOwnerTags, bByKey);

		if (InSettings->bNotifyTagChanges && (bComponentTagsChanged || bOwnerTagsChanged))
		{
			// A change that names a PCG component is not "owner changed" for the actor's other PCG components
			// (FPCGComponentChangeHandler::HandleChange), so component tags alone do not regenerate them.
			UObject* Changed = bOwnerTagsChanged ? static_cast<UObject*>(Owner) : static_cast<UObject*>(Component);
			PCGExPCGInterop::NotifyTrackedActorChanged(Changed, Executing);
		}
	}
}
#endif

#pragma region UPCGExMutateExecutingComponentSettings

UPCGExMutateExecutingComponentSettings::UPCGExMutateExecutingComponentSettings()
{
	bExecutionDependencyRequired = !bAlwaysExecute;
}

void UPCGExMutateExecutingComponentSettings::PostLoad()
{
	Super::PostLoad();

	// The engine flag is the one the pin reads.
	bAlwaysExecute = !bExecutionDependencyRequired;
}

#if WITH_EDITOR
// With PostLoad, the only place the pair is kept opposite: bAlwaysExecute is not BlueprintReadWrite for that reason.
void UPCGExMutateExecutingComponentSettings::PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent)
{
	const FName MemberName = PropertyChangedEvent.GetMemberPropertyName();
	if (MemberName == GET_MEMBER_NAME_CHECKED(UPCGExMutateExecutingComponentSettings, bAlwaysExecute))
	{
		bExecutionDependencyRequired = !bAlwaysExecute;
	}
	else if (MemberName == GET_MEMBER_NAME_CHECKED(UPCGSettings, bExecutionDependencyRequired))
	{
		bAlwaysExecute = !bExecutionDependencyRequired;
	}

	Super::PostEditChangeProperty(PropertyChangedEvent);
}

FLinearColor UPCGExMutateExecutingComponentSettings::GetNodeTitleColor() const
{
	return PCGEX_NODE_COLOR_OPTIN_NAME(Action);
}

EPCGChangeType UPCGExMutateExecutingComponentSettings::GetChangeTypeForProperty(FPropertyChangedEvent& PropertyChangedEvent) const
{
	EPCGChangeType ChangeType = Super::GetChangeTypeForProperty(PropertyChangedEvent);

	if (PropertyChangedEvent.GetMemberPropertyName() == GET_MEMBER_NAME_CHECKED(UPCGExMutateExecutingComponentSettings, bAlwaysExecute))
	{
		ChangeType |= EPCGChangeType::Structural;
	}

	return ChangeType;
}
#endif

TArray<FPCGPinProperties> UPCGExMutateExecutingComponentSettings::InputPinProperties() const
{
	return {};
}

TArray<FPCGPinProperties> UPCGExMutateExecutingComponentSettings::OutputPinProperties() const
{
	TArray<FPCGPinProperties> PinProperties;
	PCGEX_PIN_DEPENDENCY(PCGPinConstants::DefaultOutputLabel)
	return PinProperties;
}

PCGEX_INITIALIZE_ELEMENT(MutateExecutingComponent)

#pragma endregion

#pragma region FPCGExMutateExecutingComponentElement

bool FPCGExMutateExecutingComponentElement::AdvanceWork(FPCGExContext* InContext, const UPCGExSettings* InSettings) const
{
	PCGEX_CONTEXT(MutateExecutingComponent)
	PCGEX_EXECUTION_CHECK

#if WITH_EDITOR
	check(IsInGameThread());
	PCGExMutateExecutingComponent::Apply(Context, static_cast<const UPCGExMutateExecutingComponentSettings*>(InSettings));
#endif

	Context->Done();
	return Context->TryComplete();
}

#pragma endregion

#undef LOCTEXT_NAMESPACE
#undef PCGEX_NAMESPACE
