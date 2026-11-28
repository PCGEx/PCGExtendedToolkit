// Copyright 2026 Timothé Lapetite and contributors
// Released under the MIT license https://opensource.org/license/MIT/

#include "Core/PCGExContext.h"

#include <atomic>

#include "PCGComponent.h"
#include "PCGExCoreMacros.h"
#include "PCGExLog.h"
#include "PCGExSubSystem.h"
#include "PCGExVersion.h"
#include "PCGGraphExecutionStateInterface.h"
#include "PCGManagedResource.h"
#include "PCGNode.h"
#include "PCGSettings.h"
#include "Async/Async.h"
#include "Components/MeshComponent.h"
#include "Components/SceneComponent.h"
#include "Containers/PCGExManagedObjects.h"
#include "Containers/PCGExManagedObjectsInterfaces.h"
#include "Core/PCGExElement.h"
#include "Core/PCGExManagedActors.h"
#include "Core/PCGExManagedComponent.h"
#include "Core/PCGExMT.h"
#include "Core/PCGExMTCommon.h"
#include "Core/PCGExSettings.h"
#include "Data/PCGBasePointData.h"
#include "Data/PCGExDataCommon.h"
#include "Data/PCGExProxyData.h"
#include "Engine/AssetManager.h"
#include "Engine/EngineTypes.h"
#include "Engine/World.h"
#include "Factories/PCGExFactoryData.h"
#include "Factories/PCGExInstancedFactory.h"
#include "GameFramework/Actor.h"
#include "HAL/IConsoleManager.h"
#include "Graph/PCGStackContext.h"
#include "Helpers/PCGDynamicTrackingHelpers.h"
#include "Helpers/PCGExFunctionPrototypes.h"
#include "Helpers/PCGExMetaHelpers.h"
#include "Helpers/PCGExStreamingHelpers.h"
#include "Helpers/PCGHelpers.h"
#include "Metadata/PCGMetadata.h"
#include "Misc/Crc.h"
#include "Utils/PCGExUniqueNameGenerator.h"

#define LOCTEXT_NAMESPACE "PCGExContext"

UPCGExInstancedFactory* FPCGExContext::RegisterInstancedFactory(UPCGExInstancedFactory* BaseOperation, const FName OverridePinLabel)
{
	BaseOperation->BindContext(this); // Temp so Copy doesn't crash

	UPCGExInstancedFactory* RetValue = BaseOperation->CreateNewInstance(ManagedObjects.Get());
	if (!RetValue)
	{
		return nullptr;
	}
	InternalOperations.Add(RetValue);
	RetValue->InitializeInContext(this, OverridePinLabel);
	return RetValue;
}

#pragma region Output Data

void FPCGExContext::IncreaseStagedOutputReserve(const int32 InIncreaseNum)
{
	FWriteScopeLock WriteScopeLock(StagingLock);
	StagedData.Reserve(StagedData.Num() + InIncreaseNum);
}

void FPCGExContext::StageOutput(UPCGData* InData, const FName& InPin, const PCGExData::EStaging Staging, const TSet<FString>& InTags)
{
	// Append, not a copy-construct: the staged set is rebuilt compact whatever free slots InTags carries.
	TSet<FString> Tags;
	Tags.Append(InTags);
	StageOutput(InData, InPin, Staging, MoveTemp(Tags));
}

void FPCGExContext::StageOutput(UPCGData* InData, const FName& InPin, const PCGExData::EStaging Staging, TSet<FString>&& InTags)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FPCGExContext::StageOutput);

	// Staging accumulates outputs during async processing. They're moved to
	// OutputData.TaggedData in OnComplete. The lock guards against concurrent
	// staging from parallel tasks and the race with OnComplete flushing.
	{
		FWriteScopeLock WriteScopeLock(StagingLock);

		if (IsWorkCancelled() || IsWorkCompleted())
		{
			return;
		}

		FPCGTaggedData& Output = StagedData.Emplace_GetRef();
		Output.Data = InData;
		Output.Pin = InPin;
		Output.Tags = MoveTemp(InTags);
		Output.bPinlessData = EnumHasAnyFlags(Staging, PCGExData::EStaging::Pinless);
	}

	// Managed: register with ManagedObjects so it survives GC until context teardown.
	if (EnumHasAnyFlags(Staging, PCGExData::EStaging::Managed))
	{
		ManagedObjects->Add(InData);
	}

	// Mutable: this is data we own and can modify. All mutation (consumable deletion, flattening)
	// happens in a single flush-time pass (see FinalizeMutableOutputs); staging only records
	// ownership, so registrations that happen after staging still apply and cancelled executions
	// never mutate forwarded inputs.
	if (EnumHasAnyFlags(Staging, PCGExData::EStaging::Mutable))
	{
		// Stealing keeps this data's identity across in-place mutation, so its cached CRC is stale; clear
		// it so the full-CRC pass in PostExecute recomputes it instead of returning the cached value.
		if (bWantsDataStealing) { InData->Crc = FPCGCrc(); }
		AddMutableOutput(InData);
	}
}

bool FPCGExContext::IsGraphCacheEnabled()
{
#if PCGEX_ENGINE_VERSION >= 508
	return IsCacheEnabled();
#else
	// No exported query before 5.8: mirror FPCGGraphCache::IsEnabled, which picks the CVar by the executor's world type.
	static const IConsoleVariable* CVarEditorCache = IConsoleManager::Get().FindConsoleVariable(TEXT("pcg.Cache.Editor.Enabled"));
	static const IConsoleVariable* CVarRuntimeCache = IConsoleManager::Get().FindConsoleVariable(TEXT("pcg.Cache.Runtime.Enabled"));

	const UWorld* World = GetWorld();
	const IConsoleVariable* CVarCache = (World && World->IsGameWorld()) ? CVarRuntimeCache : CVarEditorCache;
	return !CVarCache || CVarCache->GetBool();
#endif
}

void FPCGExContext::AddMutableOutput(const UPCGData* InData)
{
	// Always recorded: every owned output goes through the unconditional sanitize pass in FinalizeMutableOutputs.
	if (!InData)
	{
		return;
	}

	FWriteScopeLock WriteScopeLock(MutableOutputsLock);
	MutableOutputs.Add(InData);
}

void FPCGExContext::FinalizeMutableOutputs()
{
	// Runs from OnComplete after PCGEX_TERMINATE_ASYNC; locks are taken anyway so a straggling
	// worker mid-registration can never race the pass.
	FReadScopeLock MutableScopeLock(MutableOutputsLock);

	if (MutableOutputs.IsEmpty())
	{
		return;
	}

	const bool bDeleteConsumables = bCleanupConsumableAttributes && !ConsumableAttributesSet.IsEmpty();

	// Consumable names are parsed once here, not per (name x data). A name whose selector carries
	// extra accessors ("Color.R") is skipped entirely: a consumed component never licenses deleting
	// the base attribute.
	struct FConsumableEntry
	{
		FPCGAttributePropertyInputSelector Selector;
	};

	TArray<FConsumableEntry> Consumables;

	if (bDeleteConsumables)
	{
		FReadScopeLock ConsumableScopeLock(ConsumableAttributesLock);
		FReadScopeLock ProtectedScopeLock(ProtectedAttributesLock);

		Consumables.Reserve(ConsumableAttributesSet.Num());
		for (const FName ConsumableName : ConsumableAttributesSet)
		{
			FPCGAttributePropertyInputSelector Selector;
			Selector.Update(ConsumableName.ToString());

			if (Selector.GetSelection() != EPCGAttributePropertySelection::Attribute || !Selector.GetExtraNames().IsEmpty())
			{
				continue;
			}

			// Name-based protection is domain-less (raw attribute names from writers) and shields
			// the name in every domain; identifier-based protection is matched per-data below.
			if (ProtectedAttributesSet.Contains(ConsumableName)
				|| ProtectedAttributesSet.Contains(Selector.GetAttributeName()))
			{
				continue;
			}

			Consumables.Add({MoveTemp(Selector)});
		}
	}

	// Snapshot for indexed parallel access. Each output is a distinct data object, so per-data
	// mutation is embarrassingly parallel.
	TArray<const UPCGData*> Outputs = MutableOutputs.Array();

	if (!Consumables.IsEmpty())
	{
		FReadScopeLock ProtectedScopeLock(ProtectedAttributesLock);

		// Per-data work is a handful of lookups + deletes; only worth dispatching on large output counts.
		PCGExMT::ParallelOrSequential(Outputs.Num(), [&](const int32 Index)
		{
			const UPCGData* Data = Outputs[Index];
			UPCGMetadata* Metadata = const_cast<UPCGData*>(Data)->MutableMetadata();
			if (!Metadata)
			{
				return;
			}

			for (const FConsumableEntry& Entry : Consumables)
			{
				// Normalized so "Foo" and "@Elements.Foo" address the same domain on this data.
				const FPCGMetadataDomainID DomainID = PCGExMetaHelpers::GetNormalizedDomainID(Data, Entry.Selector);
				if (!DomainID.IsValid())
				{
					continue;
				}

				const FPCGAttributeIdentifier Identifier(Entry.Selector.GetAttributeName(), DomainID);
				if (ProtectedAttributeIdentifiers.Contains(Identifier))
				{
					continue;
				}

				if (!PCGExMetaHelpers::HasAttribute(Metadata, Identifier))
				{
					continue;
				}

				Metadata->DeleteAttribute(Identifier);
			}
		}, /*Threshold=*/16, EParallelForFlags::Unbalanced);
	}

	// After deletion (which may be what emptied the Elements domain) and before any flatten, ours or the
	// owning component's on graph output. See PCGExMetaHelpers::SanitizeMetadataEntries.
	PCGExMT::ParallelOrSequential(Outputs.Num(), [&](const int32 Index)
	{
		PCGExMetaHelpers::SanitizeMetadataEntries(Cast<UPCGBasePointData>(const_cast<UPCGData*>(Outputs[Index])));
	}, /*Threshold=*/16, EParallelForFlags::Unbalanced);

	// Deliberately a later pass, after ALL deletion: flatten must never materialize attributes
	// that were scheduled for removal. Flatten compacts full value ranges -- expensive enough to
	// parallelize from two outputs up.
	if (bFlattenOutput)
	{
		PCGExMT::ParallelOrSequential(Outputs.Num(), [&](const int32 Index)
		{
			const_cast<UPCGData*>(Outputs[Index])->Flatten();
		}, /*Threshold=*/2, EParallelForFlags::Unbalanced);
	}
}

#pragma endregion

UWorld* FPCGExContext::GetWorld() const
{
	// Through the execution state, not GetComponent(): the source is not always a component.
	const IPCGGraphExecutionSource* Source = ExecutionSource.Get();
	return Source ? Source->GetExecutionState().GetWorld() : nullptr;
}

const UPCGComponent* FPCGExContext::GetComponent() const
{
	return Cast<UPCGComponent>(ExecutionSource.Get());
}

UPCGComponent* FPCGExContext::GetMutableComponent() const
{
	return Cast<UPCGComponent>(ExecutionSource.Get());
}

TSharedPtr<PCGExMT::FTaskManager> FPCGExContext::GetTaskManager()
{
	if (!TaskManager)
	{
		FWriteScopeLock WriteLock(AsyncLock);
		TaskManager = MakeShared<PCGExMT::FTaskManager>(this);
		TaskManager->OnEndCallback = [CtxHandle = GetWeakSelfHandle()](const bool bWasCancelled)
		{
			if (bWasCancelled)
			{
				return;
			}

			PCGEX_SHARED_CONTEXT_VOID(CtxHandle);

			FPCGExContext* Ctx = SharedContext.Get();

			if (Ctx && Ctx->ElementHandle)
			{
				Ctx->OnAsyncWorkEnd(bWasCancelled);
			}
			else
			{
				UE_LOG(LogPCGEx, Error, TEXT("OnEnd but no context or element handle!"))
			}
		};
	}

	return TaskManager;
}

void FPCGExContext::PauseContext()
{
	bIsPaused = true;
}

void FPCGExContext::UnpauseContext()
{
	bIsPaused = false;
}

bool FPCGExContext::IsRuntimeGen() const
{
	const UPCGComponent* Comp = GetComponent();
	return Comp && Comp->GenerationTrigger == EPCGComponentGenerationTrigger::GenerateAtRuntime;
}

namespace PCGEx
{
	// External-linkage global (not file-static -- unity-build safe by unique name). Relaxed
	// ordering is enough: consumers only poll a boolean snapshot from the game thread.
	std::atomic<int32> GPCGExLiveContextCount{0};

	bool AnyGenerationInFlight()
	{
		return GPCGExLiveContextCount.load(std::memory_order_relaxed) > 0;
	}
}

FPCGExContext::FPCGExContext()
{
	PCGEx::GPCGExLiveContextCount.fetch_add(1, std::memory_order_relaxed);

	// Create the PCG handle once, up front: the single source of truth for this context's lifetime,
	// read everywhere via GetWeakSelfHandle() so it is never resurrected after Release(). Must run
	// before ManagedObjects, which captures it.
	SelfHandle = GetOrCreateHandle();
	AsyncPinTracker = MakeShared<PCGExMT::FAsyncContextPinTracker>();

	WorkHandle = MakeShared<PCGEx::FWorkHandle>();
	ManagedObjects = MakeShared<PCGEx::FManagedObjects>(SelfHandle, WorkHandle);
	UniqueNameGenerator = MakeShared<FPCGExUniqueNameGenerator>();
	BufferProxyPool = MakeShared<PCGExData::IBufferProxyPool>();
}

FPCGExContext::~FPCGExContext()
{
	ManagedObjects->Flush(); // So cleanups can be recursively triggered while manager is still alive
	PCGExHelpers::SafeReleaseHandles(TrackedAssets);
	TrackedCachedAssets.Empty(); // wrappers self-release on drop (RAII); the subsystem cache may keep the asset warm

	PCGEx::GPCGExLiveContextCount.fetch_sub(1, std::memory_order_relaxed);
}

void FPCGExContext::ExecuteOnNotifyActors(const TArray<FName>& FunctionNames)
{
	// Execute PostProcess Functions
	if (!NotifyActors.IsEmpty())
	{
		if (IsInGameThread())
		{
			// FindUserFunctions does FindObject/StaticFindObjectFast -- illegal mid package-save or GC. This GT branch
			// can be reached via the marshal below being pumped during SavePackage's render flush; bail rather than crash.
			if (PCGExMT::IsObjectWorkBlocked()) { return; }

			TArray<AActor*> NotifyActorsArray = NotifyActors.Array();
			for (AActor* TargetActor : NotifyActorsArray)
			{
				if (!IsValid(TargetActor))
				{
					continue;
				}
				for (UFunction* Function : PCGExHelpers::FindUserFunctions(TargetActor->GetClass(), FunctionNames, {UPCGExFunctionPrototypes::GetPrototypeWithNoParams()}, this))
				{
					TargetActor->ProcessEvent(Function, nullptr);
				}
			}
		}
		else
		{
			PCGExMT::ExecuteOnMainThreadAndWait([&]()
			{
				ExecuteOnNotifyActors(FunctionNames);
			});
		}
	}
}

void FPCGExContext::AddExtraStructReferencedObjects(FReferenceCollector& Collector)
{
	FPCGContext::AddExtraStructReferencedObjects(Collector);
}

void FPCGExContext::AddNotifyActor(AActor* InActor)
{
	if (IsValid(InActor))
	{
		FWriteScopeLock WriteScopeLock(NotifyActorsLock);
		NotifyActors.Add(InActor);
	}
}
#pragma region State

bool FPCGExContext::IsWaitingForTasks()
{
	if (TaskManager)
	{
		return TaskManager->IsWaitingForTasks();
	}
	return false;
}

void FPCGExContext::ReadyForExecution()
{
	// Unpause last: the scheduler can re-enter PrepareData as soon as the pause clears.
	SetState(PCGExCommon::States::State_InitialExecution);
	bPreparationCompleted.store(true, std::memory_order_release);
	UnpauseContext();
}

void FPCGExContext::SetState(const PCGExCommon::ContextState StateId)
{
	CurrentState.store(StateId.GetComparisonIndex().ToUnstableInt(), std::memory_order_release);
}

void FPCGExContext::Done()
{
	SetState(PCGExCommon::States::State_Done);
}

bool FPCGExContext::DeferToScheduler()
{
	// Work still in flight resumes through OnAsyncWorkEnd; unpausing then would only make the scheduler spin.
	if (!IsWaitingForTasks())
	{
		UnpauseContext();
	}
	return false;
}

bool FPCGExContext::DriveAdvanceWork(const UPCGExSettings* InSettings)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FPCGExContext::DriveAdvanceWork)
	
	// This pattern short-circuits the PCG scheduler to avoid frame delays.
	// OnAsyncWorkEnd calls this directly so work continues immediately when async completes,
	// rather than waiting for PCG's next-frame scheduling. The compare_exchange ensures
	// only one caller drives at a time, with others setting bPendingAsyncWorkEnd for pickup.

	// Try to become the driver - only one caller can drive at a time
	bool bExpected = false;
	if (!bAdvanceWorkInProgress.compare_exchange_strong(bExpected, true, std::memory_order_acq_rel))
	{
		// Someone else is driving - request they do another round when done
		bPendingAsyncWorkEnd.store(true, std::memory_order_release);
		return false;
	}

	// We're the driver - keep advancing until no more pending completions
	bool bResult;
	do
	{
		bPendingAsyncWorkEnd.store(false, std::memory_order_release);

		if (!CanExecute())
		{
			bResult = true;
			break;
		}

		bResult = ElementHandle->AdvanceWork(this, InSettings);
	}
	while (bPendingAsyncWorkEnd.load(std::memory_order_acquire));

	bAdvanceWorkInProgress.store(false, std::memory_order_release);

	// Final check: pending may have been set between the do-while check and clearing the flag
	if (bPendingAsyncWorkEnd.exchange(false, std::memory_order_acq_rel))
	{
		return DriveAdvanceWork(InSettings);
	}

	// Safety net: if AdvanceWork signaled "done" (true) but the context was never properly
	// finalized, cancel to prevent a hang. This catches bugs where AdvanceWork returns true
	// without calling TryComplete() or CancelExecution() -- the context would remain paused
	// and PCG would wait forever. We cancel rather than complete because outputs are likely
	// incomplete in this state.
	if (bResult && !IsWorkCompleted() && !IsWorkCancelled())
	{
		const FString NodeName = InSettings ? InSettings->GetName() : TEXT("Unknown");
		UE_LOG(LogPCGEx, Error, TEXT("[%s] AdvanceWork returned true without completing or cancelling. Forcing cancellation to prevent hang. Please report this at https://github.com/Nebukam/PCGExtendedToolkit/issues"), *NodeName);
		CancelExecution(FString::Printf(TEXT("[%s] AdvanceWork returned true without proper finalization. Please report this issue."), *NodeName));
	}

	return bResult;
}

bool FPCGExContext::TryComplete(const bool bForce)
{
	if (IsWorkCancelled() || IsWorkCompleted())
	{
		return true;
	}
	if (!bForce && !IsDone())
	{
		return false;
	}

	bool bExpected = false;
	if (bWorkCompleted.compare_exchange_strong(bExpected, true, std::memory_order_acq_rel))
	{
		OnComplete();
	}

	return true;
}

void FPCGExContext::OnAsyncWorkEnd(const bool bWasCancelled)
{
	PCGEX_SHARED_CONTEXT_VOID(GetWeakSelfHandle());

	if (bWasCancelled || IsWorkCancelled())
	{
		// A cancel can land while async work is still in flight and the context is paused. CancelExecution
		// unpauses once, but a subsequent re-pause can consume that wake-up and strand the task in PCG's
		// PausedTasks forever. Unpause again here so PCG re-ticks and finalizes the cancelled task cleanly
		// (CanExecute() is false, so the re-tick just completes it - no double work).
		UnpauseContext();
		return;
	}

	// Use DriveAdvanceWork which handles all coordination
	// If someone else is driving, it will set bPendingAsyncWorkEnd for them to pick up
	const UPCGExSettings* Settings = GetInputSettings<UPCGExSettings>();
	switch (CurrentPhase)
	{
	case EPCGExecutionPhase::PrepareData:
		ElementHandle->AdvancePreparation(this, Settings);
		break;
	case EPCGExecutionPhase::Execute:
		DriveAdvanceWork(Settings);
		break;
	default:
		break;
	}
}

void FPCGExContext::OnComplete()
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FPCGExContext::OnComplete);

	if (ElementHandle)
	{
		ElementHandle->CompleteWork(this);
	}

	PCGEX_TERMINATE_ASYNC

	{
		// Flush staged outputs into the PCG output data. Also remove them from
		// ManagedObjects since PCG now owns the data lifecycle.
		FWriteScopeLock WriteScopeLock(StagingLock);
		const int32 FirstStaged = OutputData.TaggedData.Num();
		OutputData.TaggedData.Append(MoveTemp(StagedData));
		ManagedObjects->Remove(TConstArrayView<FPCGTaggedData>(OutputData.TaggedData).RightChop(FirstStaged));
		StagedData.Empty();
	}

	FinalizeMutableOutputs();

	// Unpause allows the PCG scheduler to collect our outputs and mark the node complete.
	UnpauseContext();
}

#pragma endregion

#pragma region Async resource management

namespace PCGExContextAssets
{
	// The object one of the tracked wrappers recorded for Path. The caller holds AssetsLock.
	UObject* FindTrackedObject(TConstArrayView<TSharedPtr<PCGExHelpers::FPCGExSharedAssetHandle>> Handles, const FSoftObjectPath& Path)
	{
		for (const TSharedPtr<PCGExHelpers::FPCGExSharedAssetHandle>& Handle : Handles)
		{
			if (UObject* Object = Handle->FindLoadedObject(Path)) { return Object; }
		}
		return nullptr;
	}
}

TSet<FSoftObjectPath>& FPCGExContext::GetRequiredAssets()
{
	FWriteScopeLock WriteScopeLock(AssetsLock);
	if (!RequiredAssets)
	{
		RequiredAssets = MakeShared<TSet<FSoftObjectPath>>();
	}
	return *RequiredAssets.Get();
}

void FPCGExContext::RegisterAssetDependencies()
{
}

void FPCGExContext::AddAssetDependency(const FSoftObjectPath& Dependency)
{
	FWriteScopeLock WriteScopeLock(AssetsLock);
	if (!RequiredAssets)
	{
		RequiredAssets = MakeShared<TSet<FSoftObjectPath>>();
	}
	RequiredAssets->Add(Dependency);
}

void FPCGExContext::AddAssetDependencies(const TSet<FSoftObjectPath>& Dependencies)
{
	if (Dependencies.IsEmpty())
	{
		return;
	}
	FWriteScopeLock WriteScopeLock(AssetsLock);
	if (!RequiredAssets)
	{
		RequiredAssets = MakeShared<TSet<FSoftObjectPath>>();
	}
	RequiredAssets->Append(Dependencies);
}

bool FPCGExContext::LoadAssets()
{
	bWarmDependencies = false;

	if (!RequiredAssets || RequiredAssets->IsEmpty())
	{
		return false;
	}

	SetState(PCGExCommon::States::State_LoadingAssetDependencies);

	// LoadTracked returns true when every dependency was already resident (warm cache) and the load
	// therefore completed synchronously in this call. Record that so AdvancePreparation can skip the
	// async yield, and so downstream PostLoadAssetsDependencies overrides can tell a warm re-run from
	// a cold load via bWarmDependencies.
	bWarmDependencies = PCGExHelpers::LoadTracked(
		GetTaskManager(),
		[CtxHandle = GetWeakSelfHandle()]() -> TArray<FSoftObjectPath>
		{
			PCGEX_SHARED_CONTEXT_RET(CtxHandle, {})
			return SharedContext.Get()->RequiredAssets->Array();
		}, [CtxHandle = GetWeakSelfHandle()](const bool bSuccess)
		{
			PCGEX_SHARED_CONTEXT_VOID(CtxHandle)
			if (!bSuccess)
			{
				SharedContext.Get()->CancelExecution("Error loading assets.");
			}
		});


	return true;
}


void FPCGExContext::TrackAssetsHandle(const TSharedPtr<FStreamableHandle>& InHandle)
{
	if (!InHandle.IsValid() || !InHandle->IsActive())
	{
		return;
	}
	{
		FWriteScopeLock WriteScopeLock(AssetsLock);
		TrackedAssets.Add(InHandle);
	}
}

void FPCGExContext::TrackCachedAsset(const TSharedPtr<PCGExHelpers::FPCGExSharedAssetHandle>& InHandle)
{
	if (!InHandle.IsValid())
	{
		return;
	}
	{
		FWriteScopeLock WriteScopeLock(AssetsLock);
		TrackedCachedAssets.AddUnique(InHandle);
	}
}

UObject* FPCGExContext::ResolveObject_AnyThread(const FSoftObjectPath& Path) const
{
	if (Path.IsNull()) { return nullptr; }

	{
		FReadScopeLock ReadScopeLock(AssetsLock);
		if (UObject* Object = PCGExContextAssets::FindTrackedObject(TrackedCachedAssets, Path)) { return Object; }
	}

	return PCGExHelpers::ResolveObject_AnyThread(Path);
}

void FPCGExContext::ResolveObjects_AnyThread(TConstArrayView<FSoftObjectPath> Paths, TArray<UObject*>& OutObjects) const
{
	OutObjects.Init(nullptr, Paths.Num());
	{
		FReadScopeLock ReadScopeLock(AssetsLock);
		for (int32 i = 0; i < Paths.Num(); i++)
		{
			OutObjects[i] = PCGExContextAssets::FindTrackedObject(TrackedCachedAssets, Paths[i]);
		}
	}

	PCGExHelpers::ResolveMissingObjects_AnyThread(Paths, OutObjects);
}

FPCGCrc FPCGExContext::GetInputSettingsCrc() const
{
	const UPCGSettings* InSettings = GetInputSettings<UPCGSettings>();
	const FPCGCrc Crc = InSettings ? InSettings->GetSettingsCrc() : FPCGCrc();
	return Crc.IsValid() ? Crc : FPCGCrc(0);
}

FPCGCrc FPCGExContext::GetExecutionCrc(const bool bWithSettings) const
{
	FScopeLock Lock(&ManagedResourcesLock);

	FPCGCrc& Crc = ExecutionCrcs[bWithSettings ? 1 : 0];
	if (Crc.IsValid())
	{
		return Crc;
	}

	Crc = bWithSettings ? GetInputSettingsCrc() : FPCGCrc(0);

	if (const FPCGStack* CurrentStack = GetStack())
	{
		Crc.Combine(CurrentStack->GetCrc());
	}

	// The stack stops at the owning graph, so the node name tells same-settings nodes apart. Not GetTypeHash: an FName hash is per session.
	if (Node)
	{
		Crc.Combine(FCrc::StrCrc32(*Node->GetName()));
	}

	return Crc;
}

FPCGCrc FPCGExContext::GetSlotCrc(const int32 InIndex, const bool bWithSettings) const
{
	FPCGCrc Crc = GetExecutionCrc(bWithSettings);
	Crc.Combine(static_cast<uint32>(InIndex));
	return Crc;
}

bool FPCGExContext::IsContentHashUsable() const
{
	// With the full point CRC off, the engine hashes a point data's per-session id instead of its points.
	static const IConsoleVariable* CVarFullPointDataCrc = IConsoleManager::Get().FindConsoleVariable(TEXT("pcg.Cache.FullPointDataCrc"));
	if (CVarFullPointDataCrc && !CVarFullPointDataCrc->GetBool())
	{
		return false;
	}

	// A runtime-generated component only ever regenerates from a full release: nothing is left to compare against.
	const UPCGComponent* SrcComp = GetComponent();
	return !SrcComp || SrcComp->GenerationTrigger != EPCGComponentGenerationTrigger::GenerateAtRuntime;
}

FPCGCrc FPCGExContext::GetInputContentCrc(const FName InMainPin, const UPCGData* InMainData) const
{
	if (!IsContentHashUsable())
	{
		return FPCGCrc();
	}

	FPCGCrc Crc;
	{
		FScopeLock Lock(&ManagedResourcesLock);

		if (!SideInputsCrc.IsValid() || SideInputsPin != InMainPin)
		{
			SideInputsPin = InMainPin;
			SideInputsCrc = GetInputSettingsCrc();

			for (const FPCGTaggedData& TaggedData : InputData.TaggedData)
			{
				// A factory's CRC is its object identity, so it is per session; what a factory decides is the caller's to hash.
				if (!TaggedData.Data || TaggedData.Pin == InMainPin || TaggedData.Data->IsA<UPCGExParamDataBase>())
				{
					continue;
				}

				SideInputsCrc.Combine(FCrc::StrCrc32(*TaggedData.Pin.ToString()));
				SideInputsCrc.Combine(TaggedData.Data->GetOrComputeCrc(/*bFullDataCrc=*/true));
			}
		}

		Crc = SideInputsCrc;
	}

	if (InMainData)
	{
		Crc.Combine(InMainData->GetOrComputeCrc(/*bFullDataCrc=*/true));
	}

	return Crc;
}

void FPCGExContext::IndexReclaimableResources() const
{
	check(IsInGameThread());

	if (bReclaimableResourcesIndexed)
	{
		return;
	}

	bReclaimableResourcesIndexed = true;

	// One walk of the managed resources per execution: a node with a component per segment reclaims thousands.
	GetMutableComponent()->ForEachManagedResource(
		[&](UPCGManagedResource* InResource)
		{
			// Still unused = soft-released by this regeneration and not claimed yet.
			if (!InResource->GetCrc().IsValid() || !InResource->IsMarkedUnused() || !InResource->CanBeUsed())
			{
				return;
			}

			if (UPCGExManagedComponent* Component = Cast<UPCGExManagedComponent>(InResource))
			{
				ReclaimableComponents.Add(InResource->GetCrc().GetValue(), Component);
			}
			else if (UPCGExManagedActors* Actors = Cast<UPCGExManagedActors>(InResource))
			{
				ReclaimableActors.Add(InResource->GetCrc().GetValue(), Actors);
			}
		});
}

UPCGExManagedActors* FPCGExContext::ReclaimOrAddManagedActors(const FPCGCrc& SlotCrc, const FPCGCrc& ContentCrc, const int32 NumActors, bool& bOutCurrent) const
{
	IndexReclaimableResources();

	UPCGComponent* SrcComp = GetMutableComponent();
	UPCGExManagedActors* ManagedActors = nullptr;

	for (auto It = ReclaimableActors.CreateKeyIterator(SlotCrc.GetValue()); It; ++It)
	{
		UPCGExManagedActors* Candidate = It.Value();

#if WITH_EDITOR
		if (Candidate->IsPreview() != SrcComp->IsInPreviewMode())
		{
			continue;
		}
#endif

		if (Candidate->IsMarkedUnused())
		{
			ManagedActors = Candidate;
			It.RemoveCurrent();
			break;
		}
	}

	if (ManagedActors)
	{
		// Keeps the actors from the end-of-run cleanup, whether or not they are still current.
		ManagedActors->MarkAsReused();

		bOutCurrent = ManagedActors->IsCurrent(ContentCrc, NumActors);
		if (!bOutCurrent)
		{
			ManagedActors->BeginRespawn();
		}

		return ManagedActors;
	}

	bOutCurrent = false;

	ManagedActors = NewObject<UPCGExManagedActors>(SrcComp);
	ManagedActors->SetCrc(SlotCrc);

#if WITH_EDITOR
	// Without this the resource may not match the component's editing mode, and its actors get treated as transient.
	ManagedActors->SetIsPreview(SrcComp->IsInPreviewMode());
#endif

	SrcComp->AddToManagedResources(ManagedActors);
	return ManagedActors;
}

UActorComponent* FPCGExContext::ReclaimOrCreateComponent(AActor* InParent, UClass* InComponentClass, const FName InBaseName, const FPCGCrc& SlotCrc, FPCGExComponentSlot& OutSlot) const
{
	IndexReclaimableResources();

	const bool bIsPreviewMode = GetComponent()->IsInPreviewMode();

	OutSlot.Crc = SlotCrc;
	OutSlot.Reclaimed = nullptr;

	for (auto It = ReclaimableComponents.CreateKeyIterator(SlotCrc.GetValue()); It; ++It)
	{
		UPCGExManagedComponent* Candidate = It.Value();
		const UActorComponent* Component = Candidate->GeneratedComponent.Get();

		if (Component && Candidate->IsMarkedUnused() && Component->IsA(InComponentClass) && Component->GetOwner() == InParent && Component->HasAnyFlags(RF_Transient) == bIsPreviewMode)
		{
			OutSlot.Reclaimed = Candidate;
			It.RemoveCurrent();
			break;
		}
	}

	if (!OutSlot.Reclaimed)
	{
		return NewObject<UActorComponent>(InParent, InComponentClass, MakeUniqueObjectName(InParent, InComponentClass, InBaseName), bIsPreviewMode ? RF_Transient : RF_NoFlags);
	}

	OutSlot.Reclaimed->MarkAsReused();

	// Handed back the way a new component starts out (unregistered, untagged, detached at identity, no material override), so one build path serves both.
	UActorComponent* Component = OutSlot.Reclaimed->GeneratedComponent.Get();
	Component->UnregisterComponent();
	Component->ComponentTags.Reset();

	if (USceneComponent* SceneComponent = Cast<USceneComponent>(Component))
	{
		SceneComponent->DetachFromComponent(FDetachmentTransformRules(EDetachmentRule::KeepRelative, false));
		SceneComponent->SetRelativeTransform(FTransform::Identity);
	}

	if (UMeshComponent* MeshComponent = Cast<UMeshComponent>(Component))
	{
		MeshComponent->EmptyOverrideMaterials();
	}

	return Component;
}

UPCGManagedComponent* FPCGExContext::AttachManagedComponent(AActor* InParent, UActorComponent* InComponent, const FAttachmentTransformRules& AttachmentRules, const FPCGExComponentSlot& InSlot) const
{
	const FPCGCrc& ReuseCrc = InSlot.Crc;
	UPCGExManagedComponent* const InReclaimed = InSlot.Reclaimed;

	// Transfers a component from PCGEx internal management to PCG's managed resource system.
	// This ensures PCG can clean up the component on re-generate/destroy, while the component
	// remains tagged for PCG ownership (source component name + DefaultPCGTag).
	UPCGComponent* SrcComp = GetMutableComponent();

	const bool bIsPreviewMode = SrcComp->IsInPreviewMode();

	InComponent->ComponentTags.Reserve(InComponent->ComponentTags.Num() + 2);
	InComponent->ComponentTags.Add(SrcComp->GetFName());
	InComponent->ComponentTags.Add(PCGHelpers::DefaultPCGTag);

	USceneComponent* SceneComponent = Cast<USceneComponent>(InComponent);
	UPCGManagedComponent* ManagedComponent = InReclaimed;

	if (InReclaimed)
	{
		check(InReclaimed->GeneratedComponent.Get() == InComponent);
	}
	else
	{
		// Remove from internal management first. If it wasn't internally managed
		// (e.g. created externally), clear root/async flags that would prevent GC.
		if (!ManagedObjects->Remove(InComponent))
		{
			InComponent->RemoveFromRoot();
			InComponent->ClearInternalFlags(EInternalObjectFlags::Async);
		}

		UClass* ResourceClass = ReuseCrc.IsValid() ? UPCGExManagedComponent::StaticClass() : UPCGManagedComponent::StaticClass();
		ManagedComponent = NewObject<UPCGManagedComponent>(SrcComp, ResourceClass);
		ManagedComponent->GeneratedComponent = InComponent;
		ManagedComponent->SetCrc(ReuseCrc);
		SrcComp->AddToManagedResources(ManagedComponent);

		if (IPCGExManagedComponentInterface* Managed = Cast<IPCGExManagedComponentInterface>(InComponent))
		{
			Managed->SetManagedComponent(ManagedComponent);
		}
	}

	InParent->Modify(!bIsPreviewMode);

	InComponent->RegisterComponent();
	if (!InReclaimed)
	{
		InParent->AddInstanceComponent(InComponent);
	}

	if (SceneComponent)
	{
		USceneComponent* Root = InParent->GetRootComponent();
		SceneComponent->SetMobility(Root->Mobility);
		SceneComponent->AttachToComponent(Root, AttachmentRules);
	}

	return ManagedComponent;
}

void FPCGExContext::AddConsumableAttributeName(const FName InName)
{
	{
		FReadScopeLock ReadScopeLock(ConsumableAttributesLock);
		if (ConsumableAttributesSet.Contains(InName))
		{
			return;
		}
	}
	{
		FWriteScopeLock WriteScopeLock(ConsumableAttributesLock);
		ConsumableAttributesSet.Add(InName);
	}
}

void FPCGExContext::AddProtectedAttributeName(const FName InName)
{
	{
		FReadScopeLock ReadScopeLock(ProtectedAttributesLock);
		if (ProtectedAttributesSet.Contains(InName))
		{
			return;
		}
	}
	{
		FWriteScopeLock WriteScopeLock(ProtectedAttributesLock);
		ProtectedAttributesSet.Add(InName);
	}
}

void FPCGExContext::AddProtectedAttribute(const FPCGAttributeIdentifier& InIdentifier)
{
	FWriteScopeLock WriteScopeLock(ProtectedAttributesLock);
	ProtectedAttributeIdentifiers.AddUnique(InIdentifier);
}

void FPCGExContext::EDITOR_TrackPath(const FSoftObjectPath& Path, const bool bIsCulled)
{
#if WITH_EDITOR
	FPCGDynamicTrackingHelper::AddSingleDynamicTrackingKey(this, FPCGSelectionKey::CreateFromPath(Path), false);
#endif
}

void FPCGExContext::EDITOR_TrackClass(const TSubclassOf<UObject>& InSelectionClass, bool bIsCulled)
{
#if WITH_EDITOR
	FPCGDynamicTrackingHelper::AddSingleDynamicTrackingKey(this, FPCGSelectionKey(InSelectionClass), false);
#endif
}

void FPCGExContext::EDITOR_TrackPCGComponentData(const UPCGComponent* InComponent, const bool bIsCulled)
{
#if WITH_EDITOR
	if (!InComponent) { return; }

	const AActor* Owner = InComponent->GetOwner();
	if (!Owner) { return; }

	// The UPCGComponent extra dependency is mandatory: without it the actor/component mapping filters out
	// the dirty when a change originates from a PCG component regen (PCGActorAndComponentMapping ClearCacheForKeys).
	FPCGSelectionKey Key = FPCGSelectionKey::CreateFromObjectPtr(Owner);
	Key.SetExtraDependency(UPCGComponent::StaticClass());
	FPCGDynamicTrackingHelper::AddSingleDynamicTrackingKey(this, MoveTemp(Key), bIsCulled);
#endif
}

bool FPCGExContext::CanExecute() const
{
	return !InputData.bCancelExecution && !IsWorkCancelled() && !IsWorkCompleted();
}

namespace PCGExContextFinalize
{
	// After a mid-flight cancel, holds the context alive via a strong handle pin and drops it from a
	// game-thread tick once the pin count hits 0 -- so the context's UObject/GC teardown runs on the
	// game thread, never a worker. See FPCGExContext::CancelExecution and FAsyncContextPinTracker.
	class FGameThreadFinalizer : public TSharedFromThis<FGameThreadFinalizer>
	{
		TSharedPtr<FPCGContextHandle> Pin;
		TSharedPtr<PCGExMT::FAsyncContextPinTracker> Tracker;

	public:
		FGameThreadFinalizer(TSharedPtr<FPCGContextHandle> InPin, TSharedPtr<PCGExMT::FAsyncContextPinTracker> InTracker)
			: Pin(MoveTemp(InPin))
			  , Tracker(MoveTemp(InTracker))
		{
		}

		// Queues the next poll on the game thread; never drops the pin synchronously, so it is safe to
		// call inline from CancelExecution (a method on the very context being kept alive).
		static void ScheduleNextPoll(const TSharedPtr<FGameThreadFinalizer>& Self)
		{
			if (UPCGExSubSystem* Subsystem = UPCGExSubSystem::GetSubsystemForCurrentWorld())
			{
				Subsystem->RegisterBeginTickAction([Self]() { Self->PollGameThread(); });
			}
			else
			{
				// No subsystem to tick on (e.g. world teardown). Re-enter via the game-thread task queue
				// instead of dropping the pin here: tasks may still be pinning the context (Num() > 0),
				// and PollGameThread is the single place that drops it -- on the game thread, at Num()==0.
				AsyncTask(ENamedThreads::GameThread, [Self]() { Self->PollGameThread(); });
			}
		}

		// Runs on the subsystem's game-thread tick.
		void PollGameThread()
		{
			if (!Pin)
			{
				return;
			}

			if (!Tracker || Tracker->Num() == 0)
			{
				// All async tasks have released the context: drop the keep-alive here. If it is the
				// last reference, the context is destroyed now -- on the game thread, not on a worker.
				Pin.Reset();
				return;
			}

			// Pins still outstanding -- poll again next frame.
			ScheduleNextPoll(SharedThis(this));
		}
	};
}

bool FPCGExContext::CancelExecution(const FString& InReason)
{
	bool bExpected = false;
	if (bWorkCancelled.compare_exchange_strong(bExpected, true, std::memory_order_acq_rel))
	{
		FSharedContext<FPCGExContext> SharedContext(GetWeakSelfHandle());

		if (!bQuietCancellationError && !InReason.IsEmpty())
		{
			PCGE_LOG_C(Error, GraphAndLog, this, FTEXT(InReason));
		}

		PCGEX_TERMINATE_ASYNC

		// Mid-flight cancel: PCG releases this context on the game thread while async tasks may still
		// be pinning it, so the last task to release would otherwise destroy it off-thread. Keep it
		// pinned and let FGameThreadFinalizer drop the pin from a game-thread tick once all pins are
		// gone. No-op when nothing is in flight.
		if (TSharedPtr<FPCGContextHandle> KeepAlive = GetWeakSelfHandle().Pin())
		{
			PCGExMT::ExecuteOnMainThread(
				[Finalizer = MakeShared<PCGExContextFinalize::FGameThreadFinalizer>(KeepAlive, AsyncPinTracker)]()
				{
					PCGExContextFinalize::FGameThreadFinalizer::ScheduleNextPoll(Finalizer);
				});
		}

		OutputData.Reset();
		if (bPropagateAbortedExecution)
		{
			OutputData.bCancelExecution = true;
		}

		UnpauseContext();
	}

	return true;
}

#pragma endregion

#undef LOCTEXT_NAMESPACE
