// Copyright 2026 Timothé Lapetite and contributors
// Released under the MIT license https://opensource.org/license/MIT/

#include "Widgets/SPCGExControlBar.h"

#include "Brushes/SlateRoundedBoxBrush.h"
#include "Styling/AppStyle.h"
#include "Styling/SlateTypes.h"
#include "Widgets/Images/SImage.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SCheckBox.h"
#include "Widgets/Input/SMenuAnchor.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Text/STextBlock.h"

#pragma region Style

namespace PCGExControlBarStyle
{
	constexpr float ControlHeight = 30.0f;
	constexpr float ControlRadius = 5.0f;
	constexpr float ControlGap = 4.0f;
	constexpr float ContentPaddingX = 12.0f;
	constexpr float FaceGap = 6.0f;
	constexpr float ChevronSize = 12.0f;
	constexpr float StepButtonWidth = 26.0f;
	constexpr float StepGlyphSize = 12.0f;
	constexpr float StepValueMinWidth = 22.0f;
	constexpr float LabelPaddingX = 6.0f;
	constexpr float GroupPadding = 7.0f;
	constexpr float GroupGap = 8.0f;
	constexpr float OutlineWidth = 1.0f;

	FLinearColor Srgb(const uint8 R, const uint8 G, const uint8 B, const float A = 1.0f)
	{
		FLinearColor Color = FLinearColor::FromSRGBColor(FColor(R, G, B));
		Color.A = A;
		return Color;
	}

	// Explicit colours, not FStyleColors: the bar sits on arbitrary viewport content, never on a themed panel.
	struct FStyles
	{
		FStyles()
			// Radius = control radius + padding, so a group's corners stay concentric with its controls'.
			: SolidGroup(Srgb(0x27, 0x27, 0x2a), ControlRadius + GroupPadding)
			  , SoftGroup(Srgb(0x27, 0x27, 0x2a, 0.55f), ControlRadius + GroupPadding)
			  , Readout(Srgb(0xe8, 0xe8, 0xe8))
			  , Caption(Srgb(0x9a, 0x9a, 0xa0))
		{
			const FLinearColor Text = Readout.GetSpecifiedColor();

			Action.SetNormal(FSlateRoundedBoxBrush(Srgb(0x3b, 0x3b, 0x40), ControlRadius));
			Action.SetHovered(FSlateRoundedBoxBrush(Srgb(0x4b, 0x4b, 0x52), ControlRadius));
			Action.SetPressed(FSlateRoundedBoxBrush(Srgb(0x5a, 0x5a, 0x62), ControlRadius));
			// A drawn Disabled brush is what stops SButton from running the disabled effect over the fill.
			Action.SetDisabled(FSlateRoundedBoxBrush(Srgb(0x2e, 0x2e, 0x31), ControlRadius));
			Action.SetNormalForeground(Text);
			Action.SetHoveredForeground(FLinearColor::White);
			Action.SetPressedForeground(FLinearColor::White);
			// Lighter than it reads: disabled content also draws with Slate's disabled effect (alpha x 0.45).
			Action.SetDisabledForeground(Srgb(0xb8, 0xb8, 0xbe));
			// The face is centred by the enclosing SBox, which a style padding would offset.
			Action.SetNormalPadding(FMargin(0.0f));
			Action.SetPressedPadding(FMargin(0.0f));

			const FLinearColor Clear = FLinearColor::Transparent;
			const FLinearColor Outline = Srgb(0x55, 0x55, 0x5c);
			const FLinearColor OutlineHover = Srgb(0x6a, 0x6a, 0x72);
			const FLinearColor HoverFill = Srgb(0x34, 0x34, 0x3a);
			const FLinearColor Accent = Srgb(0x2b, 0x8c, 0xf0);
			const FLinearColor CheckedText = Srgb(0xcf, 0xe5, 0xff);

			Toggle.SetCheckBoxType(ESlateCheckBoxType::ToggleButton);
			Toggle.SetUncheckedImage(FSlateRoundedBoxBrush(Clear, ControlRadius, Outline, OutlineWidth));
			Toggle.SetUncheckedHoveredImage(FSlateRoundedBoxBrush(HoverFill, ControlRadius, OutlineHover, OutlineWidth));
			Toggle.SetUncheckedPressedImage(FSlateRoundedBoxBrush(HoverFill, ControlRadius, OutlineHover, OutlineWidth));
			Toggle.SetCheckedImage(FSlateRoundedBoxBrush(Accent.CopyWithNewOpacity(0.22f), ControlRadius, Accent, OutlineWidth));
			Toggle.SetCheckedHoveredImage(FSlateRoundedBoxBrush(Accent.CopyWithNewOpacity(0.34f), ControlRadius, Accent, OutlineWidth));
			Toggle.SetCheckedPressedImage(FSlateRoundedBoxBrush(Accent.CopyWithNewOpacity(0.34f), ControlRadius, Accent, OutlineWidth));
			Toggle.SetForegroundColor(Srgb(0xc4, 0xc4, 0xc8));
			Toggle.SetHoveredForegroundColor(Text);
			Toggle.SetPressedForegroundColor(Text);
			Toggle.SetCheckedForegroundColor(CheckedText);
			Toggle.SetCheckedHoveredForegroundColor(FLinearColor::White);
			Toggle.SetCheckedPressedForegroundColor(FLinearColor::White);
			Toggle.SetPadding(FMargin(ContentPaddingX, 0.0f));
		}

		FSlateRoundedBoxBrush SolidGroup;
		FSlateRoundedBoxBrush SoftGroup;
		/** Text that sits on a group's backdrop, outside any button: a value, and the words that only name things. */
		FSlateColor Readout;
		FSlateColor Caption;
		// Held here because SButton and SCheckBox keep their style by pointer.
		FButtonStyle Action;
		FCheckBoxStyle Toggle;
	};

	const FStyles& Get()
	{
		static const FStyles Styles;
		return Styles;
	}

	const FSlateBrush* GroupBrush(const PCGExControlBar::ESurface InSurface)
	{
		switch (InSurface)
		{
		case PCGExControlBar::ESurface::Solid: return &Get().SolidGroup;
		case PCGExControlBar::ESurface::Soft: return &Get().SoftGroup;
		default:
			checkNoEntry();
			return &Get().SolidGroup;
		}
	}
}

#pragma endregion

#pragma region PCGExControlBar

namespace PCGExControlBar
{
	FControl FControl::Action(const TAttribute<FText>& InLabel, const TAttribute<FText>& InTooltip, const FSimpleDelegate& InOnExecute)
	{
		FControl Control;
		Control.Kind = EControlKind::Action;
		Control.Text = InLabel;
		Control.Tooltip = InTooltip;
		Control.OnExecute = InOnExecute;
		return Control;
	}

	FControl FControl::Menu(const TAttribute<FText>& InLabel, const TAttribute<FText>& InTooltip, const FOnGetContent& InOnGetMenu)
	{
		FControl Control;
		Control.Kind = EControlKind::Menu;
		Control.Text = InLabel;
		Control.Tooltip = InTooltip;
		Control.OnGetMenu = InOnGetMenu;
		return Control;
	}

	FControl FControl::Toggle(const TAttribute<FText>& InLabel, const TAttribute<FText>& InTooltip, const TAttribute<bool>& InIsChecked, const FOnBooleanValueChanged& InOnToggled)
	{
		FControl Control;
		Control.Kind = EControlKind::Toggle;
		Control.Text = InLabel;
		Control.Tooltip = InTooltip;
		Control.IsChecked = InIsChecked;
		Control.OnToggled = InOnToggled;
		return Control;
	}

	FControl FControl::Stepper(const TAttribute<FText>& InLabel, const TAttribute<FText>& InTooltip, const TAttribute<int32>& InValue, const FOnInt32ValueChanged& InOnValueChanged)
	{
		FControl Control;
		Control.Kind = EControlKind::Stepper;
		Control.Text = InLabel;
		Control.Tooltip = InTooltip;
		Control.Value = InValue;
		Control.OnValueChanged = InOnValueChanged;
		return Control;
	}

	FControl FControl::Label(const TAttribute<FText>& InText)
	{
		FControl Control;
		Control.Kind = EControlKind::Label;
		Control.Text = InText;
		return Control;
	}

	FControl FControl::Custom(const TSharedRef<SWidget>& InWidget)
	{
		FControl Control;
		Control.Kind = EControlKind::Custom;
		Control.CustomWidget = InWidget;
		return Control;
	}

	FControl& FControl::WithIcon(const FSlateBrush* InIcon)
	{
		Icon = InIcon;
		return *this;
	}

	FControl& FControl::AsDanger()
	{
		bDanger = true;
		return *this;
	}

	FControl& FControl::WithRange(const TOptional<int32>& InMin, const TOptional<int32>& InMax)
	{
		MinValue = InMin;
		MaxValue = InMax;
		return *this;
	}

	FControl& FControl::EnabledWhen(const TAttribute<bool>& InIsEnabled)
	{
		IsEnabled = InIsEnabled;
		return *this;
	}

	FGroup::FGroup(const ESurface InSurface)
		: Surface(InSurface)
	{
	}

	FGroup& FGroup::Add(const FControl& InControl)
	{
		Controls.Add(InControl);
		return *this;
	}

	FGroup& FGroup::EnabledWhen(const TAttribute<bool>& InIsEnabled)
	{
		IsEnabled = InIsEnabled;
		return *this;
	}

	TSharedRef<SWidget> DockBottomCentre(const TSharedRef<SWidget>& InBar)
	{
		return SNew(SBox)
			// The box spans the viewport: hit-testable, it would swallow every viewport mouse event.
			.Visibility(EVisibility::SelfHitTestInvisible)
			.HAlign(HAlign_Center)
			.VAlign(VAlign_Bottom)
			.Padding(FMargin(0.0f, 0.0f, 0.0f, ViewportDockMargin))
			[
				InBar
			];
	}
}

#pragma endregion

#pragma region SPCGExControlBar

void SPCGExControlBar::Construct(const FArguments& InArgs)
{
	MenuPlacement = InArgs._MenuPlacement;
	OnMenuClosed = InArgs._OnMenuClosed;

	const TSharedRef<SHorizontalBox> Row = SNew(SHorizontalBox);
	for (const PCGExControlBar::FGroup& Group : InArgs._Groups)
	{
		if (Group.Controls.IsEmpty())
		{
			continue;
		}

		const float LeadingGap = Row->NumSlots() == 0 ? 0.0f : PCGExControlBarStyle::GroupGap;
		Row->AddSlot()
		   .AutoWidth()
		   .VAlign(VAlign_Bottom)
		   .Padding(LeadingGap, 0.0f, 0.0f, 0.0f)
		[
			MakeGroup(Group)
		];
	}

	ChildSlot
	[
		Row
	];
}

void SPCGExControlBar::CloseMenus()
{
	for (const TSharedPtr<SMenuAnchor>& Anchor : MenuAnchors)
	{
		if (Anchor.IsValid() && Anchor->IsOpen())
		{
			Anchor->SetIsOpen(false);
		}
	}
}

TSharedRef<SWidget> SPCGExControlBar::MakeGroup(const PCGExControlBar::FGroup& InGroup)
{
	const TSharedRef<SHorizontalBox> Row = SNew(SHorizontalBox);
	for (const PCGExControlBar::FControl& Control : InGroup.Controls)
	{
		const float LeadingGap = Row->NumSlots() == 0 ? 0.0f : PCGExControlBarStyle::ControlGap;
		Row->AddSlot()
		   .AutoWidth()
		   .VAlign(VAlign_Center)
		   .Padding(LeadingGap, 0.0f, 0.0f, 0.0f)
		[
			MakeControl(Control)
		];
	}

	const TSharedRef<SBorder> Backdrop =
		SNew(SBorder)
		.BorderImage(PCGExControlBarStyle::GroupBrush(InGroup.Surface))
		.Padding(PCGExControlBarStyle::GroupPadding)
		[
			Row
		];

	if (InGroup.IsEnabled.IsSet())
	{
		Backdrop->SetEnabled(InGroup.IsEnabled);
	}
	return Backdrop;
}

TSharedRef<SWidget> SPCGExControlBar::MakeControl(const PCGExControlBar::FControl& InControl)
{
	const PCGExControlBarStyle::FStyles& Styles = PCGExControlBarStyle::Get();
	const FMargin ContentPadding(PCGExControlBarStyle::ContentPaddingX, 0.0f);
	// UseStyle leaves the hover and pressed foregrounds to the style; a danger control keeps its tint through both.
	const FSlateColor Foreground = InControl.bDanger ? FSlateColor(PCGExControlBar::DangerTint) : FSlateColor::UseStyle();

	TSharedPtr<SWidget> Control;
	TSharedPtr<SWidget> Sized;

	switch (InControl.Kind)
	{
	case PCGExControlBar::EControlKind::Action:
		{
			const FSimpleDelegate OnExecute = InControl.OnExecute;
			Control = SNew(SButton)
				.ButtonStyle(&Styles.Action)
				.ContentPadding(ContentPadding)
				.VAlign(VAlign_Center)
				.IsFocusable(false)
				.ForegroundColor(Foreground)
				.ToolTipText(InControl.Tooltip)
				.OnClicked_Lambda([OnExecute]()
				{
					OnExecute.ExecuteIfBound();
					return FReply::Handled();
				})
				[
					MakeFace(InControl, /*bWithChevron*/ false)
				];
			Sized = Control;
			break;
		}

	case PCGExControlBar::EControlKind::Menu:
		{
			const int32 AnchorIndex = MenuAnchors.AddDefaulted();
			Control = SNew(SButton)
				.ButtonStyle(&Styles.Action)
				.ContentPadding(ContentPadding)
				.VAlign(VAlign_Center)
				.IsFocusable(false)
				// As SComboButton does: the press that dismisses an open menu must be the click that decides not to reopen it.
				.ClickMethod(EButtonClickMethod::MouseDown)
				.ForegroundColor(Foreground)
				.ToolTipText(InControl.Tooltip)
				.OnClicked(this, &SPCGExControlBar::OnMenuButtonClicked, AnchorIndex)
				[
					MakeFace(InControl, /*bWithChevron*/ true)
				];

			Sized = SAssignNew(MenuAnchors[AnchorIndex], SMenuAnchor)
				.Placement(MenuPlacement)
				// Explicit: a menu living in the viewport's own window never sees a click outside it.
				.Method(EPopupMethod::CreateNewWindow)
				.OnGetMenuContent(InControl.OnGetMenu)
				.OnMenuOpenChanged(this, &SPCGExControlBar::HandleMenuOpenChanged)
				[
					Control.ToSharedRef()
				];
			break;
		}

	case PCGExControlBar::EControlKind::Toggle:
		{
			const TAttribute<bool> IsChecked = InControl.IsChecked;
			const FOnBooleanValueChanged OnToggled = InControl.OnToggled;
			Control = SNew(SCheckBox)
				.Style(&Styles.Toggle)
				.IsFocusable(false)
				.ToolTipText(InControl.Tooltip)
				.IsChecked_Lambda([IsChecked]()
				{
					return IsChecked.Get(false) ? ECheckBoxState::Checked : ECheckBoxState::Unchecked;
				})
				.OnCheckStateChanged_Lambda([OnToggled](const ECheckBoxState InState)
				{
					OnToggled.ExecuteIfBound(InState == ECheckBoxState::Checked);
				})
				[
					MakeFace(InControl, /*bWithChevron*/ false)
				];
			Sized = Control;
			break;
		}

	case PCGExControlBar::EControlKind::Stepper:
		{
			Control = MakeStepper(InControl);
			Control->SetToolTipText(InControl.Tooltip);
			Sized = Control;
			break;
		}

	case PCGExControlBar::EControlKind::Label:
		{
			Control = SNew(SBox)
				.VAlign(VAlign_Center)
				.Padding(FMargin(PCGExControlBarStyle::LabelPaddingX, 0.0f))
				.ToolTipText(InControl.Tooltip)
				[
					SNew(STextBlock)
					.Text(InControl.Text)
					.ColorAndOpacity(Styles.Caption)
				];
			Sized = Control;
			break;
		}

	case PCGExControlBar::EControlKind::Custom:
		{
			Control = InControl.CustomWidget;
			if (!Control.IsValid())
			{
				return SNullWidget::NullWidget;
			}
			if (InControl.IsEnabled.IsSet())
			{
				Control->SetEnabled(InControl.IsEnabled);
			}
			// Not height-locked: a custom widget sizes itself.
			return Control.ToSharedRef();
		}

	default:
		checkNoEntry();
		return SNullWidget::NullWidget;
	}

	if (InControl.IsEnabled.IsSet())
	{
		Control->SetEnabled(InControl.IsEnabled);
	}

	return SNew(SBox)
		.HeightOverride(PCGExControlBarStyle::ControlHeight)
		[
			Sized.ToSharedRef()
		];
}

TSharedRef<SWidget> SPCGExControlBar::MakeFace(const PCGExControlBar::FControl& InControl, const bool bWithChevron) const
{
	// Every part follows the control's foreground, which is where the hover, checked, danger and disabled colours arrive.
	const TSharedRef<SHorizontalBox> Face = SNew(SHorizontalBox);
	// A bound text counts as words even while it answers empty: the face is laid out once.
	const bool bHasText = InControl.Text.IsBound() || !InControl.Text.Get(FText::GetEmpty()).IsEmpty();

	if (InControl.Icon)
	{
		Face->AddSlot()
		    .AutoWidth()
		    .VAlign(VAlign_Center)
		    .Padding(0.0f, 0.0f, bHasText ? PCGExControlBarStyle::FaceGap : 0.0f, 0.0f)
		[
			SNew(SImage)
			.Image(InControl.Icon)
			.ColorAndOpacity(FSlateColor::UseForeground())
		];
	}

	if (bHasText)
	{
		Face->AddSlot()
		    .AutoWidth()
		    .VAlign(VAlign_Center)
		[
			SNew(STextBlock)
			.Text(InControl.Text)
			.ColorAndOpacity(FSlateColor::UseForeground())
		];
	}

	if (bWithChevron)
	{
		// Points where the menu opens.
		const bool bOpensUpward = MenuPlacement == MenuPlacement_AboveAnchor || MenuPlacement == MenuPlacement_AboveRightAnchor;
		Face->AddSlot()
		    .AutoWidth()
		    .VAlign(VAlign_Center)
		    .Padding(PCGExControlBarStyle::FaceGap, 0.0f, 0.0f, 0.0f)
		[
			SNew(SImage)
			.Image(FAppStyle::Get().GetBrush(bOpensUpward ? "Icons.ChevronUp" : "Icons.ChevronDown"))
			.DesiredSizeOverride(FVector2D(PCGExControlBarStyle::ChevronSize))
			.ColorAndOpacity(FSlateColor::UseForeground())
		];
	}

	return Face;
}

TSharedRef<SWidget> SPCGExControlBar::MakeStepper(const PCGExControlBar::FControl& InControl) const
{
	const PCGExControlBarStyle::FStyles& Styles = PCGExControlBarStyle::Get();

	const TAttribute<int32> Value = InControl.Value;
	const FOnInt32ValueChanged OnValueChanged = InControl.OnValueChanged;
	const TOptional<int32> Min = InControl.MinValue;
	const TOptional<int32> Max = InControl.MaxValue;

	auto MakeStep = [&Styles, Value, OnValueChanged, Min, Max](const int32 InDelta, const FName InGlyph) -> TSharedRef<SWidget>
	{
		const TSharedRef<SButton> Button =
			SNew(SButton)
			.ButtonStyle(&Styles.Action)
			.ContentPadding(FMargin(0.0f))
			.HAlign(HAlign_Center)
			.VAlign(VAlign_Center)
			.IsFocusable(false)
			.OnClicked_Lambda([Value, OnValueChanged, Min, Max, InDelta]()
			{
				// 64-bit, so a step at either end of int32 clamps instead of wrapping.
				const int32 Current = Value.Get(0);
				const int64 Wanted = static_cast<int64>(Current) + InDelta;
				const int64 Lowest = Min.IsSet() ? Min.GetValue() : MIN_int32;
				const int64 Highest = Max.IsSet() ? Max.GetValue() : MAX_int32;
				const int32 Next = static_cast<int32>(FMath::Clamp(Wanted, Lowest, FMath::Max(Lowest, Highest)));
				if (Next != Current)
				{
					OnValueChanged.ExecuteIfBound(Next);
				}
				return FReply::Handled();
			})
			[
				SNew(SImage)
				.Image(FAppStyle::Get().GetBrush(InGlyph))
				.DesiredSizeOverride(FVector2D(PCGExControlBarStyle::StepGlyphSize))
				.ColorAndOpacity(FSlateColor::UseForeground())
			];

		// Only the side that has an end is bound: the other is always available.
		const TOptional<int32>& End = InDelta < 0 ? Min : Max;
		if (End.IsSet())
		{
			const int32 EndValue = End.GetValue();
			Button->SetEnabled(TAttribute<bool>::CreateLambda([Value, EndValue, InDelta]()
			{
				return InDelta < 0 ? Value.Get(0) > EndValue : Value.Get(0) < EndValue;
			}));
		}

		return SNew(SBox)
			.WidthOverride(PCGExControlBarStyle::StepButtonWidth)
			[
				Button
			];
	};

	// The value's text is rebuilt when the value moves, not on every poll of the text block.
	struct FReadout
	{
		int32 Value = MIN_int32;
		FText Text;
	};
	const TSharedRef<FReadout> Shown = MakeShared<FReadout>();
	Shown->Text = FText::AsNumber(Shown->Value, &FNumberFormattingOptions::DefaultNoGrouping());

	const TSharedRef<SHorizontalBox> Row = SNew(SHorizontalBox);

	if (InControl.Text.IsBound() || !InControl.Text.Get(FText::GetEmpty()).IsEmpty())
	{
		Row->AddSlot()
		   .AutoWidth()
		   .VAlign(VAlign_Center)
		   .Padding(PCGExControlBarStyle::LabelPaddingX, 0.0f, PCGExControlBarStyle::LabelPaddingX, 0.0f)
		[
			SNew(STextBlock)
			.Text(InControl.Text)
			.ColorAndOpacity(Styles.Caption)
		];
	}

	Row->AddSlot()
	   .AutoWidth()
	[
		MakeStep(-1, FName("Icons.Minus"))
	];

	Row->AddSlot()
	   .AutoWidth()
	   .VAlign(VAlign_Center)
	   .Padding(PCGExControlBarStyle::ControlGap, 0.0f)
	[
		// A floor on the width, so the buttons do not shift under the cursor as the digits change.
		SNew(SBox)
		.MinDesiredWidth(PCGExControlBarStyle::StepValueMinWidth)
		.HAlign(HAlign_Center)
		[
			SNew(STextBlock)
			.ColorAndOpacity(Styles.Readout)
			.Text_Lambda([Value, Shown]()
			{
				const int32 Current = Value.Get(0);
				if (Shown->Value != Current)
				{
					Shown->Value = Current;
					Shown->Text = FText::AsNumber(Current, &FNumberFormattingOptions::DefaultNoGrouping());
				}
				return Shown->Text;
			})
		]
	];

	Row->AddSlot()
	   .AutoWidth()
	[
		MakeStep(1, FName("Icons.Plus"))
	];

	return Row;
}

FReply SPCGExControlBar::OnMenuButtonClicked(const int32 InAnchorIndex)
{
	if (MenuAnchors.IsValidIndex(InAnchorIndex) && MenuAnchors[InAnchorIndex].IsValid())
	{
		// Focuses the menu content (SetIsOpen's default): Slate only dismisses a menu that held focus.
		SMenuAnchor& Anchor = *MenuAnchors[InAnchorIndex];
		Anchor.SetIsOpen(Anchor.ShouldOpenDueToClick());
	}
	return FReply::Handled();
}

void SPCGExControlBar::HandleMenuOpenChanged(const bool bIsOpen)
{
	if (!bIsOpen)
	{
		OnMenuClosed.ExecuteIfBound();
	}
}

#pragma endregion
