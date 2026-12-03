// Copyright 2026 Timothé Lapetite and contributors
// Released under the MIT license https://opensource.org/license/MIT/

#pragma once

#include "CoreMinimal.h"
#include "Details/PCGExSmartCullingDetails.h"
#include "Misc/Optional.h"
#include "Widgets/SLeafWidget.h"

/**
 * Read-only plot of FPCGExSmartCullingSettings: end cull distance (Y) against entry size (X), sampled through
 * ComputeForSize. The filled area is where an entry is drawn; markers show the base, the reference and Never Cull Above.
 */
class SPCGExSmartCullingPreview : public SLeafWidget
{
public:
	SLATE_BEGIN_ARGS(SPCGExSmartCullingPreview)
		{
		}

		/** Unset draws a placeholder (mixed selection, unreadable value). */
		SLATE_ATTRIBUTE(TOptional<FPCGExSmartCullingSettings>, Settings)
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs);

	virtual FVector2D ComputeDesiredSize(float LayoutScaleMultiplier) const override;

	virtual int32 OnPaint(
		const FPaintArgs& Args,
		const FGeometry& AllottedGeometry,
		const FSlateRect& MyCullingRect,
		FSlateWindowElementList& OutDrawElements,
		int32 LayerId,
		const FWidgetStyle& InWidgetStyle,
		bool bParentEnabled) const override;

	static constexpr float DesiredWidth = 240.0f;
	static constexpr float DesiredHeight = 120.0f;

private:
	TAttribute<TOptional<FPCGExSmartCullingSettings>> Settings;

	static constexpr int32 NumSamples = 48;
};
