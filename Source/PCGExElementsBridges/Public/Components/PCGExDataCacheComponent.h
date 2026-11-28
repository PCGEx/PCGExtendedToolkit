// Copyright 2026 Timothé Lapetite and contributors
// Released under the MIT license https://opensource.org/license/MIT/

#pragma once

#include "CoreMinimal.h"
#include "PCGCrc.h"
#include "PCGData.h"
#include "Components/ActorComponent.h"
#include "Engine/EngineTypes.h" // ETeleportType
#include "Misc/Optional.h"
#include "Misc/TransactionallySafeRWLock.h"
#include "UObject/SoftObjectPath.h"

#include "Details/PCGExPartitionDetails.h"

#include "PCGExDataCacheComponent.generated.h"

UENUM()
enum class EPCGExDataCacheWriteMode : uint8
{
	Replace  = 0 UMETA(DisplayName = "Replace", Tooltip = "Replace whatever is stored under the cache ID with the input data. With no cacheable input, or inputs unchanged since the last write, the entry is left untouched."),
	Append   = 1 UMETA(DisplayName = "Append", Tooltip = "Append the input data to whatever is already stored under the cache ID."),
	Clear    = 2 UMETA(DisplayName = "Clear", Tooltip = "Remove the entry stored under the cache ID."),
	ClearAll = 3 UMETA(DisplayName = "Clear All", Tooltip = "Remove every entry on the target cache. Cache ID is ignored."),
};

class APCGPartitionActor;
class UPCGComponent;
class UPCGExDataCacheComponent;
class USceneComponent;

UENUM(BlueprintType)
enum class EPCGExDataCacheChangeType : uint8
{
	Written    = 0 UMETA(DisplayName = "Written", Tooltip = "Data was stored under the cache ID."),
	Cleared    = 1 UMETA(DisplayName = "Cleared", Tooltip = "The entry under the cache ID was dropped, or hidden from a preview generation."),
	ClearedAll = 2 UMETA(DisplayName = "Cleared All", Tooltip = "Every entry was dropped. Cache ID is None."),
};

/** What changed on a cache. Fields are additive, so handlers should read the struct rather than positional values. */
USTRUCT(BlueprintType)
struct PCGEXELEMENTSBRIDGES_API FPCGExDataCacheChange
{
	GENERATED_BODY()

	FPCGExDataCacheChange() = default;

	/** InWriter is any execution source; only a PCG component survives into Writer. */
	FPCGExDataCacheChange(const FName InCacheID, UObject* InWriter, const EPCGExDataCacheChangeType InChangeType, const bool bInPreviewOnly);

	/** Entry that changed. None for Cleared All. */
	UPROPERTY(BlueprintReadOnly, Category = "Data Cache")
	FName CacheID = NAME_None;

	/** Component whose generation made the change. Null for the editor button and for non-component sources. */
	UPROPERTY(BlueprintReadOnly, Category = "Data Cache")
	TObjectPtr<UPCGComponent> Writer = nullptr;

	UPROPERTY(BlueprintReadOnly, Category = "Data Cache")
	EPCGExDataCacheChangeType ChangeType = EPCGExDataCacheChangeType::Written;

	/** Only the transient preview shadow changed; nothing persisted was touched and no package was dirtied. */
	UPROPERTY(BlueprintReadOnly, Category = "Data Cache")
	bool bPreviewOnly = false;
};

DECLARE_MULTICAST_DELEGATE_TwoParams(FPCGExOnDataCacheChanged, UPCGExDataCacheComponent*, const FPCGExDataCacheChange&);
DECLARE_DYNAMIC_MULTICAST_DELEGATE_TwoParams(FPCGExOnDataCacheChangedExternal, UPCGExDataCacheComponent*, Cache, const FPCGExDataCacheChange&, Change);

/** One cached collection. Data objects are outered to the owning cache component so they serialize with the actor. */
USTRUCT()
struct PCGEXELEMENTSBRIDGES_API FPCGExDataCacheEntry
{
	GENERATED_BODY()

	UPROPERTY(VisibleAnywhere, Category = "Data Cache")
	FPCGDataCollection Data;

	/** Diagnostic: execution source (usually a PCG component) that last wrote this entry. */
	UPROPERTY(VisibleAnywhere, Category = "Data Cache")
	FSoftObjectPath Writer;

	/** Preview map only: a preview-mode Clear of a persisted ID hides that ID without touching persisted data. */
	UPROPERTY(Transient, VisibleAnywhere, Category = "Data Cache")
	bool bTombstone = false;

	/** Executor CRCs of the inputs a complete Replace stored, one per data; empty when unknown. Never saved: per-session ids. */
	TArray<FPCGCrc> SourceCrcs;
};

/**
 * Holds PCG data collections under named IDs, persisted with the owning actor the same way a PCG component
 * persists its generated output. One per actor (see Find / FindOrCreate), created only by Set Cached Data.
 * Never a PCG managed resource: cleanup and regeneration leave it alone, so a refresh can read back what a
 * previous pass stored.
 *
 * Only self-contained data is cached (point, spline, volume, attribute sets...). Data referencing other data
 * objects (unions, intersections, projections, collision wrappers) is refused: it would either steal live
 * upstream objects mid-execution or serialize with null operands.
 *
 * Persistence follows the host, never the writer's editing mode: an actor that can be saved keeps every write,
 * preview generations included (a Load as Preview writer is one once reloaded). Only a host that cannot be saved
 * (see IsTransientHost) gets the transient shadow map, which never saves.
 *
 * Reads are safe from any thread. Writes are game-thread only: adopting data re-outers it (Rename) and
 * flattens it (Modify), neither of which is thread-safe.
 *
 * On a runtime generated partition actor the entries belong to the cell they were written in: those actors are
 * pooled and recycled with their components intact, so the cache empties itself when its owner leaves that cell
 * (see PurgeIfRecycled).
 */
UCLASS(ClassGroup = (Procedural), meta = (DisplayName = "PCGEx Data Cache"))
class PCGEXELEMENTSBRIDGES_API UPCGExDataCacheComponent : public UActorComponent
{
	GENERATED_BODY()

public:
	UPCGExDataCacheComponent();

	/**
	 * Fires on the game thread one tick after any change a reader could observe, never for a no-op, and not gated
	 * by the Set node's Notify Change -- binding is the opt-in. Writing to the cache from a handler queues another
	 * event, which then loops tick after tick. The component is created by the first write, so a subscriber that
	 * cannot resolve it yet should listen to UPCGExSubSystem::OnGlobalEvent and re-read from there.
	 */
	FPCGExOnDataCacheChanged OnDataCacheChangedDelegate;

	/** Blueprint twin of OnDataCacheChangedDelegate, same contract. */
	UPROPERTY(BlueprintAssignable, Category = "Data Cache", meta = (DisplayName = "On Data Cache Changed"))
	FPCGExOnDataCacheChangedExternal OnDataCacheChangedExternal;

	/** The actor's cache component, or null. Also finds instance components a level copy-paste left unregistered. */
	static UPCGExDataCacheComponent* Find(const AActor* InActor);

	/** Game thread. Find, after dropping whatever a recycled owner left behind (see PurgeIfRecycled). */
	static UPCGExDataCacheComponent* FindCurrent(const AActor* InActor);

	/**
	 * The actor's cache component, created as an instance component if missing. Game thread only.
	 * bTransient (see IsTransientHost) creates an RF_Transient component; a later persistent write promotes it.
	 */
	static UPCGExDataCacheComponent* FindOrCreate(AActor* InActor, const bool bTransient);

	/** True when InActor can never be saved: pooled runtime generation partition actors, preview-spawned actors, anything
	 *  in a transient package. Writes to it are transient whatever the writer's editing mode. */
	static bool IsTransientHost(const AActor* InActor);

	/** Copies the entry stored under InId (preview entries shadow persisted ones). Any thread. */
	bool Read(const FName InId, TArray<FPCGTaggedData>& OutData) const;

	/** Copies every entry, preview entries shadowing persisted ones with the same ID. Any thread. */
	void ReadAll(TArray<TPair<FName, TArray<FPCGTaggedData>>>& OutEntries) const;

	/**
	 * Copies the entry stored under CacheID. Any thread. The collection's per-data Crcs are left empty: those are
	 * execution-time state, not cached content.
	 */
	UFUNCTION(BlueprintCallable, Category = "Data Cache")
	bool GetCachedData(const FName CacheID, FPCGDataCollection& OutData) const;

	/** Copies the entry a change event refers to, so a handler does not have to unpack the payload. Any thread. */
	UFUNCTION(BlueprintCallable, Category = "Data Cache")
	bool GetChangedData(const FPCGExDataCacheChange& Change, FPCGDataCollection& OutData) const;

	/** Copies every readable entry, keyed by cache ID. Any thread. */
	UFUNCTION(BlueprintCallable, Category = "Data Cache")
	void GetAllCachedData(TMap<FName, FPCGDataCollection>& OutEntries) const;

	/** True when CacheID resolves to an entry a reader can see right now. Any thread. */
	UFUNCTION(BlueprintPure, Category = "Data Cache")
	bool HasCachedData(const FName CacheID) const;

	/** Every readable cache ID, hidden ones excluded. Any thread. */
	UFUNCTION(BlueprintPure, Category = "Data Cache")
	TArray<FName> GetCachedIDs() const;

	/** Reads CacheID off Actor's cache in one call. False when the actor carries no cache at all. Any thread. */
	UFUNCTION(BlueprintCallable, Category = "Data Cache", meta = (DefaultToSelf = "Actor"))
	static bool GetCachedDataFromActor(const AActor* Actor, const FName CacheID, FPCGDataCollection& OutData);

	/**
	 * True when a Replace of InId by InWriter, from inputs with these executor CRCs, would store what the entry already
	 * holds: a complete copy of the same inputs, in the map bPreview targets. Never for empty InSourceCrcs. Any thread.
	 */
	bool IsCurrent(const FName InId, const bool bPreview, const TConstArrayView<FPCGCrc> InSourceCrcs, const UObject* InWriter) const;

	/**
	 * Stores InData under InId (replacing or appending). Game thread only. Every data object must be a private
	 * duplicate outered to the transient package: it is flattened and re-outered to this component (data that is
	 * not self-contained is refused, see class comment). When nothing is adoptable the entry is left untouched.
	 * bPreview confines the write to the shadow map; a persistent write evicts the shadow of the same ID.
	 * InSourceCrcs, one per InData entry, are kept for IsCurrent when a Replace adopts every entry.
	 * bNotify: see NotifyChanged.
	 */
	void Write(const FName InId, const bool bAppend, TArray<FPCGTaggedData>&& InData, UObject* InWriter, const bool bPreview, const bool bNotify, const TConstArrayView<FPCGCrc> InSourceCrcs = {});

	/** Drops the entry under InId; a preview Clear only tombstones it. Game thread only. Notifies only on change. */
	void Clear(const FName InId, UObject* InWriter, const bool bPreview, const bool bNotify);

	/** Drops every entry; a preview Clear All only tombstones them. Game thread only. Notifies only on change. */
	void ClearAll(UObject* InWriter, const bool bPreview, const bool bNotify);

	/**
	 * Editor only, no-op otherwise. Broadcasts the standard object-changed pair so PCG components tracking the
	 * owner actor dirty and refresh. InWriter's original PCG component (if any) is bracketed with the engine's
	 * ignore-change-origin scope for the synchronous dispatch, so a writer never refreshes itself. Two writers
	 * on one actor both notifying will refresh each other on every generation.
	 */
	void NotifyChanged(UObject* InWriter) const;

	/**
	 * Game thread. Drops every entry when the owner is a runtime generated partition actor that no longer stands for
	 * the cell they were written in. Every mutator calls it; a game-thread reader goes through FindCurrent, since the
	 * any-thread getters cannot. Two events keep the cache from holding stale data in between: the owner losing its
	 * last graph instance (returned to the pool), and the owner being moved (assigned to a cell). The component
	 * itself always stays on the actor.
	 */
	void PurgeIfRecycled();

#if WITH_EDITOR
	UFUNCTION(CallInEditor, Category = "Data Cache", meta = (DisplayName = "Clear Cache", ShortToolTip = "Remove every cached entry from this component. Not undoable."))
	void EDITOR_ClearCache();
#endif

protected:
	/** Persisted entries. */
	UPROPERTY(VisibleAnywhere, Category = "Data Cache")
	TMap<FName, FPCGExDataCacheEntry> Entries;

	/** Entries written while the owner could not be saved. Never saved; shadow persisted entries on read. */
	UPROPERTY(Transient, VisibleAnywhere, Category = "Data Cache")
	TMap<FName, FPCGExDataCacheEntry> PreviewEntries;

	/** Guards both maps. Held only around map access, never around Rename/Flatten. */
	mutable FTransactionallySafeRWLock Lock;

	/** Re-outers every data object this component owns in InEntries back to the transient package so GC can reclaim it. */
	void ReleaseData(const TArray<FPCGExDataCacheEntry>& InEntries) const;

	/** Flattens and re-outers each adoptable data object to this component. Returns the data that was adopted. */
	TArray<FPCGTaggedData> AdoptData(TArray<FPCGTaggedData>&& InData, const bool bPreview) const;

private:
	/**
	 * Queues both change delegates plus the subsystem ping onto the next tick. Deferred on purpose: the mutators
	 * run inside a live PCG task, and a handler that cancels or cleans the writing component from there would
	 * spin the executor waiting on the very task it is called from. Call outside the lock. Drops the event when
	 * the world has no subsystem, which is teardown.
	 */
	void BroadcastChanged(const FPCGExDataCacheChange& InChange);

	/** Entries were written on a runtime generated partition actor: OwnerCell is what they belong to. */
	bool bTracksOwnerCell = false;

	/** Cell the owner stood for at the first write; unset when it had none. Not a property: those actors are transient. */
	TOptional<PCGExPartitionGrid::FCell> OwnerCell;

	FDelegateHandle OwnerMovedHandle;

	/** The owner, when it is a runtime generated partition actor. */
	const APCGPartitionActor* GetPooledOwner() const;

	/** The cell such an owner stands for right now; unset while it holds no graph instance, which is what pooled means. */
	TOptional<PCGExPartitionGrid::FCell> GetOwnerCell() const;

	/** After a write: stamps the owner's cell and binds the recycling events. No-op on any other owner. */
	void TrackPooledOwner();

	/** Any local component may be the last to leave the owner, so each one's cleanup is watched. */
	void WatchLocalComponents(const APCGPartitionActor* InPartitionActor);

	/** Releases every entry without dirtying the package, and forgets the stamp. */
	void DropAllEntries();

	void OnPooledOwnerMoved(USceneComponent* InRoot, EUpdateTransformFlags InFlags, ETeleportType InTeleport);
	void OnLocalComponentCleaned(UPCGComponent* InComponent);
};
