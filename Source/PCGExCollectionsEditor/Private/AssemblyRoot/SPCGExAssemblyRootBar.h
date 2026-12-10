// Copyright 2026 Timothé Lapetite and contributors
// Released under the MIT license https://opensource.org/license/MIT/

#pragma once

#include "CoreMinimal.h"
#include "AssemblyRoot/PCGExAssemblyRootEditorActions.h"
#include "Widgets/SCompoundWidget.h"

/**
 * Viewport overlay bar for the stock assembly root's quick actions, built into the shared control bar
 * (SPCGExControlBar). Hosted on the active level viewport by FPCGExAssemblyRootEditorHost only while a
 * stock root is in play; rows disable rather than hide so the bar always advertises what it can do.
 */
class SPCGExAssemblyRootBar final : public SCompoundWidget
{
public:
	SLATE_BEGIN_ARGS(SPCGExAssemblyRootBar)
		{
		}

	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs);

private:
	/** Per-frame memo: every row's enabled binding polls each Slate frame, and one selection walk answers them all. */
	bool CanExecute(PCGExAssemblyRootEditor::EAction Action) const;

	mutable uint64 MemoFrame = MAX_uint64;
	mutable bool bMemoCanExecute[3] = {false, false, false};
};
