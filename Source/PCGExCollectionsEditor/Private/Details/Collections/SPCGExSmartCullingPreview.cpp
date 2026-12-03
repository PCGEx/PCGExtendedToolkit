// Copyright 2026 Timothé Lapetite and contributors
// Released under the MIT license https://opensource.org/license/MIT/

#include "Details/Collections/SPCGExSmartCullingPreview.h"

#include "Fonts/FontMeasure.h"
#include "Framework/Application/SlateApplication.h"
#include "Rendering/DrawElements.h"
#include "Rendering/SlateRenderer.h"
#include "Styling/CoreStyle.h"

namespace PCGExSmartCullingPreviewConstants
{
	constexpr FLinearColor VisibleColor(0.1f, 0.6f, 0.2f, 0.35f);
	constexpr FLinearColor NeverCulledColor(0.1f, 0.6f, 0.2f, 0.6f);
	constexpr FLinearColor CurveColor(1.0f, 1.0f, 1.0f, 0.9f);
	constexpr FLinearColor InvertedCurveColor(1.0f, 0.8f, 0.2f, 0.95f);
	constexpr FLinearColor StartCurveColor(1.0f, 1.0f, 1.0f, 0.35f);
	constexpr FLinearColor MarkerColor(0.7f, 0.7f, 1.0f, 0.9f);
	constexpr FLinearColor AxisColor(0.5f, 0.5f, 0.5f, 0.6f);
	constexpr FLinearColor LabelColor(0.6f, 0.6f, 0.6f, 0.9f);

	constexpr double MarginLeft = 6.0;
	constexpr double MarginRight = 6.0;
	constexpr double MarginTop = 16.0;
	constexpr double MarginBottom = 16.0;

	/** Sizes plotted past the reference, as a factor of it. */
	constexpr double SizeRange = 1.5;

	/** Never Cull Above widens the plot up to this factor of the reference; past it the threshold is off the plot. */
	constexpr double MaxSizeRange = 4.0;

	FString FormatLength(const double InCentimeters)
	{
		if (InCentimeters >= 100000.0)
		{
			const double Kilometers = InCentimeters / 100000.0;
			return Kilometers < 100.0 ? FString::Printf(TEXT("%.3g km"), Kilometers) : FString::Printf(TEXT("%.0f km"), Kilometers);
		}

		if (InCentimeters >= 100.0)
		{
			return FString::Printf(TEXT("%.3g m"), InCentimeters / 100.0);
		}

		return FString::Printf(TEXT("%.0f cm"), InCentimeters);
	}
}

void SPCGExSmartCullingPreview::Construct(const FArguments& InArgs)
{
	Settings = InArgs._Settings;
}

FVector2D SPCGExSmartCullingPreview::ComputeDesiredSize(float LayoutScaleMultiplier) const
{
	return FVector2D(DesiredWidth, DesiredHeight);
}

int32 SPCGExSmartCullingPreview::OnPaint(
	const FPaintArgs& Args,
	const FGeometry& AllottedGeometry,
	const FSlateRect& MyCullingRect,
	FSlateWindowElementList& OutDrawElements,
	int32 LayerId,
	const FWidgetStyle& InWidgetStyle,
	bool bParentEnabled) const
{
	using namespace PCGExSmartCullingPreviewConstants;

	const FVector2D LocalSize = AllottedGeometry.GetLocalSize();
	const double Left = MarginLeft;
	const double Right = LocalSize.X - MarginRight;
	const double Top = MarginTop;
	const double Bottom = LocalSize.Y - MarginBottom;

	if (Right - Left < 40.0 || Bottom - Top < 20.0)
	{
		return LayerId;
	}

	const FSlateFontInfo Font = FCoreStyle::GetDefaultFontStyle("Regular", 8);
	const TSharedRef<FSlateFontMeasure> FontMeasure = FSlateApplication::Get().GetRenderer()->GetFontMeasureService();

	// AnchorX: 0 starts the text at InPosition, 1 ends it there. Kept inside the widget either way.
	auto DrawLabel = [&](const int32 InLayer, const FVector2D& InPosition, const FString& InText, const FLinearColor& InColor, const double AnchorX)
	{
		const FVector2D TextSize = FontMeasure->Measure(InText, Font);
		FVector2D Position(InPosition.X - TextSize.X * AnchorX, InPosition.Y);
		Position.X = FMath::Clamp(Position.X, 0.0, FMath::Max(0.0, LocalSize.X - TextSize.X));

		FSlateDrawElement::MakeText(
			OutDrawElements, InLayer,
			AllottedGeometry.ToPaintGeometry(TextSize, FSlateLayoutTransform(Position)),
			InText, Font, ESlateDrawEffect::None, InColor);
	};

	auto DrawLine = [&](const int32 InLayer, const FVector2D& InFrom, const FVector2D& InTo, const FLinearColor& InColor, const float InThickness)
	{
		FSlateDrawElement::MakeLines(
			OutDrawElements, InLayer, AllottedGeometry.ToPaintGeometry(),
			TArray<FVector2D>{InFrom, InTo}, ESlateDrawEffect::None, InColor, true, InThickness);
	};

	const TOptional<FPCGExSmartCullingSettings> Current = Settings.Get();
	if (!Current.IsSet() || Current->ReferenceSize <= 0)
	{
		const TCHAR* Message = Current.IsSet() ? TEXT("Reference Size must be above 0") : TEXT("Multiple values");
		DrawLabel(LayerId, FVector2D(LocalSize.X * 0.5, LocalSize.Y * 0.5 - 6.0), Message, LabelColor, 0.5);
		return LayerId + 1;
	}

	// The curve is sampled without the threshold, which only decides where it stops.
	FPCGExSmartCullingSettings Curve = Current.GetValue();
	Curve.bNeverCullAbove = false;

	const bool bNeverCull = Current->bNeverCullAbove;
	const double ReferenceSize = Current->ReferenceSize;

	double MaxSize = ReferenceSize * SizeRange;
	if (bNeverCull && Current->NeverCullAbove <= ReferenceSize * MaxSizeRange)
	{
		MaxSize = FMath::Max(MaxSize, Current->NeverCullAbove * 1.25);
	}

	const double CutSize = bNeverCull ? FMath::Clamp(Current->NeverCullAbove, 0.0, MaxSize) : MaxSize;

	TArray<double, TInlineAllocator<NumSamples + 1>> SampleSizes;
	TArray<double, TInlineAllocator<NumSamples + 1>> SampleEnds;
	TArray<double, TInlineAllocator<NumSamples + 1>> SampleStarts;
	double MaxDistance = 1.0;

	if (CutSize > 0)
	{
		for (int32 Index = 0; Index <= NumSamples; Index++)
		{
			// Size 0 has no distance: the first sample sits just past it.
			const double SampleSize = FMath::Max(CutSize * Index / NumSamples, CutSize * 1e-4);

			// A size without a distance (the mapping overflowed) ends the curve: plotting it would read as a distance of 0.
			int32 Start = 0;
			int32 End = 0;
			if (!Curve.ComputeForSize(SampleSize, Start, End))
			{
				break;
			}

			SampleSizes.Add(SampleSize);
			SampleEnds.Add(End);
			SampleStarts.Add(Start);
			MaxDistance = FMath::Max(MaxDistance, static_cast<double>(End));
		}
	}

	const bool bHasCurve = !SampleSizes.IsEmpty();
	const double LastSize = bHasCurve ? SampleSizes.Last() : 0.0;

	const double PlotDistance = MaxDistance * 1.08;
	auto ToX = [&](const double InSize) { return Left + (InSize / MaxSize) * (Right - Left); };
	auto ToY = [&](const double InDistance) { return Bottom - (InDistance / PlotDistance) * (Bottom - Top); };

	// --- Fill: where an entry is drawn ---
	{
		const FSlateRenderTransform& RenderTransform = AllottedGeometry.GetAccumulatedRenderTransform();
		constexpr FColor NoColor(0, 0, 0, 0);

		TArray<FSlateVertex> Vertices;
		TArray<SlateIndex> Indices;
		Vertices.Reserve((NumSamples + 1) * 4);
		Indices.Reserve((NumSamples + 1) * 6);

		auto EmitQuad = [&](const FVector2D& TopLeft, const FVector2D& TopRight, const double InBottom, const FLinearColor& InColor)
		{
			const FColor VertexColor = InColor.ToFColor(true);
			const SlateIndex First = static_cast<SlateIndex>(Vertices.Num());
			Vertices.Add(FSlateVertex::Make(RenderTransform, FVector2f(TopLeft), FVector2f::ZeroVector, VertexColor, NoColor));
			Vertices.Add(FSlateVertex::Make(RenderTransform, FVector2f(TopRight), FVector2f::ZeroVector, VertexColor, NoColor));
			Vertices.Add(FSlateVertex::Make(RenderTransform, FVector2f(FVector2D(TopRight.X, InBottom)), FVector2f::ZeroVector, VertexColor, NoColor));
			Vertices.Add(FSlateVertex::Make(RenderTransform, FVector2f(FVector2D(TopLeft.X, InBottom)), FVector2f::ZeroVector, VertexColor, NoColor));
			Indices.Append({First, static_cast<SlateIndex>(First + 1), static_cast<SlateIndex>(First + 2), First, static_cast<SlateIndex>(First + 2), static_cast<SlateIndex>(First + 3)});
		};

		for (int32 Index = 0; Index + 1 < SampleSizes.Num(); Index++)
		{
			EmitQuad(
				FVector2D(ToX(SampleSizes[Index]), ToY(SampleEnds[Index])),
				FVector2D(ToX(SampleSizes[Index + 1]), ToY(SampleEnds[Index + 1])),
				Bottom, VisibleColor);
		}

		if (bNeverCull && CutSize < MaxSize)
		{
			EmitQuad(FVector2D(ToX(CutSize), Top), FVector2D(Right, Top), Bottom, NeverCulledColor);
		}

		if (!Vertices.IsEmpty())
		{
			const FSlateResourceHandle ResourceHandle = FSlateApplication::Get().GetRenderer()->GetResourceHandle(*FCoreStyle::Get().GetDefaultBrush());
			FSlateDrawElement::MakeCustomVerts(OutDrawElements, LayerId, ResourceHandle, Vertices, Indices, nullptr, 0, 0);
		}
	}

	// --- Axes ---
	DrawLine(LayerId + 1, FVector2D(Left, Top), FVector2D(Left, Bottom), AxisColor, 1.0f);
	DrawLine(LayerId + 1, FVector2D(Left, Bottom), FVector2D(Right, Bottom), AxisColor, 1.0f);

	// --- Start and end curves ---
	if (bHasCurve)
	{
		TArray<FVector2D> EndPoints;
		TArray<FVector2D> StartPoints;
		EndPoints.Reserve(SampleSizes.Num());
		StartPoints.Reserve(SampleSizes.Num());
		for (int32 Index = 0; Index < SampleSizes.Num(); Index++)
		{
			const double X = ToX(SampleSizes[Index]);
			EndPoints.Emplace(X, ToY(SampleEnds[Index]));
			StartPoints.Emplace(X, ToY(SampleStarts[Index]));
		}

		FSlateDrawElement::MakeLines(
			OutDrawElements, LayerId + 2, AllottedGeometry.ToPaintGeometry(),
			StartPoints, ESlateDrawEffect::None, StartCurveColor, true, 1.0f);

		FSlateDrawElement::MakeLines(
			OutDrawElements, LayerId + 3, AllottedGeometry.ToPaintGeometry(),
			EndPoints, ESlateDrawEffect::None, Current->HasInvertedDistances() ? InvertedCurveColor : CurveColor, true, 1.5f);
	}

	// --- Never Cull Above ---
	if (bNeverCull && CutSize < MaxSize)
	{
		const double CutX = ToX(CutSize);
		DrawLine(LayerId + 4, FVector2D(CutX, Top), FVector2D(CutX, Bottom), MarkerColor, 1.0f);
		DrawLabel(LayerId + 5, FVector2D(CutX + 4.0, Top + 2.0), TEXT("never culled"), LabelColor, 0.0);
		DrawLabel(LayerId + 5, FVector2D(CutX, Bottom + 2.0), FormatLength(CutSize), MarkerColor, 0.5);
	}

	// --- Reference: its size under the axis, its distance next to the point ---
	int32 ReferenceStart = 0;
	int32 ReferenceEnd = 0;
	if (bHasCurve && ReferenceSize <= LastSize && Curve.ComputeForSize(ReferenceSize, ReferenceStart, ReferenceEnd))
	{
		const FVector2D ReferencePoint(ToX(ReferenceSize), ToY(ReferenceEnd));
		DrawLine(LayerId + 4, FVector2D(ReferencePoint.X, Bottom), ReferencePoint, MarkerColor, 1.0f);
		DrawLabel(LayerId + 5, FVector2D(ReferencePoint.X, Bottom + 2.0), FormatLength(ReferenceSize), MarkerColor, 0.5);
		DrawLabel(LayerId + 5, FVector2D(ReferencePoint.X - 4.0, ReferencePoint.Y - 14.0), FormatLength(ReferenceEnd), MarkerColor, 1.0);
	}

	// --- Ends of the curve: the base at the left, the largest plotted size at the right ---
	if (bHasCurve)
	{
		DrawLabel(LayerId + 5, FVector2D(Left + 4.0, ToY(SampleEnds[0]) - 14.0), FormatLength(SampleEnds[0]), LabelColor, 0.0);

		if (!bNeverCull || CutSize >= MaxSize)
		{
			const double LastX = ToX(LastSize);
			DrawLabel(LayerId + 5, FVector2D(LastX - 2.0, ToY(SampleEnds.Last()) - 14.0), FormatLength(SampleEnds.Last()), LabelColor, 1.0);
			DrawLabel(LayerId + 5, FVector2D(LastX, Bottom + 2.0), FormatLength(LastSize), LabelColor, 1.0);
		}
	}

	DrawLabel(LayerId + 5, FVector2D(Left, 0.0), TEXT("End cull distance by entry size"), LabelColor, 0.0);

	return LayerId + 6;
}
