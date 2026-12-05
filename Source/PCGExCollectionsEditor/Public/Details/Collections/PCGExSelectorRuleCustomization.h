// Copyright 2026 Timothé Lapetite and contributors
// Released under the MIT license https://opensource.org/license/MIT/

#pragma once

#include "IPropertyTypeCustomization.h"

/**
 * Compact layout for FPCGExSelectorRule.
 *
 * Header row:
 *   NameContent  : the rule Type, in place of the array index
 *   ValueContent : a one-line reading of the rule (e.g. "EdgeCount == NumSockets")
 *
 * Children: one row holding what the rule's type reads (Compare and Nearest share theirs, built around
 * the attribute selector), then the Value shorthand for Range and Curve rules.
 */
class FPCGExSelectorRuleCustomization : public IPropertyTypeCustomization
{
public:
	static TSharedRef<IPropertyTypeCustomization> MakeInstance();

	virtual void CustomizeHeader(
		TSharedRef<IPropertyHandle> PropertyHandle,
		class FDetailWidgetRow& HeaderRow,
		IPropertyTypeCustomizationUtils& CustomizationUtils) override;

	virtual void CustomizeChildren(
		TSharedRef<IPropertyHandle> PropertyHandle,
		class IDetailChildrenBuilder& ChildBuilder,
		IPropertyTypeCustomizationUtils& CustomizationUtils) override;
};
