// Copyright 2026 Timothé Lapetite and contributors
// Released under the MIT license https://opensource.org/license/MIT/

#include "Components/PCGExDataCacheComponent.h"

#include "PCGComponent.h"
#include "Data/PCGBasePointData.h"
#include "Data/PCGSpatialData.h"
#include "Grid/PCGPartitionActor.h"
#include "Metadata/PCGMetadata.h"

#include "CoreGlobals.h" // GAllowActorScriptExecutionInEditor
#include "Algo/Compare.h"
#include "Components/SceneComponent.h"
#include "GameFramework/Actor.h"
#include "Misc/ScopeRWLock.h"
#include "Templates/UnrealTemplate.h" // TGuardValue
#include "UObject/Package.h"

#include "PCGExLog.h"
#include "PCGExSubSystem.h"
#include "PCGExVersion.h"
#include "Helpers/PCGExDataCacheHelpers.h"
#include "Helpers/PCGExPartitionActorHelpers.h"

#if WITH_EDITOR
#include "PCGWorldActor.h"
#include "Helpers/PCGExObjectNotifyHelpers.h"
#endif

#pragma region FPCGExDataCacheChange

FPCGExDataCacheChange::FPCGExDataCacheChange(const FName InCacheID, UObject* InWriter, const EPCGExDataCacheChangeType InChangeType, const bool bInPreviewOnly)
	: CacheID(InCacheID)
	  , Writer(Cast<UPCGComponent>(InWriter))
	  , ChangeType(InChangeType)
	  , bPreviewOnly(bInPreviewOnly)
{
}

#pragma endregion

namespace PCGExDataCacheComponent
{
	// Caller holds the write lock. Moves the entry out of InMap; false when absent.
	bool Take(TMap<FName, FPCGExDataCacheEntry>& InMap, const FName InId, TArray<FPCGExDataCacheEntry>& OutTaken)
	{
		FPCGExDataCacheEntry Entry;
		if (!InMap.RemoveAndCopyValue(InId, Entry)) { return false; }
		OutTaken.Add(MoveTemp(Entry));
		return true;
	}

	// Caller holds the write lock. Moves every entry out of InMap.
	void TakeAll(TMap<FName, FPCGExDataCacheEntry>& InMap, TArray<FPCGExDataCacheEntry>& OutTaken)
	{
		OutTaken.Reserve(OutTaken.Num() + InMap.Num());
		for (TPair<FName, FPCGExDataCacheEntry>& Pair : InMap) { OutTaken.Add(MoveTemp(Pair.Value)); }
		InMap.Reset();
	}

	// Caller holds the write lock. Hides a persisted ID from preview reads without touching persisted data.
	void Tombstone(TMap<FName, FPCGExDataCacheEntry>& InPreviewMap, const FName InId, TArray<FPCGExDataCacheEntry>& OutTaken)
	{
		Take(InPreviewMap, InId, OutTaken);
		InPreviewMap.Add(InId).bTombstone = true;
	}
}

#pragma region UPCGExDataCacheComponent

UPCGExDataCacheComponent::UPCGExDataCacheComponent()
{
	PrimaryComponentTick.bCanEverTick = false;
}

UPCGExDataCacheComponent* UPCGExDataCacheComponent::Find(const AActor* InActor)
{
	if (!IsValid(InActor)) { return nullptr; }
	if (UPCGExDataCacheComponent* Component = InActor->FindComponentByClass<UPCGExDataCacheComponent>()) { return Component; }

	// Level copy-paste can leave an instance component in InstanceComponents without registering it.
	for (UActorComponent* InstanceComponent : InActor->GetInstanceComponents())
	{
		if (UPCGExDataCacheComponent* Component = Cast<UPCGExDataCacheComponent>(InstanceComponent)) { return Component; }
	}

	return nullptr;
}

UPCGExDataCacheComponent* UPCGExDataCacheComponent::FindCurrent(const AActor* InActor)
{
	check(IsInGameThread());

	UPCGExDataCacheComponent* Component = Find(InActor);
	if (Component) { Component->PurgeIfRecycled(); }
	return Component;
}

UPCGExDataCacheComponent* UPCGExDataCacheComponent::FindOrCreate(AActor* InActor, const bool bTransient)
{
	check(IsInGameThread());

	if (!IsValid(InActor)) { return nullptr; }

	if (UPCGExDataCacheComponent* Existing = FindCurrent(InActor))
	{
		// Born transient, promoted by the first persistent write. Never demoted.
		if (!bTransient && Existing->HasAnyFlags(RF_Transient))
		{
			Existing->ClearFlags(RF_Transient);
			Existing->SetFlags(RF_Transactional);
			Existing->MarkPackageDirty();
		}
		return Existing;
	}

	// Instance components survive construction-script reruns and are not touched by PCG cleanup; same path as
	// the engine's Add Component node, except RF_Transient follows the host rather than the writer.
	UPCGExDataCacheComponent* Component = NewObject<UPCGExDataCacheComponent>(InActor, NAME_None, bTransient ? RF_Transient : RF_Transactional);
	Component->RegisterComponent();
	InActor->AddInstanceComponent(Component);
	return Component;
}

bool UPCGExDataCacheComponent::IsTransientHost(const AActor* InActor)
{
	// Pooled runtime generation partition actors are spawned RF_Transient; preview-spawned actors also live in an
	// RF_Transient preview package, and lose both when their component leaves preview.
	return !InActor || InActor->HasAnyFlags(RF_Transient) || InActor->GetPackage()->HasAnyFlags(RF_Transient);
}

bool UPCGExDataCacheComponent::Read(const FName InId, TArray<FPCGTaggedData>& OutData) const
{
	UE::TReadScopeLock ScopedReadLock(Lock);

	const FPCGExDataCacheEntry* Entry = PreviewEntries.Find(InId);
	if (Entry && Entry->bTombstone) { return false; }
	if (!Entry) { Entry = Entries.Find(InId); }
	if (!Entry) { return false; }

	OutData = Entry->Data.TaggedData;
	return true;
}

void UPCGExDataCacheComponent::ReadAll(TArray<TPair<FName, TArray<FPCGTaggedData>>>& OutEntries) const
{
	UE::TReadScopeLock ScopedReadLock(Lock);

	OutEntries.Reserve(OutEntries.Num() + Entries.Num() + PreviewEntries.Num());
	for (const TPair<FName, FPCGExDataCacheEntry>& Pair : PreviewEntries)
	{
		if (!Pair.Value.bTombstone) { OutEntries.Emplace(Pair.Key, Pair.Value.Data.TaggedData); }
	}
	for (const TPair<FName, FPCGExDataCacheEntry>& Pair : Entries)
	{
		if (!PreviewEntries.Contains(Pair.Key)) { OutEntries.Emplace(Pair.Key, Pair.Value.Data.TaggedData); }
	}
}

bool UPCGExDataCacheComponent::GetCachedData(const FName CacheID, FPCGDataCollection& OutData) const
{
	OutData.Reset();
	return Read(CacheID, OutData.TaggedData);
}

bool UPCGExDataCacheComponent::GetChangedData(const FPCGExDataCacheChange& Change, FPCGDataCollection& OutData) const
{
	// Deliberately not gated on ChangeType: this reports what is readable now, so a Cleared event yields nothing
	// and a Cleared All (CacheID None) yields nothing, without the caller needing a second rule.
	return GetCachedData(Change.CacheID, OutData);
}

void UPCGExDataCacheComponent::GetAllCachedData(TMap<FName, FPCGDataCollection>& OutEntries) const
{
	OutEntries.Reset();

	TArray<TPair<FName, TArray<FPCGTaggedData>>> ReadEntries;
	ReadAll(ReadEntries);

	OutEntries.Reserve(ReadEntries.Num());
	for (TPair<FName, TArray<FPCGTaggedData>>& Pair : ReadEntries) { OutEntries.Add(Pair.Key).TaggedData = MoveTemp(Pair.Value); }
}

bool UPCGExDataCacheComponent::HasCachedData(const FName CacheID) const
{
	UE::TReadScopeLock ScopedReadLock(Lock);

	if (const FPCGExDataCacheEntry* Preview = PreviewEntries.Find(CacheID)) { return !Preview->bTombstone; }
	return Entries.Contains(CacheID);
}

TArray<FName> UPCGExDataCacheComponent::GetCachedIDs() const
{
	UE::TReadScopeLock ScopedReadLock(Lock);

	// Same shadowing rule as ReadAll: a preview entry wins, a tombstone hides.
	TArray<FName> Ids;
	Ids.Reserve(Entries.Num() + PreviewEntries.Num());
	for (const TPair<FName, FPCGExDataCacheEntry>& Pair : PreviewEntries)
	{
		if (!Pair.Value.bTombstone) { Ids.Add(Pair.Key); }
	}
	for (const TPair<FName, FPCGExDataCacheEntry>& Pair : Entries)
	{
		if (!PreviewEntries.Contains(Pair.Key)) { Ids.Add(Pair.Key); }
	}
	return Ids;
}

bool UPCGExDataCacheComponent::GetCachedDataFromActor(const AActor* Actor, const FName CacheID, FPCGDataCollection& OutData)
{
	OutData.Reset();
	const UPCGExDataCacheComponent* Cache = Find(Actor);
	return Cache && Cache->Read(CacheID, OutData.TaggedData);
}

bool UPCGExDataCacheComponent::IsCurrent(const FName InId, const bool bPreview, const TConstArrayView<FPCGCrc> InSourceCrcs, const UObject* InWriter) const
{
	if (InSourceCrcs.IsEmpty()) { return false; }

	const FSoftObjectPath WriterPath(InWriter);
	UE::TReadScopeLock ScopedReadLock(Lock);

	// A persistent write evicts the preview shadow of the same ID, which is a change.
	if (!bPreview && PreviewEntries.Contains(InId)) { return false; }

	const FPCGExDataCacheEntry* Entry = (bPreview ? PreviewEntries : Entries).Find(InId);
	if (!Entry || Entry->bTombstone || Entry->Writer != WriterPath) { return false; }

	// Not FPCGCrc::operator==: on 5.7 it ensures on an invalid operand in the editor.
	return Algo::Compare(Entry->SourceCrcs, InSourceCrcs, [](const FPCGCrc& A, const FPCGCrc& B) { return A.IsValid() && B.IsValid() && A.GetValue() == B.GetValue(); });
}

void UPCGExDataCacheComponent::Write(const FName InId, const bool bAppend, TArray<FPCGTaggedData>&& InData, UObject* InWriter, const bool bPreview, const bool bNotify, const TConstArrayView<FPCGCrc> InSourceCrcs)
{
	check(IsInGameThread());

	PurgeIfRecycled();

	// IsCurrent only matches a complete Replace: an append, or a refused entry, leaves what the entry holds unknown.
	const int32 NumIn = InData.Num();
	const bool bSourceKnown = !bAppend && InSourceCrcs.Num() == NumIn;

	// Rename/Flatten happen outside the lock; the lock only brackets the map swap.
	TArray<FPCGTaggedData> Adopted = AdoptData(MoveTemp(InData), bPreview);
	if (Adopted.IsEmpty())
	{
		UE_LOG(LogPCGEx, Verbose, TEXT("[Data Cache] Nothing cacheable for '%s'; entry left untouched."), *InId.ToString());
		return;
	}

	TArray<FPCGExDataCacheEntry> Released;
	{
		UE::TWriteScopeLock ScopedWriteLock(Lock);

		FPCGExDataCacheEntry& Entry = (bPreview ? PreviewEntries : Entries).FindOrAdd(InId);
		if (!bAppend || Entry.bTombstone) { Released.Add(MoveTemp(Entry)); Entry = FPCGExDataCacheEntry(); }

		Entry.SourceCrcs.Reset();
		if (bSourceKnown && Adopted.Num() == NumIn) { Entry.SourceCrcs.Append(InSourceCrcs.GetData(), InSourceCrcs.Num()); }

		Entry.Data.TaggedData.Append(MoveTemp(Adopted));
		Entry.Writer = FSoftObjectPath(InWriter);

		// A persistent write supersedes the preview shadow (or tombstone) of the same ID.
		if (!bPreview) { PCGExDataCacheComponent::Take(PreviewEntries, InId, Released); }
	}

	ReleaseData(Released);
	TrackPooledOwner();

	if (!bPreview) { MarkPackageDirty(); }
	if (bNotify) { NotifyChanged(InWriter); }
	BroadcastChanged(FPCGExDataCacheChange(InId, InWriter, EPCGExDataCacheChangeType::Written, bPreview));
}

void UPCGExDataCacheComponent::Clear(const FName InId, UObject* InWriter, const bool bPreview, const bool bNotify)
{
	check(IsInGameThread());

	PurgeIfRecycled();

	TArray<FPCGExDataCacheEntry> Released;
	bool bChanged = false;
	bool bDirty = false;
	{
		UE::TWriteScopeLock ScopedWriteLock(Lock);
		if (bPreview)
		{
			// A preview generation never touches persisted data: it hides the ID instead.
			const FPCGExDataCacheEntry* Preview = PreviewEntries.Find(InId);
			const bool bVisible = Preview ? !Preview->bTombstone : Entries.Contains(InId);
			if (bVisible)
			{
				bChanged = true;
				if (Entries.Contains(InId)) { PCGExDataCacheComponent::Tombstone(PreviewEntries, InId, Released); }
				else { PCGExDataCacheComponent::Take(PreviewEntries, InId, Released); }
			}
		}
		else
		{
			bDirty = PCGExDataCacheComponent::Take(Entries, InId, Released);
			bChanged = PCGExDataCacheComponent::Take(PreviewEntries, InId, Released) || bDirty;
		}
	}

	ReleaseData(Released);

	if (bDirty) { MarkPackageDirty(); }
	if (bNotify && bChanged) { NotifyChanged(InWriter); }
	if (bChanged) { BroadcastChanged(FPCGExDataCacheChange(InId, InWriter, EPCGExDataCacheChangeType::Cleared, !bDirty)); }
}

void UPCGExDataCacheComponent::ClearAll(UObject* InWriter, const bool bPreview, const bool bNotify)
{
	check(IsInGameThread());

	PurgeIfRecycled();

	TArray<FPCGExDataCacheEntry> Released;
	bool bChanged = false;
	bool bDirty = false;
	{
		UE::TWriteScopeLock ScopedWriteLock(Lock);
		if (bPreview)
		{
			// Hide every persisted ID and drop the preview shadows. Re-hiding an already hidden ID is not a change.
			TSet<FName> AlreadyHidden;
			for (const TPair<FName, FPCGExDataCacheEntry>& Pair : PreviewEntries)
			{
				if (Pair.Value.bTombstone) { AlreadyHidden.Add(Pair.Key); }
				else { bChanged = true; }
			}

			PCGExDataCacheComponent::TakeAll(PreviewEntries, Released);

			for (const TPair<FName, FPCGExDataCacheEntry>& Pair : Entries)
			{
				PreviewEntries.Add(Pair.Key).bTombstone = true;
				bChanged |= !AlreadyHidden.Contains(Pair.Key);
			}
		}
		else
		{
			bDirty = !Entries.IsEmpty();
			bChanged = bDirty || !PreviewEntries.IsEmpty();
			PCGExDataCacheComponent::TakeAll(Entries, Released);
			PCGExDataCacheComponent::TakeAll(PreviewEntries, Released);
		}
	}

	ReleaseData(Released);

	if (bDirty) { MarkPackageDirty(); }
	if (bNotify && bChanged) { NotifyChanged(InWriter); }
	if (bChanged) { BroadcastChanged(FPCGExDataCacheChange(NAME_None, InWriter, EPCGExDataCacheChangeType::ClearedAll, !bDirty)); }
}

void UPCGExDataCacheComponent::BroadcastChanged(const FPCGExDataCacheChange& InChange)
{
	check(IsInGameThread());

	UPCGExSubSystem* Subsystem = UPCGExSubSystem::GetInstance(GetWorld());
	if (!Subsystem)
	{
		UE_LOG(LogPCGEx, Verbose, TEXT("[Data Cache] No subsystem for '%s'; change event dropped."), *GetName());
		return;
	}

	// Writer is re-resolved at fire time: a lambda capture is not GC-visible, so a copy could not keep it alive.
	Subsystem->RegisterBeginTickAction(
		[WeakThis = TWeakObjectPtr<UPCGExDataCacheComponent>(this), WeakWriter = TWeakObjectPtr<UPCGComponent>(InChange.Writer.Get()),
			CacheID = InChange.CacheID, ChangeType = InChange.ChangeType, bPreviewOnly = InChange.bPreviewOnly]()
		{
			UPCGExDataCacheComponent* Cache = WeakThis.Get();
			if (!Cache) { return; }

			const FPCGExDataCacheChange Change(CacheID, WeakWriter.Get(), ChangeType, bPreviewOnly);
			Cache->OnDataCacheChangedDelegate.Broadcast(Cache, Change);

			// A C++ handler may have destroyed the component.
			if (!WeakThis.IsValid()) { return; }

#if WITH_EDITOR
			// Engine parity (PCGComponent::BroadcastDynamicDelegate): without this, Blueprint handlers bound on
			// editor-world actors never run.
			const TGuardValue ScriptExecutionGuard(GAllowActorScriptExecutionInEditor, true);
#endif
			Cache->OnDataCacheChangedExternal.Broadcast(Cache, Change);
		});

	// Coarse world-wide ping for listeners that never resolved the host actor. Dedup is per writer, so one
	// generation pings once however many caches and IDs it touched, and every null-writer change shares one event.
	Subsystem->PollEvent(InChange.Writer.Get(), EPCGExSubsystemEventType::DataCacheChange, 0);
}

void UPCGExDataCacheComponent::NotifyChanged(UObject* InWriter) const
{
#if WITH_EDITOR
	check(IsInGameThread());

	AActor* Owner = GetOwner();
	if (!Owner) { return; }

	// PCGActorTracker::ShouldIgnoreActor (FPCGActorTracker::OnObjectPropertyChanged) drops the PCG World Actor.
	if (Owner->IsA<APCGWorldActor>())
	{
		UE_LOG(LogPCGEx, Verbose, TEXT("[Data Cache] Change notifications on the PCG World Actor are ignored by PCG tracking."));
		return;
	}

	// FPCGActorTracker::ShouldDelayActor defers actors still registering components to its Tick; that dispatch would
	// land after the scope below closed and re-trigger the writer. Skip rather than loop. (An unloaded level-instance
	// hierarchy defers the same way and is not detected here.)
	if (!Owner->HasActorRegisteredAllComponents())
	{
		UE_LOG(LogPCGEx, Verbose, TEXT("[Data Cache] '%s' is still registering components; change notification skipped."), *Owner->GetName());
		return;
	}

	UPCGExDataCacheComponent* MutableThis = const_cast<UPCGExDataCacheComponent*>(this);
	auto Broadcast = [MutableThis]() { PCGExEditor::NotifyObjectChanged(MutableThis); };

	// The actor tracker maps this component to its owner, then FPCGComponentChangeHandler::ShouldDiscardComponent
	// consults the tracked component's ORIGINAL component ignore list against {owner actor, this}. Dispatch is
	// synchronous from here, so the engine's scope (Start / ON_SCOPE_EXIT Stop on the original) is enough.
	if (UPCGComponent* WriterComponent = Cast<UPCGComponent>(InWriter))
	{
		WriterComponent->IgnoreChangeOriginDuringGenerationWithScope(Owner, Broadcast);
	}
	else
	{
		Broadcast();
	}
#else
	(void)InWriter;
#endif
}

void UPCGExDataCacheComponent::PurgeIfRecycled()
{
	check(IsInGameThread());

	if (bTracksOwnerCell && !(GetOwnerCell() == OwnerCell)) { DropAllEntries(); }
}

const APCGPartitionActor* UPCGExDataCacheComponent::GetPooledOwner() const
{
	const APCGPartitionActor* PartitionActor = Cast<APCGPartitionActor>(GetOwner());
	return (PartitionActor && PartitionActor->IsRuntimeGenerated()) ? PartitionActor : nullptr;
}

TOptional<PCGExPartitionGrid::FCell> UPCGExDataCacheComponent::GetOwnerCell() const
{
	TOptional<PCGExPartitionGrid::FCell> Result;

	PCGExPartitionGrid::FCell Cell;
	if (PCGExPartitionActors::TryGetAssignedCell(GetPooledOwner(), Cell)) { Result = Cell; }

	return Result;
}

void UPCGExDataCacheComponent::TrackPooledOwner()
{
	const APCGPartitionActor* PartitionActor = GetPooledOwner();
	if (!PartitionActor) { return; }

	if (!bTracksOwnerCell)
	{
		OwnerCell = GetOwnerCell();
		bTracksOwnerCell = true;
	}

	// Assigned to a cell: FPCGRuntimeGenScheduler::GetPartitionActorFromPool teleports the pooled actor there.
	if (!OwnerMovedHandle.IsValid())
	{
		if (USceneComponent* Root = PartitionActor->GetRootComponent())
		{
			OwnerMovedHandle = Root->TransformUpdated.AddUObject(this, &UPCGExDataCacheComponent::OnPooledOwnerMoved);
		}
	}

	WatchLocalComponents(PartitionActor);
}

void UPCGExDataCacheComponent::WatchLocalComponents(const APCGPartitionActor* InPartitionActor)
{
	// Returned to the pool: APCGPartitionActor::RemoveGraphInstance cleans each local component right after unmapping it.
	for (UPCGComponent* LocalComponent : InPartitionActor->GetAllLocalPCGComponents())
	{
		if (LocalComponent && !LocalComponent->OnPCGGraphCleanedDelegate.IsBoundToObject(this))
		{
			LocalComponent->OnPCGGraphCleanedDelegate.AddUObject(this, &UPCGExDataCacheComponent::OnLocalComponentCleaned);
		}
	}
}

void UPCGExDataCacheComponent::DropAllEntries()
{
	TArray<FPCGExDataCacheEntry> Released;
	bool bChanged = false;
	{
		UE::TWriteScopeLock ScopedWriteLock(Lock);

		bChanged = !Entries.IsEmpty();
		for (const TPair<FName, FPCGExDataCacheEntry>& Pair : PreviewEntries) { bChanged |= !Pair.Value.bTombstone; }

		PCGExDataCacheComponent::TakeAll(Entries, Released);
		PCGExDataCacheComponent::TakeAll(PreviewEntries, Released);
	}

	bTracksOwnerCell = false;
	OwnerCell.Reset();
	ReleaseData(Released);

	// Never dirties: only a transient, pooled owner gets here.
	if (bChanged) { BroadcastChanged(FPCGExDataCacheChange(NAME_None, nullptr, EPCGExDataCacheChangeType::ClearedAll, /*bInPreviewOnly=*/true)); }
}

void UPCGExDataCacheComponent::OnPooledOwnerMoved(USceneComponent* InRoot, EUpdateTransformFlags InFlags, ETeleportType InTeleport)
{
	// APCGPartitionActor::Teleport only moves an actor with no graph instance, on its way to a cell: nothing it holds
	// belongs there. Its grid size is still the previous one at this point, so cells cannot be compared yet.
	const APCGPartitionActor* PartitionActor = GetPooledOwner();
	if (!PartitionActor || !PartitionActor->HasLocalPCGComponents()) { DropAllEntries(); }
	else { PurgeIfRecycled(); }
}

void UPCGExDataCacheComponent::OnLocalComponentCleaned(UPCGComponent* InComponent)
{
	const APCGPartitionActor* PartitionActor = GetPooledOwner();
	if (!PartitionActor) { return; }

	// Also fires on a plain cleanup; only the one that leaves the actor without a graph instance sends it to the pool.
	if (!PartitionActor->HasLocalPCGComponents()) { DropAllEntries(); }
	else { WatchLocalComponents(PartitionActor); }
}

#if WITH_EDITOR
void UPCGExDataCacheComponent::EDITOR_ClearCache()
{
	// Not transacted: the data release renames non-transactionally, so an undo would restore dangling references.
	ClearAll(/*InWriter=*/nullptr, /*bPreview=*/false, /*bNotify=*/true);
}
#endif

void UPCGExDataCacheComponent::ReleaseData(const TArray<FPCGExDataCacheEntry>& InEntries) const
{
	// Mirrors UPCGComponent::ClearGraphGeneratedOutput: only objects we own go back to the transient package. Any
	// context still holding the data keeps it alive; GC reclaims it once the last reference drops.
	for (const FPCGExDataCacheEntry& Entry : InEntries)
	{
		for (const FPCGTaggedData& TaggedData : Entry.Data.TaggedData)
		{
			if (TaggedData.Data && TaggedData.Data->GetOuter() == this)
			{
				const_cast<UPCGData*>(TaggedData.Data.Get())->Rename(nullptr, GetTransientPackage(), REN_DoNotDirty | REN_DontCreateRedirectors | REN_NonTransactional);
			}
		}
	}
}

TArray<FPCGTaggedData> UPCGExDataCacheComponent::AdoptData(TArray<FPCGTaggedData>&& InData, const bool bPreview) const
{
	TArray<FPCGTaggedData> Adopted;
	Adopted.Reserve(InData.Num());

	UPCGExDataCacheComponent* NewOuter = const_cast<UPCGExDataCacheComponent*>(this);

	for (FPCGTaggedData& TaggedData : InData)
	{
		if (!TaggedData.Data) { continue; }
		UPCGData* Data = const_cast<UPCGData*>(TaggedData.Data.Get());

		// Proxies (render targets, ...) hold non-serializable resources; the engine refuses them on component output too.
		if (!Data->CanBeSerialized())
		{
			UE_LOG(LogPCGEx, Warning, TEXT("[Data Cache] '%s' cannot be serialized and was not cached."), *Data->GetName());
			continue;
		}

		// A fresh duplicate may still be a lazy copy of its source; only then is the (per-entry) flatten worth paying.
		const UPCGMetadata* Metadata = Data->ConstMetadata();
#if PCGEX_ENGINE_VERSION >= 508
		const UPCGSpatialData* Parented = Cast<UPCGSpatialData>(Data);
#else
		// 5.7 declares HasSpatialDataParent on point data only.
		const UPCGBasePointData* Parented = Cast<UPCGBasePointData>(Data);
#endif
		if ((Metadata && Metadata->GetParent()) || (Parented && Parented->HasSpatialDataParent())) { Data->Flatten(); }

		if (!PCGExDataCache::IsSelfContained(Data))
		{
			UE_LOG(LogPCGEx, Warning, TEXT("[Data Cache] '%s' references other data (union, intersection, projection...) and was not cached; convert it to points first."), *Data->GetName());
			continue;
		}

		if (bPreview) { Data->SetFlags(RF_Transient); }
		else { Data->ClearFlags(RF_Transient); }
		// Never dirtying here: Write marks the package once. Non-transactional like the release path.
		Data->Rename(nullptr, NewOuter, REN_DoNotDirty | REN_DontCreateRedirectors | REN_NonTransactional);

		Adopted.Add(MoveTemp(TaggedData));
	}

	return Adopted;
}

#pragma endregion
