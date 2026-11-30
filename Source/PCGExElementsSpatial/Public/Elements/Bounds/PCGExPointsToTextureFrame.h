// Copyright 2026 Timothé Lapetite and contributors
// Released under the MIT license https://opensource.org/license/MIT/

#pragma once

#include "CoreMinimal.h"
#include "PCGExCommon.h"
#include "PCGExCoreMacros.h"
#include "PCGExCoreSettingsCache.h"
#include "Core/PCGExContext.h"
#include "Core/PCGExElement.h"
#include "Core/PCGExSettings.h"

#include "PCGExPointsToTextureFrame.generated.h"

UENUM()
enum class EPCGExTextureFrameAspect : uint8
{
	BestFit = 0 UMETA(DisplayName = "Best Fit", ToolTip="The frame is the fitted rectangle. Each side gets an element count in proportion to its length, so texels stay close to square."),
	Square  = 1 UMETA(DisplayName = "Square (1:1)", ToolTip="The short side of the fitted rectangle grows around its center to match the long one. Both sides get the same element count."),
};

namespace PCGExPointsToTextureFrame
{
	// Pins and the attribute each one holds, named after the texture generator settings they override.
	inline const FName OutputTransformLabel = TEXT("TextureTransform");
	inline const FName OutputElementsXLabel = TEXT("NumElementsX");
	inline const FName OutputElementsYLabel = TEXT("NumElementsY");
}

/**
 * Fits the smallest rectangle around the input points, in the XY plane, and outputs it as what a texture generator
 * needs to render into it: a texture transform and an element count per side, each on its own attribute set pin.
 */
UCLASS(MinimalAPI, BlueprintType, ClassGroup = (Procedural), Category="PCGEx|Misc", meta=(Keywords = "texture frame resolution transform bounds obb generator patch", PCGExNodeLibraryDoc="transform/analyze/points-to-texture-frame"))
class UPCGExPointsToTextureFrameSettings : public UPCGExSettings
{
	GENERATED_BODY()

public:
	//~Begin UPCGSettings
#if WITH_EDITOR
	PCGEX_NODE_INFOS(PointsToTextureFrame, "Points to Texture Frame", "Fit a rectangle around points and output the texture transform and element counts a texture generator needs to cover it.");

	virtual EPCGSettingsType GetType() const override
	{
		return EPCGSettingsType::Spatial;
	}

	virtual FLinearColor GetNodeTitleColor() const override
	{
		return PCGEX_NODE_COLOR_NAME(Constant);
	}
#endif

protected:
	virtual TArray<FPCGPinProperties> InputPinProperties() const override;
	virtual TArray<FPCGPinProperties> OutputPinProperties() const override;
	virtual FPCGElementPtr CreateElement() const override;
	//~End UPCGSettings

public:
	/** Point bounds the frame has to contain. The orientation of the frame is fitted on point positions alone. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta = (PCG_Overridable))
	EPCGExPointBoundsSource BoundsSource = EPCGExPointBoundsSource::ScaledBounds;

	/** World units added to each side of the fitted rectangle, along its own axes. Negative values inset. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta = (PCG_Overridable))
	FVector2D BoundsExpansion = FVector2D::ZeroVector;

	/** Shape of the frame, and how the element counts are shared between its sides. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta = (PCG_Overridable))
	EPCGExTextureFrameAspect Aspect = EPCGExTextureFrameAspect::BestFit;

	/** Element count of the frame's longest side; with Desired Texel Size, the most a side can get. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta = (PCG_Overridable, ClampMin = 1))
	int32 MaxElements = 512;

	/** Toggles Desired Texel Size. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta = (PCG_Overridable, InlineEditConditionToggle))
	bool bDesiredTexels = false;

	/**
	 * When enabled, the world size of a texel: each side gets the count it needs and the frame grows to whole texels.
	 * Texels get coarser when the long side would need more than Max Elements.
	 */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta = (PCG_Overridable, EditCondition = "bDesiredTexels", ClampMin = "0.01"))
	double DesiredTexelSize = 50;
};

class FPCGExPointsToTextureFrameElement final : public IPCGExElement
{
protected:
	PCGEX_ELEMENT_CREATE_DEFAULT_CONTEXT

	virtual bool AdvanceWork(FPCGExContext* InContext, const UPCGExSettings* InSettings) const override;
};
