// Copyright 2026 Timothé Lapetite and contributors
// Released under the MIT license https://opensource.org/license/MIT/

#pragma once

#include "CoreMinimal.h"
#include "PCGExCoreSettingsCache.h"
#include "Core/PCGExContext.h"
#include "Core/PCGExElement.h"
#include "Core/PCGExIsolineSampling.h"
#include "Core/PCGExSettings.h"

#include "PCGExIsolines.generated.h"

namespace PCGExIsolines
{
	inline const FName SurfaceLabel = TEXT("Surface");
	inline const FName BoundingShapeLabel = TEXT("Bounding Shape");
}

/**
 * Draws the lines along which a value read off a surface is constant: its elevation, or any attribute such as a
 * landscape layer. All levels are found in one pass over a sampled lattice; lines never wrap missing samples.
 */
UCLASS(MinimalAPI, BlueprintType, ClassGroup = (Procedural), Category="PCGEx|Sampling", meta=(PCGExNodeLibraryDoc="sampling/isolines"))
class UPCGExIsolinesSettings : public UPCGExSettings
{
	GENERATED_BODY()

public:
	//~Begin UPCGSettings
#if WITH_EDITOR
	PCGEX_NODE_INFOS(Isolines, "Isolines", "Draws the lines of constant elevation, or of any constant attribute, over surfaces such as a landscape.");

	virtual FLinearColor GetNodeTitleColor() const override
	{
		return PCGEX_NODE_COLOR_NAME(Sampling);
	}

	virtual EPCGSettingsType GetType() const override
	{
		return EPCGSettingsType::Sampler;
	}
#endif

	virtual bool IsPinUsedByNodeExecution(const UPCGPin* InPin) const override;

protected:
	virtual TArray<FPCGPinProperties> InputPinProperties() const override;
	virtual TArray<FPCGPinProperties> OutputPinProperties() const override;
	virtual FPCGElementPtr CreateElement() const override;
	//~End UPCGSettings

public:
	/** What the lines are drawn from and how they come out. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta = (PCG_Overridable, ShowOnlyInnerProperties))
	FPCGExIsolineDetails Details;

	/** Contour the whole surface, ignoring the Bounding Shape and the component bounds. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta = (PCG_Overridable))
	bool bUnbounded = false;
};

struct FPCGExIsolinesContext final : FPCGExContext
{
	friend class FPCGExIsolinesElement;

	TSharedPtr<PCGExIsolines::FConfig> Config;
	TArray<TSharedPtr<PCGExIsolines::FSurfaceJob>> Jobs;
};

class FPCGExIsolinesElement final : public IPCGExElement
{
public:
	/** Depends on the component bounds when it falls back to them. */
	virtual void GetDependenciesCrc(const FPCGGetDependenciesCrcParams& InParams, FPCGCrc& OutCrc) const override;

	/** Reads external data (landscapes): a full CRC lets unchanged results stop change propagation. */
	virtual bool ShouldComputeFullOutputDataCrc(FPCGContext* Context) const override
	{
		return true;
	}

protected:
	PCGEX_ELEMENT_CREATE_CONTEXT(Isolines)

	/** Waits on the surfaces' spatial-query preparation through DynamicDependencies, which must be set synchronously. */
	virtual bool SupportsDetachedExecute() const override
	{
		return false;
	}

	virtual bool Boot(FPCGExContext* InContext) const override;
	virtual bool AdvanceWork(FPCGExContext* InContext, const UPCGExSettings* InSettings) const override;
};
