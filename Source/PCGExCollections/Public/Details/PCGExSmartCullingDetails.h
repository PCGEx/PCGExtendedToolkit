// Copyright 2026 Timothé Lapetite and contributors
// Released under the MIT license https://opensource.org/license/MIT/

#pragma once

#include "CoreMinimal.h"
#include "Engine/DataAsset.h"
#include "UObject/Interface.h"
#include "Utils/PCGValueRange.h"

#include "PCGExSmartCullingDetails.generated.h"

class UPCGExSmartCullingProfile;
class FPackageReloadedEvent;
enum class EPackageReloadPhase : uint8;

UENUM(BlueprintType)
enum class EPCGExSmartCullingSize : uint8
{
	Height         = 0 UMETA(DisplayName = "Height", ToolTip="Size of the bounds along Z."),
	Radius         = 1 UMETA(DisplayName = "Radius", ToolTip="Length of the bounds extent: the radius of the bounding sphere."),
	LargestAxis    = 2 UMETA(DisplayName = "Largest Axis", ToolTip="Largest of the bounds' X, Y and Z sizes."),
	EquivalentSize = 3 UMETA(DisplayName = "Equivalent Size", ToolTip="Cube root of the bounds' volume: the side of a cube of the same volume."),
};

UENUM(BlueprintType)
enum class EPCGExSmartCullingPointScale : uint8
{
	None    = 0 UMETA(DisplayName = "None", ToolTip="The size of the staged bounds as they are, whatever the scale of the points."),
	Min     = 1 UMETA(DisplayName = "Min", ToolTip="The size of the entry's smallest point: no point is drawn further than its own size warrants."),
	Max     = 2 UMETA(DisplayName = "Max", ToolTip="The size of the entry's largest point: no point is culled sooner than its own size warrants."),
	Average = 3 UMETA(DisplayName = "Average", ToolTip="The mean size of the entry's points."),
};

/** Sizes of the points of one entry, gathered over every pick of it: its material variants spawn as separate picks. */
struct FPCGExSmartCullingPointSizes
{
	double Smallest = MAX_dbl;
	double Largest = 0;
	double Sum = 0;
	int32 Num = 0;
};

/**
 * Maps the size of an entry's staged bounds to instance cull distances:
 * End = BaseDistance + (ReferenceDistance - BaseDistance) * (Size / ReferenceSize) ^ Exponent.
 */
USTRUCT(BlueprintType, meta=(PCGExNodeLibraryDoc="staging/common-settings/smart-culling"))
struct PCGEXCOLLECTIONS_API FPCGExSmartCullingSettings
{
	GENERATED_BODY()

	/** Which length of an entry's staged bounds stands for its size. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta=(PCG_NotOverridable))
	EPCGExSmartCullingSize SizeSource = EPCGExSmartCullingSize::Height;

	/** How the scale of an entry's points weighs on its size. Still one distance per entry: its points are reduced to one size. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta=(PCG_NotOverridable))
	EPCGExSmartCullingPointScale PointScale = EPCGExSmartCullingPointScale::None;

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

	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta=(PCG_Overridable, InlineEditConditionToggle, ScriptName="never_cull_above_enabled"))
	bool bNeverCullAbove = false;

	/** Entries of this size or more are never distance culled. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta=(PCG_Overridable, EditCondition="bNeverCullAbove", ClampMin=0, Units="cm"))
	double NeverCullAbove = 4000;

	/** Start cull distance, as a fraction of the end distance. Read by non-Nanite materials that fade per instance. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta=(PCG_Overridable, ClampMin=0, ClampMax=1))
	double StartRatio = 0.9;

	/** Size of bounds whose X, Y and Z sizes are InBoundsSize, per SizeSource. */
	double GetSize(const FVector& InBoundsSize) const;

	/** Size of InBounds, unscaled. */
	double GetSize(const FBox& InBounds) const { return GetSize(InBounds.GetSize()); }

	/** Whether the points of an entry weigh on its size: callers then gather them with AddPointSizes. */
	bool UsesPointScale() const { return PointScale != EPCGExSmartCullingPointScale::None; }

	/**
	 * Adds to InOutSizes the size of each point InIndices of InTransforms: InBounds scaled per axis by the point's scale.
	 * Points without a usable size (a zero scale) are left out.
	 */
	void AddPointSizes(const FBox& InBounds, const TConstPCGValueRange<FTransform>& InTransforms, TConstArrayView<int32> InIndices, FPCGExSmartCullingPointSizes& InOutSizes) const;

	/** Size of an entry: InPointSizes reduced per PointScale, or InBounds' own size when PointScale is None or no point was gathered. */
	double GetSize(const FBox& InBounds, const FPCGExSmartCullingPointSizes* InPointSizes) const;

	/** Base Distance is above Reference Distance: ComputeForSize then reads the reference as the base, so every size culls there. */
	bool HasInvertedDistances() const { return BaseDistance > ReferenceDistance; }

	/**
	 * Cull distances of an entry whose staged bounds are InBounds, both 0 when it is never culled. False, outputs
	 * untouched, when the bounds or the settings give no usable size.
	 */
	bool Compute(const FBox& InBounds, int32& OutStartDistance, int32& OutEndDistance) const;

	/** Compute, with the size read through GetSize(InBounds, InPointSizes). */
	bool Compute(const FBox& InBounds, const FPCGExSmartCullingPointSizes* InPointSizes, int32& OutStartDistance, int32& OutEndDistance) const;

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
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta=(PCG_NotOverridable))
	TObjectPtr<UPCGExSmartCullingProfile> Profile;
	// Profile is not overridable: Settings is only re-synced on load and on edits, never at execution. Declared last: shown last.

	/** Copies the profile's values over Settings. True when that changed them. */
	bool SyncFromProfile();

	/**
	 * Writes the distances Settings gives an entry of staged bounds InBounds; leaves them untouched without a usable size.
	 * InPointSizes: what Settings.AddPointSizes gathered over every pick of the entry, so all its components cull alike.
	 */
	void Apply(const FBox& InBounds, const FPCGExSmartCullingPointSizes* InPointSizes, int32& InOutStartDistance, int32& InOutEndDistance) const;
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

	/** Has every loaded IPCGExSmartCullingHost re-sync. */
	void EDITOR_NotifyHosts() const;

	/** FCoreUObjectDelegates::OnPackageReloaded handler: hosts of a reloaded profile re-sync from its new values. */
	static void EDITOR_OnPackageReloaded(EPackageReloadPhase InPhase, FPackageReloadedEvent* InEvent);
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
