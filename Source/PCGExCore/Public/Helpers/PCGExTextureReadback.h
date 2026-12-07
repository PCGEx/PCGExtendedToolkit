// Copyright 2026 Timothé Lapetite and contributors
// Released under the MIT license https://opensource.org/license/MIT/

#pragma once

#include "CoreMinimal.h"

struct FPCGContext;

namespace PCGExTextureReadback
{
	/** True when an input is GPU proxy data, which only the engine's own input conversion turns into CPU data. */
	PCGEXCORE_API bool HasGPUProxyInput(const FPCGContext* InContext);

	/** Requests the CPU pixels of every texture input still missing them. True when none is pending; false once the wait
	 *  is in InContext->DynamicDependencies: return false from PrepareDataInternal, then call again on re-entry. */
	PCGEXCORE_API bool RequestPending(FPCGContext* InContext);
}
