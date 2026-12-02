// Copyright 2026 Timothé Lapetite and contributors
// Released under the MIT license https://opensource.org/license/MIT/

#pragma once

#include "CoreMinimal.h"

namespace PCGExPCGInterop
{
	/**
	 * Editor only, no-op otherwise. Game thread only. Broadcasts the standard object-changed pair for InChanged (an
	 * actor, or one of its components) so PCG components tracking that actor dirty and refresh. InWriter's original
	 * PCG component (if any) is bracketed with the engine's ignore-change-origin scope for the synchronous dispatch,
	 * so a writer never refreshes itself. Two writers on one actor both notifying refresh each other on every generation.
	 */
	PCGEXELEMENTSBRIDGES_API void NotifyTrackedActorChanged(UObject* InChanged, UObject* InWriter);
}
