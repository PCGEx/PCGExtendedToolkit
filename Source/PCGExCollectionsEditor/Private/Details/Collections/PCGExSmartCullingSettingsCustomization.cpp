// Copyright 2026 Timothé Lapetite and contributors
// Released under the MIT license https://opensource.org/license/MIT/

#include "Details/Collections/PCGExSmartCullingSettingsCustomization.h"

#include "DetailLayoutBuilder.h"
#include "DetailWidgetRow.h"
#include "IDetailChildrenBuilder.h"
#include "PropertyHandle.h"
#include "Details/PCGExSmartCullingDetails.h"
#include "Details/Collections/SPCGExSmartCullingPreview.h"
#include "Styling/AppStyle.h"
#include "Styling/StyleColors.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Images/SImage.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Text/STextBlock.h"

namespace PCGExSmartCullingSettingsCustomization
{
	/** The struct behind InHandle; null on a mixed selection or an unreadable value. */
	const FPCGExSmartCullingSettings* ReadSettings(const TSharedRef<IPropertyHandle>& InHandle)
	{
		void* RawData = nullptr;
		return InHandle->GetValueData(RawData) == FPropertyAccess::Success ? static_cast<const FPCGExSmartCullingSettings*>(RawData) : nullptr;
	}
}

TSharedRef<IPropertyTypeCustomization> FPCGExSmartCullingSettingsCustomization::MakeInstance()
{
	return MakeShareable(new FPCGExSmartCullingSettingsCustomization());
}

void FPCGExSmartCullingSettingsCustomization::CustomizeHeader(
	TSharedRef<IPropertyHandle> PropertyHandle,
	FDetailWidgetRow& HeaderRow,
	IPropertyTypeCustomizationUtils& CustomizationUtils)
{
	// Left without content on purpose: FDetailPropertyRow::ShowOnlyChildren then lists the rows below in place of
	// this one, still enabled or not by this property's own edit condition.
}

void FPCGExSmartCullingSettingsCustomization::CustomizeChildren(
	TSharedRef<IPropertyHandle> PropertyHandle,
	IDetailChildrenBuilder& ChildBuilder,
	IPropertyTypeCustomizationUtils& CustomizationUtils)
{
	using namespace PCGExSmartCullingSettingsCustomization;

	// Read from the struct itself, so the row and Compute agree on what inverted means.
	const TAttribute<EVisibility> WarningVisibility = TAttribute<EVisibility>::CreateLambda([PropertyHandle]()
	{
		const FPCGExSmartCullingSettings* Settings = ReadSettings(PropertyHandle);
		return Settings && Settings->HasInvertedDistances() ? EVisibility::Visible : EVisibility::Collapsed;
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

	TSharedPtr<SPCGExSmartCullingPreview> Preview;

	ChildBuilder.AddCustomRow(FText::FromString(TEXT("Preview")))
	            .WholeRowContent()
	[
		SNew(SBox)
		.HeightOverride(SPCGExSmartCullingPreview::DesiredHeight)
		.Padding(0, 4)
		[
			SAssignNew(Preview, SPCGExSmartCullingPreview)
			.Settings_Lambda([PropertyHandle]() -> TOptional<FPCGExSmartCullingSettings>
			{
				const FPCGExSmartCullingSettings* Settings = ReadSettings(PropertyHandle);
				return Settings ? TOptional<FPCGExSmartCullingSettings>(*Settings) : TOptional<FPCGExSmartCullingSettings>();
			})
		]
	];

	PropertyHandle->SetOnChildPropertyValueChanged(FSimpleDelegate::CreateLambda([WeakPreview = TWeakPtr<SPCGExSmartCullingPreview>(Preview)]()
	{
		if (const TSharedPtr<SPCGExSmartCullingPreview> Pinned = WeakPreview.Pin())
		{
			Pinned->Invalidate(EInvalidateWidgetReason::Paint);
		}
	}));
}
