// Copyright 2026 Timothé Lapetite and contributors
// Released under the MIT license https://opensource.org/license/MIT/

#include "Details/Collections/PCGExSelectorRuleCustomization.h"

#include "DetailLayoutBuilder.h"
#include "DetailWidgetRow.h"
#include "IDetailChildrenBuilder.h"
#include "IDetailPropertyRow.h"
#include "PropertyHandle.h"
#include "Data/PCGExDataCommon.h"
#include "Details/Collections/PCGExCollectionEditorSlateUtils.h"
#include "Details/Enums/PCGExInlineEnumCustomization.h"
#include "Selectors/PCGExSelectorRuleBased.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SNullWidget.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SWidgetSwitcher.h"
#include "Widgets/Text/STextBlock.h"

using PCGExCollectionEditorSlateUtils::MakeSmallLabel;

namespace PCGExSelectorRuleCustomization
{
	/** Visible while the rule's Type is one of Types; collapsed otherwise, and while a multi-selection disagrees on it. */
	TAttribute<EVisibility> VisibleFor(const TSharedPtr<IPropertyHandle>& TypeHandle, const TArray<EPCGExSelectorRuleType>& Types)
	{
		return TAttribute<EVisibility>::CreateLambda(
			[TypeHandle, Types]()
			{
				uint8 RawValue = 0;
				if (TypeHandle.IsValid() && TypeHandle->GetValue(RawValue) == FPropertyAccess::Success &&
					Types.Contains(static_cast<EPCGExSelectorRuleType>(RawValue)))
				{
					return EVisibility::Visible;
				}
				return EVisibility::Collapsed;
			});
	}

	/** Visible while the comparison is one of the two that read the tolerance. */
	TAttribute<EVisibility> VisibleForNearlyComparison(const TSharedPtr<IPropertyHandle>& TypeHandle, const TSharedPtr<IPropertyHandle>& ComparisonHandle)
	{
		return TAttribute<EVisibility>::CreateLambda(
			[TypeHandle, ComparisonHandle]()
			{
				uint8 RawType = 0;
				uint8 RawComparison = 0;
				if (TypeHandle.IsValid() && TypeHandle->GetValue(RawType) == FPropertyAccess::Success &&
					static_cast<EPCGExSelectorRuleType>(RawType) == EPCGExSelectorRuleType::Compare &&
					ComparisonHandle.IsValid() && ComparisonHandle->GetValue(RawComparison) == FPropertyAccess::Success)
				{
					const EPCGExComparison Comparison = static_cast<EPCGExComparison>(RawComparison);
					if (Comparison == EPCGExComparison::NearlyEqual || Comparison == EPCGExComparison::NearlyNotEqual)
					{
						return EVisibility::Visible;
					}
				}
				return EVisibility::Collapsed;
			});
	}

	FString BoundaryGlyph(const EPCGExRangeBoundaryMode Boundary)
	{
		switch (Boundary)
		{
		case EPCGExRangeBoundaryMode::ClosedClosed:
			return TEXT("[]");
		case EPCGExRangeBoundaryMode::ClosedOpen:
			return TEXT("[<");
		case EPCGExRangeBoundaryMode::OpenClosed:
			return TEXT(">]");
		case EPCGExRangeBoundaryMode::OpenOpen:
			return TEXT("><");
		default:
			return TEXT("?");
		}
	}

	/** The attribute a shorthand reads, or its constant. */
	FString ShorthandText(const FPCGExInputShorthandSelectorDouble& Shorthand)
	{
		return Shorthand.Input == EPCGExInputValueType::Attribute ? Shorthand.Attribute.ToString() : FString::SanitizeFloat(Shorthand.Constant);
	}

	/** One-line reading of a rule, operands in the order its test takes them. */
	FString MakeRuleSummary(const FPCGExSelectorRule& Rule)
	{
		const FString PropertyText = Rule.PropertyName.ToString();

		switch (Rule.Type)
		{
		case EPCGExSelectorRuleType::Compare:
		{
			const FString OperatorText = StaticEnum<EPCGExComparison>()->GetDisplayNameTextByValue(static_cast<int64>(Rule.Comparison)).ToString().TrimStartAndEnd();
			return FString::Printf(TEXT("%s %s %s"), *Rule.Attribute.ToString(), OperatorText.IsEmpty() ? TEXT("?") : *OperatorText, *PropertyText);
		}
		case EPCGExSelectorRuleType::Range:
		{
			const FString RangeText = Rule.RangeSource == EPCGExRangeSourceMode::TwoNumerics
				                      ? FString::Printf(TEXT("%s..%s"), *PropertyText, *Rule.MaxPropertyName.ToString())
				                      : PropertyText;
			return FString::Printf(TEXT("%s %s %s"), *ShorthandText(Rule.Value), *BoundaryGlyph(Rule.Boundary), *RangeText);
		}
		case EPCGExSelectorRuleType::Nearest:
		{
			FString NearestText = FString::Printf(TEXT("%s ~ %s"), *Rule.Attribute.ToString(), *PropertyText);
			if (!FMath::IsNearlyEqual(Rule.Weight, 1.0))
			{
				NearestText += FString::Printf(TEXT(" x%s"), *FString::SanitizeFloat(Rule.Weight));
			}
			return NearestText;
		}
		case EPCGExSelectorRuleType::Curve:
			return FString::Printf(TEXT("%s(%s)"), *PropertyText, *ShorthandText(Rule.Value));
		default:
			return PropertyText;
		}
	}

	/** "Prop: [PropertyName]", the name cell of the rows that read a single property. */
	TSharedRef<SWidget> MakePropertyField(const TSharedPtr<IPropertyHandle>& PropertyNameHandle)
	{
		return SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(1, 0)
			[
				MakeSmallLabel(TEXT("Prop:"))
			]
			+ SHorizontalBox::Slot().FillWidth(1).VAlign(VAlign_Center).Padding(1, 0)
			[
				PropertyNameHandle->CreatePropertyValueWidget()
			];
	}
}

TSharedRef<IPropertyTypeCustomization> FPCGExSelectorRuleCustomization::MakeInstance()
{
	return MakeShareable(new FPCGExSelectorRuleCustomization());
}

void FPCGExSelectorRuleCustomization::CustomizeHeader(
	TSharedRef<IPropertyHandle> PropertyHandle,
	FDetailWidgetRow& HeaderRow,
	IPropertyTypeCustomizationUtils& CustomizationUtils)
{
	const TSharedPtr<IPropertyHandle> TypeHandle = PropertyHandle->GetChildHandle(GET_MEMBER_NAME_CHECKED(FPCGExSelectorRule, Type));

	HeaderRow
		.NameContent()
		[
			SNew(SBox)
			.MinDesiredWidth(110)
			.VAlign(VAlign_Center)
			[
				TypeHandle->CreatePropertyValueWidget()
			]
		]
		.ValueContent()
		.MinDesiredWidth(300)
		[
			SNew(STextBlock)
			.Font(IDetailLayoutBuilder::GetDetailFont())
			.Text_Lambda(
				[PropertyHandle]()
				{
					TArray<void*> RawData;
					PropertyHandle->AccessRawData(RawData);
					if (RawData.Num() == 1 && RawData[0])
					{
						return FText::FromString(PCGExSelectorRuleCustomization::MakeRuleSummary(*static_cast<const FPCGExSelectorRule*>(RawData[0])));
					}
					return RawData.Num() > 1 ? INVTEXT("Multiple values") : FText::GetEmpty();
				})
		];
}

void FPCGExSelectorRuleCustomization::CustomizeChildren(
	TSharedRef<IPropertyHandle> PropertyHandle,
	IDetailChildrenBuilder& ChildBuilder,
	IPropertyTypeCustomizationUtils& CustomizationUtils)
{
	using namespace PCGExSelectorRuleCustomization;

	const TSharedPtr<IPropertyHandle> TypeHandle = PropertyHandle->GetChildHandle(GET_MEMBER_NAME_CHECKED(FPCGExSelectorRule, Type));
	const TSharedPtr<IPropertyHandle> RangeSourceHandle = PropertyHandle->GetChildHandle(GET_MEMBER_NAME_CHECKED(FPCGExSelectorRule, RangeSource));
	const TSharedPtr<IPropertyHandle> PropertyNameHandle = PropertyHandle->GetChildHandle(GET_MEMBER_NAME_CHECKED(FPCGExSelectorRule, PropertyName));
	const TSharedPtr<IPropertyHandle> MaxPropertyNameHandle = PropertyHandle->GetChildHandle(GET_MEMBER_NAME_CHECKED(FPCGExSelectorRule, MaxPropertyName));
	const TSharedPtr<IPropertyHandle> BoundaryHandle = PropertyHandle->GetChildHandle(GET_MEMBER_NAME_CHECKED(FPCGExSelectorRule, Boundary));
	const TSharedPtr<IPropertyHandle> ValueHandle = PropertyHandle->GetChildHandle(GET_MEMBER_NAME_CHECKED(FPCGExSelectorRule, Value));
	const TSharedPtr<IPropertyHandle> AttributeHandle = PropertyHandle->GetChildHandle(GET_MEMBER_NAME_CHECKED(FPCGExSelectorRule, Attribute));
	const TSharedPtr<IPropertyHandle> ComparisonHandle = PropertyHandle->GetChildHandle(GET_MEMBER_NAME_CHECKED(FPCGExSelectorRule, Comparison));
	const TSharedPtr<IPropertyHandle> ToleranceHandle = PropertyHandle->GetChildHandle(GET_MEMBER_NAME_CHECKED(FPCGExSelectorRule, Tolerance));
	const TSharedPtr<IPropertyHandle> WeightHandle = PropertyHandle->GetChildHandle(GET_MEMBER_NAME_CHECKED(FPCGExSelectorRule, Weight));
	const TSharedPtr<IPropertyHandle> NormalizeHandle = PropertyHandle->GetChildHandle(GET_MEMBER_NAME_CHECKED(FPCGExSelectorRule, bNormalize));

	const TArray<EPCGExSelectorRuleType> CompareOnly = {EPCGExSelectorRuleType::Compare};
	const TArray<EPCGExSelectorRuleType> NearestOnly = {EPCGExSelectorRuleType::Nearest};

	// Compare and Nearest. Built on the Attribute row so its value cell can host the selector's own
	// customized widget (text box + attribute menu), which CreatePropertyValueWidget does not give for a struct.
	{
		IDetailPropertyRow& AttributeRow = ChildBuilder.AddProperty(AttributeHandle.ToSharedRef());

		TSharedPtr<SWidget> DefaultNameWidget;
		TSharedPtr<SWidget> SelectorWidget;
		AttributeRow.GetDefaultWidgets(DefaultNameWidget, SelectorWidget);

		AttributeRow.Visibility(VisibleFor(TypeHandle, {EPCGExSelectorRuleType::Compare, EPCGExSelectorRuleType::Nearest}));
		AttributeRow.CustomWidget()
			.NameContent()
			[
				MakePropertyField(PropertyNameHandle)
			]
			.ValueContent()
			.MinDesiredWidth(300)
			[
				SNew(SHorizontalBox)

				// Compare: the comparison sits before the attribute, as the rule reads (attribute, comparison, property).
				+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(1, 0)
				[
					SNew(SBox)
					.Visibility(VisibleFor(TypeHandle, CompareOnly))
					[
						ComparisonHandle->CreatePropertyValueWidget()
					]
				]
				+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(1, 0)
				[
					SNew(SBox)
					.Visibility(VisibleFor(TypeHandle, NearestOnly))
					[
						MakeSmallLabel(TEXT("Attr:"))
					]
				]
				+ SHorizontalBox::Slot().FillWidth(1).VAlign(VAlign_Center).Padding(1, 0)
				[
					SelectorWidget.IsValid() ? SelectorWidget.ToSharedRef() : SNullWidget::NullWidget
				]
				+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(4, 0, 1, 0)
				[
					SNew(SBox)
					.Visibility(VisibleForNearlyComparison(TypeHandle, ComparisonHandle))
					[
						ToleranceHandle->CreatePropertyValueWidget()
					]
				]

				// Nearest: weight, then the Normalize toggle -- no label; the property tooltip explains it.
				+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(4, 0, 0, 0)
				[
					SNew(SBox)
					.Visibility(VisibleFor(TypeHandle, NearestOnly))
					[
						SNew(SHorizontalBox)
						+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0, 0, 1, 0)
						[
							MakeSmallLabel(TEXT("W:"))
						]
						+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(1, 0)
						[
							WeightHandle->CreatePropertyValueWidget()
						]
						+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(6, 0, 0, 0)
						[
							NormalizeHandle->CreatePropertyValueWidget()
						]
					]
				]
			];
	}

	// Range: source mode, the property names it implies, boundary.
	ChildBuilder.AddCustomRow(INVTEXT("Range"))
		.Visibility(VisibleFor(TypeHandle, {EPCGExSelectorRuleType::Range}))
		.NameContent()
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
			[
				PCGExEnumCustomization::CreateCycleButton(RangeSourceHandle, TEXT("EPCGExRangeSourceMode"))
			]
		]
		.ValueContent()
		.MinDesiredWidth(300)
		[
			SNew(SHorizontalBox)

			// SWidgetSwitcher (rather than sibling slots with toggled visibility) keeps the inactive variant from claiming FillWidth.
			+ SHorizontalBox::Slot().FillWidth(1).VAlign(VAlign_Center)
			[
				SNew(SWidgetSwitcher)
				.WidgetIndex_Lambda(
					[RangeSourceHandle]()
					{
						uint8 RawValue = 0;
						if (RangeSourceHandle.IsValid() && RangeSourceHandle->GetValue(RawValue) == FPropertyAccess::Success)
						{
							return static_cast<EPCGExRangeSourceMode>(RawValue) == EPCGExRangeSourceMode::Vector2 ? 1 : 0;
						}
						return 0;
					})

				// Slot 0 -- XX: "min:[PropertyName] max:[MaxPropertyName]"
				+ SWidgetSwitcher::Slot()
				[
					SNew(SHorizontalBox)
					+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(1, 0)
					[
						MakeSmallLabel(TEXT("min:"))
					]
					+ SHorizontalBox::Slot().FillWidth(1).VAlign(VAlign_Center).Padding(1, 0)
					[
						PropertyNameHandle->CreatePropertyValueWidget()
					]
					+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(4, 0, 1, 0)
					[
						MakeSmallLabel(TEXT("max:"))
					]
					+ SHorizontalBox::Slot().FillWidth(1).VAlign(VAlign_Center).Padding(1, 0)
					[
						MaxPropertyNameHandle->CreatePropertyValueWidget()
					]
				]

				// Slot 1 -- XY: "min:max [PropertyName]"
				+ SWidgetSwitcher::Slot()
				[
					SNew(SHorizontalBox)
					+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(1, 0)
					[
						MakeSmallLabel(TEXT("min:max"))
					]
					+ SHorizontalBox::Slot().FillWidth(1).VAlign(VAlign_Center).Padding(1, 0)
					[
						PropertyNameHandle->CreatePropertyValueWidget()
					]
				]
			]

			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(6, 0, 0, 0)
			[
				PCGExEnumCustomization::CreateCycleButton(BoundaryHandle, TEXT("EPCGExRangeBoundaryMode"))
			]
		];

	// Curve: the Float Curve property; the time it is sampled at is the Value row below.
	ChildBuilder.AddCustomRow(INVTEXT("Curve"))
		.Visibility(VisibleFor(TypeHandle, {EPCGExSelectorRuleType::Curve}))
		.NameContent()
		[
			MakePropertyField(PropertyNameHandle)
		]
		.ValueContent()
		.MinDesiredWidth(300)
		[
			MakeSmallLabel(TEXT("Float Curve, sampled at Value"))
		];

	// Range and Curve: the Value shorthand, with its registered customization untouched.
	ChildBuilder.AddProperty(ValueHandle.ToSharedRef())
		.Visibility(VisibleFor(TypeHandle, {EPCGExSelectorRuleType::Range, EPCGExSelectorRuleType::Curve}));
}
