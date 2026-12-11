// Copyright 2026 Timothé Lapetite and contributors
// Released under the MIT license https://opensource.org/license/MIT/

#include "Widgets/SPCGExRailPanel.h"

#include "Styling/AppStyle.h"
#include "Styling/CoreStyle.h"
#include "Styling/StyleColors.h"
#include "Widgets/Images/SImage.h"
#include "Widgets/Input/SCheckBox.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SScrollBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Text/STextBlock.h"

namespace PCGExRailPanel
{
	// Explicit: the stock Recessed/Panel greys are near-identical to the tab background, so the zoning would not read.
	constexpr FLinearColor SurfaceTint(0.008f, 0.008f, 0.008f, 1.0f);
	constexpr FLinearColor RailTint(0.045f, 0.045f, 0.045f, 1.0f);
	constexpr float CellSize = 32.0f;
}

void SPCGExRailPanel::Construct(const FArguments& InArgs)
{
	ActiveTab = InArgs._ActiveTab;
	OnTabPicked = InArgs._OnTabPicked;
	LetterSize = InArgs._LetterSize;

	ChildSlot
	[
		SNew(SBorder)
		.BorderImage(FAppStyle::Get().GetBrush("WhiteBrush"))
		.BorderBackgroundColor(PCGExRailPanel::SurfaceTint)
		.Padding(0)
		[
			SNew(SHorizontalBox)

			+ SHorizontalBox::Slot()
			.AutoWidth()
			[
				SNew(SBorder)
				.BorderImage(FAppStyle::Get().GetBrush("WhiteBrush"))
				.BorderBackgroundColor(PCGExRailPanel::RailTint)
				.Padding(0)
				[
					SAssignNew(RailArea, SBox)
				]
			]

			+ SHorizontalBox::Slot()
			.FillWidth(1.0f)
			.Padding(InArgs._ContentPadding)
			[
				SNew(SScrollBox)

				+ SScrollBox::Slot()
				[
					InArgs._Content.Widget
				]
			]
		]
	];

	SetTabs(InArgs._Tabs);
}

void SPCGExRailPanel::SetTabs(const TConstArrayView<FPCGExRailTab> InTabs)
{
	// The padding lives on the strip, not on the gutter border: an empty rail then has zero width.
	if (InTabs.IsEmpty())
	{
		RailArea->SetContent(SNullWidget::NullWidget);
		return;
	}

	const TSharedRef<SVerticalBox> Strip = SNew(SVerticalBox);

	// The stock ToggleButtonCheckbox supplies the active background; the face reads white when active.
	for (const FPCGExRailTab& Tab : InTabs)
	{
		const FName Id = Tab.Id;

		// GetOptionalIcon, not IsSet: a brush only exists when its image was on disk at registration.
		const FSlateBrush* IconBrush = Tab.Icon.GetOptionalIcon();
		const TSharedRef<SWidget> Face = IconBrush
			? StaticCastSharedRef<SWidget>(SNew(SImage).Image(IconBrush).ColorAndOpacity(this, &SPCGExRailPanel::GetTabTint, Id))
			: StaticCastSharedRef<SWidget>(SNew(STextBlock).Text(FText::FromString(Tab.Label.ToString().Left(1).ToUpper())).Font(FCoreStyle::GetDefaultFontStyle("Bold", LetterSize)).ColorAndOpacity(this, &SPCGExRailPanel::GetTabTint, Id));

		Strip->AddSlot()
		.AutoHeight()
		.Padding(0, 0, 0, 2)
		[
			SNew(SCheckBox)
			.Style(FAppStyle::Get(), "ToggleButtonCheckbox")
			.Padding(FMargin(4.0f))
			.ToolTipText(Tab.Tooltip.IsEmpty() ? Tab.Label : Tab.Tooltip)
			.IsChecked(this, &SPCGExRailPanel::GetTabState, Id)
			.OnCheckStateChanged(this, &SPCGExRailPanel::OnTabStateChanged, Id)
			[
				SNew(SBox)
				.WidthOverride(PCGExRailPanel::CellSize)
				.HeightOverride(PCGExRailPanel::CellSize)
				.HAlign(HAlign_Center)
				.VAlign(VAlign_Center)
				[
					Face
				]
			]
		];
	}

	RailArea->SetContent(
		SNew(SBox)
		.Padding(FMargin(2.0f))
		.VAlign(VAlign_Top)
		[
			Strip
		]);
}

FSlateColor SPCGExRailPanel::GetTabTint(const FName InId) const
{
	return ActiveTab.Get(NAME_None) == InId ? FStyleColors::White : FStyleColors::Foreground;
}

ECheckBoxState SPCGExRailPanel::GetTabState(const FName InId) const
{
	return ActiveTab.Get(NAME_None) == InId ? ECheckBoxState::Checked : ECheckBoxState::Unchecked;
}

void SPCGExRailPanel::OnTabStateChanged(const ECheckBoxState InState, const FName InId)
{
	if (InState == ECheckBoxState::Checked && ActiveTab.Get(NAME_None) != InId)
	{
		OnTabPicked.ExecuteIfBound(InId);
	}
}
