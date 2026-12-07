// Copyright 2026 Timothé Lapetite and contributors
// Released under the MIT license https://opensource.org/license/MIT/

#pragma once

#include "CoreMinimal.h"

#include "PCGExSelectorRangeTypes.generated.h"

// Range vocabulary shared by the selectors that test a per-point value against an entry's range.

/** How per-entry Min/Max are sourced from CollectionProperties. */
UENUM()
enum class EPCGExRangeSourceMode : uint8
{
	TwoNumerics = 0 UMETA(DisplayName = "XX", ToolTip="Pick two numeric properties (Double/Float/Int) for Min and Max."),
	Vector2     = 1 UMETA(DisplayName = "XY", ToolTip="Pick a single Vector2D/Vector friendly property; X is Min, Y is Max."),
};

/** Inclusivity at range boundaries. */
UENUM()
enum class EPCGExRangeBoundaryMode : uint8
{
	ClosedClosed = 0 UMETA(DisplayName = "[|]", ToolTip="Both endpoints match.", ActionIcon="ClosedClosed"),
	ClosedOpen   = 1 UMETA(DisplayName = "[|<", ToolTip="Min matches, Max does not.", ActionIcon="ClosedOpen"),
	OpenClosed   = 2 UMETA(DisplayName = ">|]", ToolTip="Min does not match, Max does.", ActionIcon="OpenClosed"),
	OpenOpen     = 3 UMETA(DisplayName = ">|<", ToolTip="Neither endpoint matches.", ActionIcon="OpenOpen"),
};
