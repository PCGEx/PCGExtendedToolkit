// Copyright 2026 Timothé Lapetite and contributors
// Released under the MIT license https://opensource.org/license/MIT/

#pragma once

#include "CoreMinimal.h"
#include "Data/PCGExDataCommon.h"
#include "Details/PCGExInputShorthandsDetails.h"
#include "Details/PCGExSettingsMacros.h"
#include "Math/PCGExMath.h"
#include "Math/PCGExMathAxis.h"
#include "Metadata/PCGAttributePropertySelector.h"
#include "PCGExSubdivisionDetails.generated.h"

class UPCGSettings;
class UPCGNode;

struct FPCGExContext;

namespace PCGExData
{
	class FFacade;
}

namespace PCGExDetails
{
	template <typename T>
	class TSettingValue;
}

UENUM()
enum class EPCGExSubdivideMode : uint8
{
	Distance  = 0 UMETA(DisplayName = "Distance", ToolTip="Number of subdivisions depends on length"),
	Count     = 1 UMETA(DisplayName = "Count", ToolTip="Number of subdivisions is fixed"),
	Manhattan = 2 UMETA(DisplayName = "Manhattan", ToolTip="Manhattan subdivision, number of subdivisions depends on spatial relationship between the points; will be in the [0..2] range."),
};

namespace PCGExPaths
{
	// How many subdivision points fit in Dist for a count or distance Factor, and how far apart they sit.
	// Factors can be attribute-driven and bypass property clamps: counts are clamped into int32 range before
	// the cast (out-of-range double->int32 is UB), distance steps are floored at 1 so the count cannot explode.
	FORCEINLINE int32 ResolveSubdivisions(const double Dist, const double Factor, const bool bIsCount, double& OutStepSize)
	{
		int32 SubdivCount = 0;

		if (bIsCount)
		{
			SubdivCount = static_cast<int32>(FMath::Clamp(Factor, 0.0, static_cast<double>(MAX_int32)));
			OutStepSize = Dist / (static_cast<double>(SubdivCount) + 1.0);
		}
		else if (Factor > KINDA_SMALL_NUMBER)
		{
			const double StepDist = FMath::Max(Factor, 1.0);
			SubdivCount = static_cast<int32>(FMath::Clamp(FMath::Floor(Dist / StepDist), 0.0, static_cast<double>(MAX_int32)));
			OutStepSize = FMath::Min(Dist, StepDist);
		}
		else
		{
			OutStepSize = Dist;
		}

		return SubdivCount;
	}
}

namespace PCGExSubdivision
{
	// Distance under which a subdivision point counts as sitting on the segment end.
	inline constexpr double EndTolerance = UE_DOUBLE_KINDA_SMALL_NUMBER;

	/** Evenly spaced subdivision points of one straight segment. */
	struct FLinear
	{
		int32 Num = 0;
		double StepSize = 0;
		double StartOffset = 0;

		/** Distance from the segment start to subdivision point Index. */
		FORCEINLINE double GetOffset(const int32 Index) const
		{
			return StartOffset + Index * StepSize;
		}
	};

	// Clamped BEFORE truncating: attribute-driven amounts can be anything, and an out-of-range double -> int32 cast is undefined.
	FORCEINLINE int32 TruncateCount(const double InRawCount, const EPCGExTruncateMode InMode)
	{
		if (!FMath::IsFinite(InRawCount))
		{
			return 0;
		}
		return static_cast<int32>(PCGExMath::TruncateDbl(FMath::Clamp(InRawCount, 0.0, static_cast<double>(MAX_int32)), InMode));
	}

	/**
	 * Resolves the subdivision points of a segment of length Dist.
	 * Amount is a point count when bAmountIsCount, else a step distance; bRedistributeEvenly only applies to a distance.
	 * A fixed distance step can land its last point on or past the segment end: bEndGuard drops those points.
	 */
	FORCEINLINE FLinear ResolveLinear(const double Dist, const double Amount, const bool bAmountIsCount, const bool bRedistributeEvenly, const EPCGExTruncateMode TruncateMode, const bool bEndGuard = false)
	{
		FLinear Out;

		// Attribute-driven amounts bypass the property clamps: no subdivision for a non-finite amount or a non-positive step.
		if (!FMath::IsFinite(Amount) || (!bAmountIsCount && Amount <= 0))
		{
			return Out;
		}

		double Count = Amount;

		if (!bAmountIsCount)
		{
			Out.Num = TruncateCount(Dist / Amount, TruncateMode);

			if (!bRedistributeEvenly)
			{
				Out.StepSize = Amount;
				Out.StartOffset = Amount;

				if (bEndGuard && Out.Num > 0)
				{
					// Point k (1-based) sits at Amount * k: keep those strictly before Limit.
					const double Limit = Dist - EndTolerance;
					const double MaxNum = FMath::Max(0.0, FMath::CeilToDouble(Limit / Amount) - 1.0);
					if (MaxNum < Out.Num)
					{
						Out.Num = static_cast<int32>(MaxNum);
					}
					// The closed form can be one step off through rounding: settled on the offset the last point is placed at.
					while (Out.Num > 0 && Out.GetOffset(Out.Num - 1) >= Limit)
					{
						--Out.Num;
					}
				}

				return Out;
			}

			Count = Out.Num;
		}

		Out.Num = TruncateCount(Count, TruncateMode);
		Out.StepSize = Dist / (static_cast<double>(Out.Num) + 1.0);
		Out.StartOffset = Out.StepSize;

		return Out;
	}
}

UENUM()
enum class EPCGExManhattanMethod : uint8
{
	Simple       = 0 UMETA(DisplayName = "Simple", ToolTip="Simple Manhattan subdivision, will generate 0..2 points"),
	GridDistance = 1 UMETA(DisplayName = "Grid (Distance)", ToolTip="Grid Manhattan subdivision, will subdivide space according to a grid size."),
	GridCount    = 2 UMETA(DisplayName = "Grid (Count)", ToolTip="Grid Manhattan subdivision, will subdivide space according to a grid size."),
};

UENUM()
enum class EPCGExManhattanAlign : uint8
{
	World    = 0 UMETA(DisplayName = "World", ToolTip="Steps run along the world X, Y and Z axes."),
	Custom   = 1 UMETA(DisplayName = "Custom", ToolTip="Orient the subdivision frame with the Orient setting, taken as a constant or read per point."),
	SegmentX = 5 UMETA(DisplayName = "Segment X", ToolTip="Orient the subdivision frame from the segment direction, taken as the frame's X axis."),
	SegmentY = 6 UMETA(DisplayName = "Segment Y", ToolTip="Orient the subdivision frame from the segment direction, taken as the frame's Y axis."),
	SegmentZ = 7 UMETA(DisplayName = "Segment Z", ToolTip="Orient the subdivision frame from the segment direction, taken as the frame's Z axis."),
};

USTRUCT(BlueprintType, meta=(PCGExNodeLibraryDoc="common-settings/manhattan-details"))
struct PCGEXFOUNDATIONS_API FPCGExManhattanDetails
{
	GENERATED_BODY()

	/** How Manhattan subdivision is calculated. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta=(PCG_NotOverridable))
	EPCGExManhattanMethod Method = EPCGExManhattanMethod::Simple;

	/** Order in which axes are processed for subdivision. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta=(PCG_NotOverridable))
	EPCGExAxisOrder Order = EPCGExAxisOrder::XYZ;

	/** Grid Size -- If using count, values will be rounded down to the nearest int. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta=(PCG_Overridable, DisplayName="Grid Size", EditCondition="Method != EPCGExManhattanMethod::Simple", EditConditionHides))
	FPCGExInputShorthandNameVector GridSizeValue = FPCGExInputShorthandNameVector(FName("GridSize"), FVector(10), false);

#pragma region DEPRECATED

	UPROPERTY(meta=(DeprecatedProperty, ScriptNoExport))
	EPCGExInputValueType GridSizeInput_DEPRECATED = EPCGExInputValueType::Constant;

	UPROPERTY(meta=(DeprecatedProperty, ScriptNoExport))
	FName GridSizeAttribute_DEPRECATED = FName("GridSize");

	UPROPERTY(meta=(DeprecatedProperty, ScriptNoExport))
	FVector GridSize_DEPRECATED = FVector(10);

#pragma endregion

	/** How subdivision space is aligned. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta=(PCG_NotOverridable))
	EPCGExManhattanAlign SpaceAlign = EPCGExManhattanAlign::World;

	/** Orientation of the subdivision space. Represented as a rotator; attribute source is read as a rotator. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta=(PCG_Overridable, DisplayName="Orient", EditCondition="SpaceAlign == EPCGExManhattanAlign::Custom", EditConditionHides))
	FPCGExInputShorthandSelectorRotator OrientValue = FPCGExInputShorthandSelectorRotator(FName("@Last"), FRotator::ZeroRotator, false);

#pragma region DEPRECATED

	UPROPERTY(meta=(DeprecatedProperty, ScriptNoExport))
	EPCGExInputValueType OrientInput_DEPRECATED = EPCGExInputValueType::Constant;

	UPROPERTY(meta=(DeprecatedProperty, ScriptNoExport))
	FPCGAttributePropertyInputSelector OrientAttribute_DEPRECATED;

	UPROPERTY(meta=(DeprecatedProperty, ScriptNoExport))
	FQuat OrientConstant_DEPRECATED = FQuat::Identity;

#pragma endregion

	bool IsValid() const;
	bool Init(FPCGExContext* InContext, const TSharedPtr<PCGExData::FFacade>& InDataFacade);
	/** OutDist accumulates the staircase length walked from A to B; callers chaining segments seed it once, the rest pass 0. */
	int32 ComputeSubdivisions(const FVector& A, const FVector& B, const int32 Index, TArray<FVector>& OutSubdivisions, double& OutDist) const;

#if WITH_EDITOR
	void ApplyDeprecation();
	/** Rewires the pre-shorthand override pins; call from the embedder's PCGExApplyDeprecationBeforeUpdatePins under the same version gate as ApplyDeprecation. */
	void RenamePins(const UPCGSettings* InSettings, UPCGNode* InOutNode) const;
#endif

protected:
	bool bInitialized = false;

	int32 Comps[3] = {0, 0, 0};
	TSharedPtr<PCGExDetails::TSettingValue<FVector>> GridSizeBuffer;
	TSharedPtr<PCGExDetails::TSettingValue<FRotator>> OrientBuffer;
};
