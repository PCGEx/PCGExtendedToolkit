// Copyright 2026 Timothé Lapetite and contributors
// Released under the MIT license https://opensource.org/license/MIT/

#pragma once

#include "CoreMinimal.h"

#include "PCGContext.h"
#include "PCGCrc.h"
#include "PCGExCommon.h"
#include "PCGExMT.h"
#include "Metadata/PCGMetadataCommon.h"
#include "UObject/SoftObjectPtr.h"

#include "Data/PCGExDataCommon.h"

namespace PCGExData
{
	class IBufferProxyPool;
}

class FPCGExUniqueNameGenerator;

namespace PCGExMT
{
	class FAsyncToken;
}

class UPCGExInstancedFactory;
class UPCGExSettings;
class UPCGComponent;
class UPCGData;
class IPCGExElement;
class UPCGManagedComponent;
class UPCGExManagedActors;
class UPCGExManagedComponent;
struct FStreamableHandle;
struct FAttachmentTransformRules;

/** A reusable component's slot: the key it is found under, and the previous generation's resource when it left one there. */
struct FPCGExComponentSlot
{
	FPCGCrc Crc;
	UPCGExManagedComponent* Reclaimed = nullptr;
};

namespace PCGExMT
{
	class FTaskManager;
}

namespace PCGEx
{
	class FManagedObjects;
	class FWorkHandle;

	PCGEXCORE_API bool AnyGenerationInFlight();
}

namespace PCGExHelpers
{
	struct FPCGExSharedAssetHandle;
}

struct PCGEXCORE_API FPCGExContext : FPCGContext
{
	friend class IPCGExElement;

protected:
	mutable FRWLock StagingLock;
	TArray<FPCGTaggedData> StagedData;

	mutable FRWLock AsyncLock;
	mutable FRWLock AssetsLock;

	TSharedPtr<PCGEx::FWorkHandle> WorkHandle;
	const IPCGExElement* ElementHandle = nullptr;

	// This context's own PCG handle, captured once at construction. Read it via GetWeakSelfHandle(),
	// never GetOrCreateHandle(): after Release() nulls the handle, GetOrCreateHandle() would resurrect
	// a second one bound to the released context and trip ~FPCGContext's ensure(!Handle).
	TWeakPtr<FPCGContextHandle> SelfHandle;

	// Counts in-flight async tasks pinning this context. Read only by the cancel-time game-thread
	// finalizer (see CancelExecution) to know when destruction can be deferred onto the game thread.
	TSharedPtr<PCGExMT::FAsyncContextPinTracker> AsyncPinTracker;

	/**
	 * Context-family tags, appended by derived-context constructors down the inheritance chain
	 * (mirrors the ctor chain, so a tag marks "this context IS-A member of that family"). Lets
	 * code handed a plain FPCGExContext* (filters, shared subsystems) check family membership
	 * before a static_cast -- there is no RTTI. Immutable after construction: thread-safe to read.
	 */
	TArray<FName, TInlineAllocator<4>> ContextTags;

	bool bPreparationDispatchedOffThread = false;
	bool bExecutionDispatchedOffThread = false;
	bool bDynamicDependenciesRequested = false;
	bool bWantsResourcesCached = false;

public:
	TWeakPtr<PCGEx::FWorkHandle> GetWorkHandle()
	{
		return WorkHandle;
	}

	// Non-creating handle accessor. Returns an invalid weak ptr once the context is released -- the
	// "context is gone, bail out" signal for the PCGEX_SHARED_CONTEXT* guards. Use for all self-pinning.
	const TWeakPtr<FPCGContextHandle>& GetWeakSelfHandle() const
	{
		return SelfHandle;
	}

	// Shared pin counter; async task bodies bracket their pinned region with an FAsyncContextPinScope
	// built from this.
	const TSharedPtr<PCGExMT::FAsyncContextPinTracker>& GetAsyncPinTracker() const
	{
		return AsyncPinTracker;
	}

	TSharedPtr<PCGEx::FManagedObjects> ManagedObjects;

	bool IsRuntimeGen() const;

	/** Whether this context belongs to the given family. See ContextTags. */
	bool HasContextTag(const FName InTag) const
	{
		return ContextTags.Contains(InTag);
	}

	bool bScopedAttributeGet = false;
	bool bPropagateAbortedExecution = false;

	// True when the most recent LoadAssets() completed synchronously because every dependency was
	// already resident (a warm resource-cache hit) rather than dispatching an async load. Lets
	// PostLoadAssetsDependencies overrides distinguish a warm re-run from a cold load.
	bool bWarmDependencies = false;

	FPCGExContext();

	// Non-copyable / non-movable: SelfHandle and the base Handle both bind to THIS instance (the
	// handle stores `this` and owns the context), so a copy would dangle or double-delete.
	FPCGExContext(const FPCGExContext&) = delete;
	FPCGExContext& operator=(const FPCGExContext&) = delete;
	FPCGExContext(FPCGExContext&&) = delete;
	FPCGExContext& operator=(FPCGExContext&&) = delete;

	virtual ~FPCGExContext() override;

	UPCGExInstancedFactory* RegisterInstancedFactory(UPCGExInstancedFactory* BaseOperation, const FName OverridePinLabel = NAME_None);

#pragma region Output Data

	bool bFlattenOutput = false;

	void IncreaseStagedOutputReserve(const int32 InIncreaseNum);
	void StageOutput(UPCGData* InData, const FName& InPin, const PCGExData::EStaging Staging = PCGExData::EStaging::None, const TSet<FString>& InTags = {});
	void StageOutput(UPCGData* InData, const FName& InPin, const PCGExData::EStaging Staging, TSet<FString>&& InTags);

	/** Whether the graph cache serves this execution. Data CRCs feed nothing else: without it a full one is wasted. Any thread. */
	bool IsGraphCacheEnabled();

#pragma endregion

	UWorld* GetWorld() const;
	const UPCGComponent* GetComponent() const;
	UPCGComponent* GetMutableComponent() const;

#pragma region State

	TSharedPtr<PCGExMT::FTaskManager> GetTaskManager();

	void PauseContext();
	void UnpauseContext();

	void SetState(const PCGExCommon::ContextState StateId);

	virtual bool IsWaitingForTasks();
	void ReadyForExecution();

	bool IsState(const PCGExCommon::ContextState StateId) const
	{
		return CurrentState.load(std::memory_order_acquire) == StateId.GetComparisonIndex().ToUnstableInt();
	}

	bool IsInitialExecution() const
	{
		return IsState(PCGExCommon::States::State_InitialExecution);
	}

	bool IsPreparationCompleted() const
	{
		return bPreparationCompleted.load(std::memory_order_acquire);
	}

	bool IsDone() const
	{
		return IsState(PCGExCommon::States::State_Done);
	}

	bool IsWorkCompleted() const
	{
		return bWorkCompleted.load(std::memory_order_acquire);
	}

	// Executes AdvanceWork with re-entry protection and deferred completion handling
	bool DriveAdvanceWork(const UPCGExSettings* InSettings);

	bool IsWorkCancelled() const
	{
		return bWorkCancelled.load(std::memory_order_acquire) || (TaskManager && TaskManager->IsCancelled()) || !WorkHandle.IsValid();
	}

	// True while DriveAdvanceWork is on the stack. Public API, used outside this repo.
	bool IsAdvanceWorkInProgress() const
	{
		return bAdvanceWorkInProgress.load(std::memory_order_acquire);
	}

	void Done();

	bool TryComplete(const bool bForce = false);

	// For an AdvanceWork that must wait with no async work to resume it: clears the pause so the
	// scheduler re-ticks, and returns false.
	bool DeferToScheduler();

protected:
	//~ Execution Flow Atomics
	//~
	//~ Two paths can drive AdvanceWork:
	//~   1. ExecuteInternal (spin loop when using NoPause policy)
	//~   2. OnAsyncWorkEnd (callback when async tasks complete)
	//~
	//~ Flow: AdvanceWork -> async tasks -> OnAsyncWorkEnd -> AdvanceWork (if not spin-looping)
	//~       When spin-looping, OnAsyncWorkEnd skips AdvanceWork; spin loop picks up state changes.
	//~
	//~ Completion: AdvanceWork -> Done() -> TryComplete() -> OnComplete() -> OutputData populated

	std::atomic<uint32> CurrentState{0};             // State machine position (see PCGExCommon::States)
	std::atomic<bool> bPendingAsyncWorkEnd{false};   // Async completed while DriveAdvanceWork was active
	std::atomic<bool> bWorkCompleted{false};         // Set once in TryComplete; triggers OnComplete
	std::atomic<bool> bWorkCancelled{false};         // Cancellation flag; checked throughout execution
	std::atomic<bool> bAdvanceWorkInProgress{false}; // DriveAdvanceWork is active; prevents concurrent driving
	std::atomic<bool> bPreparationCompleted{false};  // Set once in ReadyForExecution; preparation never re-runs

	TSharedPtr<PCGExMT::FTaskManager> TaskManager;

	void OnAsyncWorkEnd(const bool bWasCancelled);

	virtual void OnComplete();

#pragma endregion

#pragma region Async resource management

public:
	TSet<FSoftObjectPath>& GetRequiredAssets();

	bool HasAssetRequirements() const
	{
		return RequiredAssets && !RequiredAssets->IsEmpty();
	}

	virtual void RegisterAssetDependencies();
	void AddAssetDependency(const FSoftObjectPath& Dependency);
	void AddAssetDependencies(const TSet<FSoftObjectPath>& Dependencies);
	// Returns true when an asset-dependency load was initiated (state advanced to
	// State_LoadingAssetDependencies), false when there was nothing to load. On return, bWarmDependencies
	// reflects whether the load completed synchronously from the resource cache (no async yield needed).
	bool LoadAssets();

	void TrackAssetsHandle(const TSharedPtr<FStreamableHandle>& InHandle);

	// Keep-alive registration for cached resource wrappers (LoadAndCacheBlocking_AnyThread), each held once for
	// the context's lifetime and dropped on destruction; the underlying handle is released only once the last
	// owner (here or the subsystem cache) lets go.
	void TrackCachedAsset(const TSharedPtr<PCGExHelpers::FPCGExSharedAssetHandle>& InHandle);

	FORCEINLINE bool WantsResourcesCached() const
	{
		return bWantsResourcesCached;
	}

	/**
	 * Any thread. The object a tracked wrapper of this context recorded for Path (no engine lookup), else a guarded resolve
	 * (PCGExHelpers::ResolveObject_AnyThread): live-world objects are never loaded, so they always take that path.
	 * Takes AssetsLock and scans the tracked wrappers -- resolve each unique path once, never per point.
	 */
	UObject* ResolveObject_AnyThread(const FSoftObjectPath& Path) const;

	/** Batched ResolveObject_AnyThread. OutObjects is index-aligned with Paths. */
	void ResolveObjects_AnyThread(TConstArrayView<FSoftObjectPath> Paths, TArray<UObject*>& OutObjects) const;

	template <typename T>
	T* ResolveObject_AnyThreadTpl(const TSoftObjectPtr<T>& SoftObjectPtr) const
	{
		return Cast<T>(ResolveObject_AnyThread(SoftObjectPtr.ToSoftObjectPath()));
	}

protected:
	TSharedPtr<TSet<FSoftObjectPath>> RequiredAssets;
	TArray<TSharedPtr<FStreamableHandle>> TrackedAssets;
	TArray<TSharedPtr<PCGExHelpers::FPCGExSharedAssetHandle>> TrackedCachedAssets;

#pragma endregion

#pragma region Managed Resources

public:
	/** The node's settings CRC, overrides applied; valid whatever the settings. */
	FPCGCrc GetInputSettingsCrc() const;

	/** Identity of this node execution (stack, node, and its settings unless left out) that holds across sessions. */
	FPCGCrc GetExecutionCrc(bool bWithSettings = true) const;

	/** Key of what this execution reuses for InIndex (an input, a segment, a call) from one generation to the next. */
	FPCGCrc GetSlotCrc(int32 InIndex, bool bWithSettings = true) const;

	/** Hash of the node's settings and of what its inputs hold: InMainData, and every input off InMainPin. Factories are left out, and so is
	 *  every tag (those carry per-session ids). Holds across sessions, unlike the CRCs the executor hands down. Invalid when no content hash
	 *  can serve (see IsContentHashUsable): the actors then never pass for current. */
	FPCGCrc GetInputContentCrc(FName InMainPin, const UPCGData* InMainData) const;

	/** The actor resource of SlotCrc: the previous generation's, kept from the end-of-run cleanup, or a new one. bOutCurrent says its actors are
	 *  still what ContentCrc spawns (NumActors as in UPCGExManagedActors::IsCurrent); otherwise it comes back open for a respawn. Game thread. */
	UPCGExManagedActors* ReclaimOrAddManagedActors(const FPCGCrc& SlotCrc, const FPCGCrc& ContentCrc, int32 NumActors, bool& bOutCurrent) const;

	/** The component SlotCrc held last generation, reset to how a new one starts out (unregistered, untagged, detached, no material override)
	 *  for a full rebuild; else a new one named after InBaseName. OutSlot goes to AttachManagedComponent. Game thread. */
	UActorComponent* ReclaimOrCreateComponent(AActor* InParent, UClass* InComponentClass, FName InBaseName, const FPCGCrc& SlotCrc, FPCGExComponentSlot& OutSlot) const;

	template <typename T>
	T* ReclaimOrCreateComponent(AActor* InParent, const FName InBaseName, const FPCGCrc& SlotCrc, FPCGExComponentSlot& OutSlot) const
	{
		return CastChecked<T>(ReclaimOrCreateComponent(InParent, T::StaticClass(), InBaseName, SlotCrc, OutSlot), ECastCheckedType::NullAllowed);
	}

	/** With a slot from ReclaimOrCreateComponent the component is kept across regenerations; without one it is recreated every time. */
	UPCGManagedComponent* AttachManagedComponent(AActor* InParent, UActorComponent* InComponent, const FAttachmentTransformRules& AttachmentRules, const FPCGExComponentSlot& InSlot = FPCGExComponentSlot()) const;

protected:
	/** False when the engine's full point CRC is switched off, or on a runtime-generated component */
	bool IsContentHashUsable() const;

	/** Maps what this regeneration soft-released, once. Game thread. */
	void IndexReclaimableResources() const;

	/** Soft-released resources by CRC value, emptied as they are reclaimed. Game thread. */
	mutable TMultiMap<uint32, UPCGExManagedComponent*> ReclaimableComponents;
	mutable TMultiMap<uint32, UPCGExManagedActors*> ReclaimableActors;
	mutable bool bReclaimableResourcesIndexed = false;

	/** Guards the memoized CRCs below, asked for by processors in parallel */
	mutable FCriticalSection ManagedResourcesLock;
	mutable FPCGCrc ExecutionCrcs[2];
	mutable FPCGCrc SideInputsCrc;
	mutable FName SideInputsPin;

#pragma endregion

protected:
	TSet<FName> ConsumableAttributesSet;
	TSet<FName> ProtectedAttributesSet;

	// Domain-precise protection: identifiers registered with a CONCRETE (normalized) domain shield
	// only that domain, unlike ProtectedAttributesSet names which shield the name in every domain.
	TArray<FPCGAttributeIdentifier> ProtectedAttributeIdentifiers;

	mutable FRWLock ConsumableAttributesLock;
	mutable FRWLock ProtectedAttributesLock;

	// Output data this node owns (duplicated, created, or stolen under the StealData contract) and
	// may therefore mutate at flush time (consumable deletion, flattening). Populated by StageOutput
	// for Mutable-staged data; elements that write OutputData.TaggedData directly must either route
	// their outputs through StageOutput or register them via AddMutableOutput themselves.
	TSet<const UPCGData*> MutableOutputs;
	mutable FRWLock MutableOutputsLock;

	// Flush-time pass over MutableOutputs, called once from OnComplete when all consumable/protected
	// registrations are final: deletes consumable attributes FIRST (names may be domain-qualified,
	// "@Data.Foo", resolved per-data), then flattens -- so flatten never materializes attributes that
	// are scheduled for deletion.
	void FinalizeMutableOutputs();

public:
	bool bCleanupConsumableAttributes = false;
	void AddConsumableAttributeName(FName InName);
	void AddProtectedAttributeName(FName InName);
	void AddProtectedAttribute(const FPCGAttributeIdentifier& InIdentifier);
	void AddMutableOutput(const UPCGData* InData);

	TSharedPtr<FPCGExUniqueNameGenerator> UniqueNameGenerator;

	void EDITOR_TrackPath(const FSoftObjectPath& Path, bool bIsCulled = false);
	void EDITOR_TrackClass(const TSubclassOf<UObject>& InSelectionClass, bool bIsCulled = false);
	void EDITOR_TrackPCGComponentData(const UPCGComponent* InComponent, bool bIsCulled = false);

	bool CanExecute() const;
	bool bQuietInvalidInputWarning = false;

	bool bQuietMissingAttributeError = false;
	bool bQuietMissingInputError = false;
	bool bQuietCancellationError = false;
	bool bWantsDataStealing = false;

	TSharedPtr<PCGExData::IBufferProxyPool> BufferProxyPool;

	virtual bool CancelExecution(const FString& InReason = FString());

protected:
	mutable FRWLock NotifyActorsLock;

	// Actors to notify when execution is complete
	TSet<AActor*> NotifyActors;

	void ExecuteOnNotifyActors(const TArray<FName>& FunctionNames);
	virtual void AddExtraStructReferencedObjects(FReferenceCollector& Collector) override;

	TSet<UPCGExInstancedFactory*> InternalOperations;

public:
	void AddNotifyActor(AActor* InActor);
};
