// Copyright 2026 Timothé Lapetite and contributors
// Released under the MIT license https://opensource.org/license/MIT/

#pragma once

#include "CoreMinimal.h"
#include "Engine/DataAsset.h"
#include "UObject/Interface.h"

#include "PCGExSmartCullingDetails.generated.h"

class UPCGExSmartCullingProfile;

UENUM(BlueprintType)
enum class EPCGExSmartCullingSize : uint8
{
	Height         = 0 UMETA(DisplayName = "Height", ToolTip="Size of the bounds along Z."),
	Radius         = 1 UMETA(DisplayName = "Radius", ToolTip="Length of the bounds extent: the radius of the bounding sphere."),
	LargestAxis    = 2 UMETA(DisplayName = "Largest Axis", ToolTip="Largest of the bounds' X, Y and Z sizes."),
	EquivalentSize = 3 UMETA(DisplayName = "Equivalent Size", ToolTip="Cube root of the bounds' volume: the side of a cube of the same volume."),
};

/**
 * Maps the size of an entry's staged bounds to instance cull distances:
 * End = BaseDistance + (ReferenceDistance - BaseDistance) * (Size / ReferenceSize) ^ Exponent.
 */
USTRUCT(BlueprintType)
struct PCGEXCOLLECTIONS_API FPCGExSmartCullingSettings
{
	GENERATED_BODY()

	/** Which length of an entry's staged bounds stands for its size. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta=(PCG_NotOverridable))
	EPCGExSmartCullingSize SizeSource = EPCGExSmartCullingSize::Height;

	/** Size the tuning is pinned at: an entry of this size is culled at Reference Distance. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta=(PCG_Overridable, ClampMin=1, Units="cm"))
	double ReferenceSize = 2500;

	/** End cull distance of an entry of Reference Size. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta=(PCG_Overridable, ClampMin=0, Units="cm"))
	double ReferenceDistance = 150000;

	/** 1 culls every size at the same on-screen size. Above 1, small entries are culled sooner and large ones kept longer. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta=(PCG_Overridable, ClampMin=0.01, UIMax=4))
	double Exponent = 1.5;

	/** End cull distance the smallest entries tend to. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta=(PCG_Overridable, ClampMin=0, Units="cm"))
	double BaseDistance = 3000;

	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta=(PCG_Overridable, InlineEditConditionToggle))
	bool bNeverCullAbove = false;

	/** Entries of this size or more are never distance culled. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta=(PCG_Overridable, EditCondition="bNeverCullAbove", ClampMin=0, Units="cm"))
	double NeverCullAbove = 4000;

	/** Start cull distance, as a fraction of the end distance. Read by non-Nanite materials that fade per instance. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta=(PCG_Overridable, ClampMin=0, ClampMax=1))
	double StartRatio = 0.9;

	double GetSize(const FBox& InBounds) const;

	/** Base Distance is above Reference Distance: Compute then reads the reference as the base, so every size culls there. */
	bool HasInvertedDistances() const { return BaseDistance > ReferenceDistance; }

	/**
	 * Cull distances of an entry whose staged bounds are InBounds, both 0 when it is never culled. InSizeScale multiplies
	 * the size read from the bounds. False, outputs untouched, when the bounds or the settings give no usable size.
	 */
	bool Compute(const FBox& InBounds, double InSizeScale, int32& OutStartDistance, int32& OutEndDistance) const;

	/** Compute for a size already read from bounds: the one place the mapping lives. */
	bool ComputeForSize(double InSize, int32& OutStartDistance, int32& OutEndDistance) const;
};

/** Smart culling of a spawner: inline settings, or the mirror of a shared profile. The host owns the on/off toggle. */
USTRUCT(BlueprintType)
struct PCGEXCOLLECTIONS_API FPCGExSmartCullingDetails
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta=(PCG_Overridable, EditCondition="Profile == nullptr"))
	FPCGExSmartCullingSettings Settings;

	/** Shared settings. While one is set, the settings above mirror it and follow its edits. */
	// Not overridable: Settings is only re-synced on load and on edits, never at execution. Declared last: shown last.
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta=(PCG_NotOverridable))
	TObjectPtr<UPCGExSmartCullingProfile> Profile;

	/** Copies the profile's values over Settings. True when that changed them. */
	bool SyncFromProfile();

	/** Writes the distances Settings gives InBounds; leaves them untouched without a usable size. */
	void Apply(const FBox& InBounds, double InSizeScale, int32& InOutStartDistance, int32& InOutEndDistance) const;
};

/** Smart culling settings shared by any number of spawners: each mirrors the values and follows their edits. */
UCLASS(BlueprintType, DisplayName="[PCGEx] Smart Culling Profile", meta=(ToolTip = "Shared smart culling settings for staged mesh spawners."))
class PCGEXCOLLECTIONS_API UPCGExSmartCullingProfile : public UDataAsset
{
	GENERATED_BODY()

public:
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = Settings)
	FPCGExSmartCullingSettings Settings;

#if WITH_EDITOR
	virtual void PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent) override;
	virtual void PostEditUndo() override;

protected:
	/** Has every loaded IPCGExSmartCullingHost re-sync. */
	void EDITOR_NotifyHosts() const;
#endif
};

UINTERFACE(MinimalAPI, meta=(CannotImplementInterfaceInBlueprint))
class UPCGExSmartCullingHost : public UInterface
{
	GENERATED_BODY()
};

/** An object holding FPCGExSmartCullingDetails that may follow a profile. */
class PCGEXCOLLECTIONS_API IPCGExSmartCullingHost
{
	GENERATED_BODY()

#if WITH_EDITOR

public:
	/** InProfile was edited: implement with PCGExSmartCulling::EDITOR_Resync. */
	virtual void EDITOR_OnSmartCullingProfileChanged(const UPCGExSmartCullingProfile* InProfile) = 0;
#endif
};

#if WITH_EDITOR
namespace PCGExSmartCulling
{
	/**
	 * Re-syncs InDetails when it follows InProfile; when that changed its values, has InOwnerSettings (the PCG settings
	 * holding the details) react as to an edit of InMemberProperty: new settings CRC, graph refresh. Its package is not
	 * dirtied: loading re-syncs.
	 */
	// UObject, not UPCGSettings: UPCGSettings::PostEditChangeProperty is protected.
	PCGEXCOLLECTIONS_API void EDITOR_Resync(FPCGExSmartCullingDetails& InDetails, const UPCGExSmartCullingProfile* InProfile, UObject* InOwnerSettings, FProperty* InMemberProperty);
}
#endif
