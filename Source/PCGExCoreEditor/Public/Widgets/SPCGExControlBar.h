// Copyright 2026 Timothé Lapetite and contributors
// Released under the MIT license https://opensource.org/license/MIT/

#pragma once

#include "CoreMinimal.h"
#include "Framework/SlateDelegates.h"
#include "Input/Reply.h"
#include "Math/Color.h"
#include "Misc/Attribute.h"
#include "Misc/Optional.h"
#include "Types/SlateEnums.h"
#include "Widgets/DeclarativeSyntaxSupport.h"
#include "Widgets/SCompoundWidget.h"

class SMenuAnchor;
struct FSlateBrush;

/**
 * The vocabulary of a viewport control bar: a bar is a row of groups, a group is a row of controls. A
 * surface declares WHAT it offers (labels, rules, callbacks) through these and SPCGExControlBar owns how
 * it looks and behaves, so every PCGEx editor overlay reads as one system.
 */
namespace PCGExControlBar
{
	/** Tint of a control that destroys or detaches authored content, on any PCGEx editor surface. */
	inline constexpr FLinearColor DangerTint(1.0f, 0.25f, 0.2f);

	/** Gap between a bar docked bottom-centre and the viewport edge: clear of the engine's own corner widgets. */
	inline constexpr float ViewportDockMargin = 24.0f;

	/** What a group's backdrop says about its controls. */
	enum class ESurface : uint8
	{
		/** Opaque: commands, the things the bar is there to do. */
		Solid,
		/** Semi-transparent: display state and filters, secondary to the commands. */
		Soft
	};

	enum class EControlKind : uint8
	{
		/** Performs something on click. Filled. */
		Action,
		/** Offers choices on click. Filled, with a chevron. */
		Menu,
		/** Holds a state. Outlined, never filled, so it cannot be mistaken for an action. */
		Toggle,
		/** A whole number stepped by one: caption, minus, value, plus. */
		Stepper,
		/** Subdued text that does nothing: a caption or a readout. */
		Label,
		/** A caller-made widget, for a control this vocabulary has no kind for. */
		Custom
	};

	/** One control. Made through the named constructors, then refined by chaining. */
	struct PCGEXCOREEDITOR_API FControl
	{
		static FControl Action(const TAttribute<FText>& InLabel, const TAttribute<FText>& InTooltip, const FSimpleDelegate& InOnExecute);
		/** The menu content is asked for on every open. A bound label lets the button show the current choice. */
		static FControl Menu(const TAttribute<FText>& InLabel, const TAttribute<FText>& InTooltip, const FOnGetContent& InOnGetMenu);
		static FControl Toggle(const TAttribute<FText>& InLabel, const TAttribute<FText>& InTooltip, const TAttribute<bool>& InIsChecked, const FOnBooleanValueChanged& InOnToggled);
		/** The host owns the value: a press asks for the next one through InOnValueChanged and changes nothing itself.
		 *  InValue is read several times a frame, so it must be cheap. Unbounded until WithRange. */
		static FControl Stepper(const TAttribute<FText>& InLabel, const TAttribute<FText>& InTooltip, const TAttribute<int32>& InValue, const FOnInt32ValueChanged& InOnValueChanged);
		static FControl Label(const TAttribute<FText>& InText);
		/** The widget owns its own look and focus rules; the group still disables it. */
		static FControl Custom(const TSharedRef<SWidget>& InWidget);

		FControl& WithIcon(const FSlateBrush* InIcon);
		/** Wears DangerTint. Actions and menus only. */
		FControl& AsDanger();
		/** Steppers only. A press never asks for a value outside the range, and the side that has reached its end is disabled. */
		FControl& WithRange(const TOptional<int32>& InMin, const TOptional<int32>& InMax);
		/** Drives ENABLED state, never visibility: a bar advertises what its surface can do. */
		FControl& EnabledWhen(const TAttribute<bool>& InIsEnabled);

		EControlKind Kind = EControlKind::Action;
		/** A control's words: the face of a button or toggle, a stepper's caption, a label's text. */
		TAttribute<FText> Text;
		TAttribute<FText> Tooltip;
		const FSlateBrush* Icon = nullptr;
		bool bDanger = false;
		TAttribute<bool> IsEnabled;

		FSimpleDelegate OnExecute;
		FOnGetContent OnGetMenu;
		TAttribute<bool> IsChecked;
		FOnBooleanValueChanged OnToggled;
		TAttribute<int32> Value;
		FOnInt32ValueChanged OnValueChanged;
		TOptional<int32> MinValue;
		TOptional<int32> MaxValue;
		TSharedPtr<SWidget> CustomWidget;
	};

	/** One group: controls sharing a backdrop, and optionally one enabled rule that greys the whole group. */
	struct PCGEXCOREEDITOR_API FGroup
	{
		FGroup() = default;
		explicit FGroup(ESurface InSurface);

		FGroup& Add(const FControl& InControl);
		/** Greys the whole group, backdrop included. It stays visible. */
		FGroup& EnabledWhen(const TAttribute<bool>& InIsEnabled);

		ESurface Surface = ESurface::Solid;
		TAttribute<bool> IsEnabled;
		TArray<FControl> Controls;
	};

	/** Wraps a bar in a full-viewport, click-through box that pins it bottom-centre. For
	 *  SLevelViewport::AddOverlayWidget, whose slot fills the viewport. */
	PCGEXCOREEDITOR_API TSharedRef<SWidget> DockBottomCentre(const TSharedRef<SWidget>& InBar);
}

/**
 * A row of control groups for a viewport overlay. Built once from its groups; every state it shows is a
 * bound attribute. It places nothing: the host aligns it (PCGExControlBar::DockBottomCentre, or its own
 * overlay slot).
 *
 * Nothing in it takes keyboard focus, so the viewport keeps its keys; a menu is focused when it opens,
 * which is what lets Slate dismiss it, and OnMenuClosed is where a host takes focus back.
 */
class PCGEXCOREEDITOR_API SPCGExControlBar : public SCompoundWidget
{
public:
	SLATE_BEGIN_ARGS(SPCGExControlBar)
			: _MenuPlacement(MenuPlacement_AboveAnchor)
		{
		}

		SLATE_ARGUMENT(TArray<PCGExControlBar::FGroup>, Groups)
		/** Above by default: a bar sits on the viewport's bottom edge, where a downward menu opens off-screen. */
		SLATE_ARGUMENT(EMenuPlacement, MenuPlacement)
		/** A menu opened from the bar closed. */
		SLATE_EVENT(FSimpleDelegate, OnMenuClosed)

	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs);

	/** Close every menu opened from this bar. */
	void CloseMenus();

private:
	TSharedRef<SWidget> MakeGroup(const PCGExControlBar::FGroup& InGroup);
	TSharedRef<SWidget> MakeControl(const PCGExControlBar::FControl& InControl);
	TSharedRef<SWidget> MakeStepper(const PCGExControlBar::FControl& InControl) const;
	TSharedRef<SWidget> MakeFace(const PCGExControlBar::FControl& InControl, bool bWithChevron) const;
	FReply OnMenuButtonClicked(int32 InAnchorIndex);
	void HandleMenuOpenChanged(bool bIsOpen);

	EMenuPlacement MenuPlacement = MenuPlacement_AboveAnchor;
	FSimpleDelegate OnMenuClosed;
	TArray<TSharedPtr<SMenuAnchor>> MenuAnchors;
};
