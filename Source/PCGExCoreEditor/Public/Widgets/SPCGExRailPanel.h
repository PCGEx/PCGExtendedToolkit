// Copyright 2026 Timothé Lapetite and contributors
// Released under the MIT license https://opensource.org/license/MIT/

#pragma once

#include "CoreMinimal.h"
#include "Misc/Attribute.h"
#include "Styling/SlateColor.h"
#include "Styling/SlateTypes.h"
#include "Textures/SlateIcon.h"
#include "Widgets/DeclarativeSyntaxSupport.h"
#include "Widgets/SCompoundWidget.h"

class SBox;

/** One tab of the rail. */
struct FPCGExRailTab
{
	FName Id;
	/** Its first letter stands in for a missing icon, and it is the tooltip when Tooltip is empty. */
	FText Label;
	FText Tooltip;
	/** Optional: a brush that was never registered (GetOptionalIcon) falls back to the letter. */
	FSlateIcon Icon;
};

DECLARE_DELEGATE_OneParam(FOnPCGExRailTabPicked, FName);

/**
 * The two-zone shell of an editor-mode side panel: a full-height rail of square icon toggles beside a content
 * column that scrolls on its own. It owns the look (the two tints, the cell size, the toggle style, the
 * letter fallback) and the tab strip; which tab is active and what the column shows are its user's.
 * The host must give it a fill-height slot, or the rail stops at the content's height.
 */
class PCGEXCOREEDITOR_API SPCGExRailPanel : public SCompoundWidget
{
public:
	SLATE_BEGIN_ARGS(SPCGExRailPanel)
			: _ContentPadding(FMargin(2.0f, 0.0f))
			  , _LetterSize(10)
		{
		}

		/** The id of the tab drawn as active. */
		SLATE_ATTRIBUTE(FName, ActiveTab)
		/** Fired with a tab's id when the user picks one that is not active. */
		SLATE_EVENT(FOnPCGExRailTabPicked, OnTabPicked)
		/** Around the scrolling content column. */
		SLATE_ARGUMENT(FMargin, ContentPadding)
		/** Point size of the letter standing in for a tab without an icon. */
		SLATE_ARGUMENT(int32, LetterSize)
		SLATE_ARGUMENT(TArray<FPCGExRailTab>, Tabs)
		SLATE_DEFAULT_SLOT(FArguments, Content)

	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs);

	/** Replace the tab strip. No tab collapses the rail to zero width. */
	void SetTabs(TConstArrayView<FPCGExRailTab> InTabs);

private:
	FSlateColor GetTabTint(FName InId) const;
	ECheckBoxState GetTabState(FName InId) const;
	void OnTabStateChanged(ECheckBoxState InState, FName InId);

	TAttribute<FName> ActiveTab;
	FOnPCGExRailTabPicked OnTabPicked;
	int32 LetterSize = 10;

	TSharedPtr<SBox> RailArea;
};
