// Copyright 2026 Timothé Lapetite and contributors
// Released under the MIT license https://opensource.org/license/MIT/

#include "Helpers/PCGExTrackingNotifyHelpers.h"

#if WITH_EDITOR
#include "PCGComponent.h"
#include "PCGWorldActor.h"

#include "Components/ActorComponent.h"
#include "GameFramework/Actor.h"

#include "PCGExLog.h"
#include "Helpers/PCGExObjectNotifyHelpers.h"
#endif

namespace PCGExPCGInterop
{
	void NotifyTrackedActorChanged(UObject* InChanged, UObject* InWriter)
	{
#if WITH_EDITOR
		check(IsInGameThread());

		AActor* Actor = Cast<AActor>(InChanged);
		if (!Actor)
		{
			if (const UActorComponent* Component = Cast<UActorComponent>(InChanged)) { Actor = Component->GetOwner(); }
		}

		if (!Actor) { return; }

		// PCGActorTracker::ShouldIgnoreActor (FPCGActorTracker::OnObjectPropertyChanged) drops the PCG World Actor.
		if (Actor->IsA<APCGWorldActor>())
		{
			UE_LOG(LogPCGEx, Verbose, TEXT("Change notifications on the PCG World Actor are ignored by PCG tracking."));
			return;
		}

		// FPCGActorTracker::ShouldDelayActor defers actors still registering components to its Tick; that dispatch would
		// land after the scope below closed and re-trigger the writer. Skip rather than loop. (An unloaded level-instance
		// hierarchy defers the same way and is not detected here.)
		if (!Actor->HasActorRegisteredAllComponents())
		{
			UE_LOG(LogPCGEx, Verbose, TEXT("'%s' is still registering components; change notification skipped."), *Actor->GetName());
			return;
		}

		auto Broadcast = [InChanged]() { PCGExEditor::NotifyObjectChanged(InChanged); };

		// The actor tracker maps a component to its owner, then FPCGComponentChangeHandler::ShouldDiscardComponent
		// consults the tracked component's ORIGINAL component ignore list against {owner actor, changed object}. Dispatch
		// is synchronous from here, so the engine's scope (Start / ON_SCOPE_EXIT Stop on the original) is enough.
		if (UPCGComponent* WriterComponent = Cast<UPCGComponent>(InWriter))
		{
			WriterComponent->IgnoreChangeOriginDuringGenerationWithScope(Actor, Broadcast);
		}
		else
		{
			Broadcast();
		}
#else
		(void)InChanged;
		(void)InWriter;
#endif
	}
}
