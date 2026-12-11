// Copyright 2026 Timothé Lapetite and contributors
// Released under the MIT license https://opensource.org/license/MIT/

#include "Helpers/PCGExTextureReadback.h"

#include "PCGCommon.h"
#include "PCGContext.h"
#include "PCGExSubSystem.h"
#include "PCGGraphExecutionInspection.h"
#include "PCGGraphExecutionStateInterface.h"
#include "Async/Async.h"
#include "Compute/Data/PCGProxyForGPUData.h"
#include "Data/PCGTextureData.h"

namespace PCGExTextureReadback
{
	bool HasPendingTexture(const FPCGContext* InContext)
	{
		return InContext->InputData.TaggedData.ContainsByPredicate([](const FPCGTaggedData& TaggedData)
		{
			const UPCGTexture2DSingleBaseData* Texture = Cast<UPCGTexture2DSingleBaseData>(TaggedData.Data);
			return Texture && !Texture->IsReadbackComplete();
		});
	}

	// Not PCGHelpers::ExecuteOnGameThread: it runs inline on the game thread, so the task would be picked again at once.
	void WakeOnNextTick(FPCGContext* InTaskContext)
	{
		TFunction<void()> Wake = [InTaskHandle = InTaskContext->GetOrCreateHandle()]()
		{
			if (const TSharedPtr<FPCGContextHandle> SharedHandle = InTaskHandle.Pin())
			{
				if (FPCGContext* TaskContext = SharedHandle->GetContext())
				{
					TaskContext->bIsPaused = false;
				}
			}
		};

		// The task's own world: a wake queued on another world's subsystem is lost if that world ends first.
		if (UPCGExSubSystem* Subsystem = UPCGExSubSystem::GetSubsystemForContext(InTaskContext))
		{
			Subsystem->RegisterBeginTickAction(MoveTemp(Wake));
		}
		else
		{
			AsyncTask(ENamedThreads::GameThread, MoveTemp(Wake));
		}
	}

	bool HasGPUProxyInput(const FPCGContext* InContext)
	{
		return InContext->InputData.TaggedData.ContainsByPredicate([](const FPCGTaggedData& TaggedData)
		{
			return Cast<UPCGProxyForGPUData>(TaggedData.Data) != nullptr;
		});
	}

	bool RequestPending(FPCGContext* InContext)
	{
		if (!HasPendingTexture(InContext))
		{
			return true;
		}

		// RequestCPUReadback is game thread only and can touch the texture source, hence a task of its own.
		auto Readback = [ContextHandle = InContext->GetOrCreateHandle()](FPCGContext* TaskContext)
		{
			const TSharedPtr<FPCGContextHandle> SharedHandle = ContextHandle.Pin();
			FPCGContext* Context = SharedHandle ? SharedHandle->GetContext() : nullptr;
			if (!Context)
			{
				return true;
			}

			bool bAllComplete = true;
			for (const FPCGTaggedData& TaggedData : Context->InputData.TaggedData)
			{
				const UPCGTexture2DSingleBaseData* Texture = Cast<UPCGTexture2DSingleBaseData>(TaggedData.Data);
				if (!Texture || Texture->IsReadbackComplete())
				{
					continue;
				}

#if WITH_EDITOR
				if (Context->Node && Context->GetStack() && Context->ExecutionSource.IsValid())
				{
					Context->ExecutionSource->GetExecutionState().GetInspection().NotifyGPUToCPUReadback(Context->Node, Context->GetStack());
				}
#endif

				if (!Texture->RequestCPUReadback())
				{
					bAllComplete = false;
				}
			}

			if (!bAllComplete)
			{
				// Paused, not just unfinished: the executor re-runs an unfinished game thread task until its tick budget is spent.
				TaskContext->bIsPaused = true;
				WakeOnNextTick(TaskContext);
			}

			return bAllComplete;
		};

		FPCGScheduleGenericParams Params(MoveTemp(Readback), InContext->ExecutionSource.Get());
		Params.bCanExecuteOnlyOnMainThread = true;

		const FPCGTaskId TaskId = InContext->ScheduleGeneric(Params);
		if (!ensure(TaskId != InvalidPCGTaskId))
		{
			return true;
		}

		InContext->DynamicDependencies.Add(TaskId);
		return false;
	}
}
