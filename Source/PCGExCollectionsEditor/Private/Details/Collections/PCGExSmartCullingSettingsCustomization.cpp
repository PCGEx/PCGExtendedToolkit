// Copyright 2026 Timothé Lapetite and contributors
// Released under the MIT license https://opensource.org/license/MIT/

#include "Details/Collections/PCGExSmartCullingSettingsCustomization.h"

#include "DetailLayoutBuilder.h"
#include "DetailWidgetRow.h"
#include "IDetailChildrenBuilder.h"
#include "PropertyHandle.h"
#include "Details/PCGExSmartCullingDetails.h"
#include "Styling/AppStyle.h"
#include "Styling/StyleColors.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Images/SImage.h"
#include "Widgets/Text/STextBlock.h"

TSharedRef<IPropertyTypeCustomization> FPCGExSmartCullingSettingsCustomization::MakeInstance()
{
	return MakeShareable(new FPCGExSmartCullingSettingsCustomization());
}

void FPCGExSmartCullingSettingsCustomization::CustomizeHeader(
	TSharedRef<IPropertyHandle> PropertyHandle,
	FDetailWidgetRow& HeaderRow,
	IPropertyTypeCustomizationUtils& CustomizationUtils)
{
	HeaderRow.NameContent()
	[
		PropertyHandle->CreatePropertyNameWidget()
	];
}

void FPCGExSmartCullingSettingsCustomization::CustomizeChildren(
	TSharedRef<IPropertyHandle> PropertyHandle,
	IDetailChildrenBuilder& ChildBuilder,
	IPropertyTypeCustomizationUtils& CustomizationUtils)
{
	// Read from the struct itself, so the row and Compute agree on what inverted means. Hidden on a mixed selection.
	const TAttribute<EVisibility> WarningVisibility = TAttribute<EVisibility>::CreateLambda([PropertyHandle]()
	{
		void* RawData = nullptr;
		const bool bInverted = PropertyHandle->GetValueData(RawData) == FPropertyAccess::Success && RawData
			&& static_cast<const FPCGExSmartCullingSettings*>(RawData)->HasInvertedDistances();
		return bInverted ? EVisibility::Visible : EVisibility::Collapsed;
	});

	uint32 NumChildren = 0;
	PropertyHandle->GetNumChildren(NumChildren);

	for (uint32 ChildIndex = 0; ChildIndex < NumChildren; ChildIndex++)
	{
		const TSharedPtr<IPropertyHandle> ChildHandle = PropertyHandle->GetChildHandle(ChildIndex);
		if (!ChildHandle.IsValid() || !ChildHandle->GetProperty())
		{
			continue;
		}

		// Drawn inline by the row it gates.
		if (ChildHandle->HasMetaData(TEXT("InlineEditConditionToggle")))
		{
			continue;
		}

		ChildBuilder.AddProperty(ChildHandle.ToSharedRef());

		if (ChildHandle->GetProperty()->GetFName() != GET_MEMBER_NAME_CHECKED(FPCGExSmartCullingSettings, BaseDistance))
		{
			continue;
		}

		ChildBuilder.AddCustomRow(FText::FromString(TEXT("Base Distance")))
		            .Visibility(WarningVisibility)
		            .WholeRowContent()
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0, 2, 6, 2)
			[
				SNew(SImage)
				.Image(FAppStyle::GetBrush("Icons.WarningWithColor"))
			]
			+ SHorizontalBox::Slot().FillWidth(1).VAlign(VAlign_Center).Padding(0, 2)
			[
				SNew(STextBlock)
				.Font(IDetailLayoutBuilder::GetDetailFont())
				.ColorAndOpacity(FStyleColors::Warning)
				.AutoWrapText(true)
				.Text(FText::FromString(TEXT("Base Distance is above Reference Distance: size is ignored and every entry is culled at Base Distance.")))
			]
		];
	}
}
