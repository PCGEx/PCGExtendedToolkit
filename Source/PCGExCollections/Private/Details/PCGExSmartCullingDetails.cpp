// Copyright 2026 Timothé Lapetite and contributors
// Released under the MIT license https://opensource.org/license/MIT/

#include "Details/PCGExSmartCullingDetails.h"

#include "UObject/Class.h"
#include "UObject/PackageReload.h"
#include "UObject/UObjectHash.h"
#include "UObject/UObjectIterator.h"
#include "UObject/UnrealType.h"
#include "UObject/WeakObjectPtr.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(PCGExSmartCullingDetails)

#pragma region FPCGExSmartCullingSettings

double FPCGExSmartCullingSettings::GetSize(const FVector& InBoundsSize) const
{
	switch (SizeSource)
	{
	case EPCGExSmartCullingSize::Height:
		return InBoundsSize.Z;
	case EPCGExSmartCullingSize::Radius:
		return InBoundsSize.Size() * 0.5;
	case EPCGExSmartCullingSize::LargestAxis:
		return InBoundsSize.GetMax();
	case EPCGExSmartCullingSize::EquivalentSize:
		return FMath::Pow(FMath::Max(InBoundsSize.X * InBoundsSize.Y * InBoundsSize.Z, 0.0), 1.0 / 3.0);
	default:
		ensureMsgf(false, TEXT("Unhandled EPCGExSmartCullingSize"));
		return 0;
	}
}

void FPCGExSmartCullingSettings::AddPointSizes(const FBox& InBounds, const TConstPCGValueRange<FTransform>& InTransforms, const TConstArrayView<int32> InIndices, FPCGExSmartCullingPointSizes& InOutSizes) const
{
	const FVector BoundsSize = InBounds.GetSize();

	// Per point, not per scale: with a non-uniform scale the point with the largest scale need not be the largest one.
	for (const int32 Index : InIndices)
	{
		const double PointSize = GetSize(BoundsSize * InTransforms[Index].GetScale3D().GetAbs());

		// A point scaled to nothing is not drawn: it must not drag the entry's size down to an unusable 0.
		if (!(PointSize > 0) || !FMath::IsFinite(PointSize))
		{
			continue;
		}

		InOutSizes.Smallest = FMath::Min(InOutSizes.Smallest, PointSize);
		InOutSizes.Largest = FMath::Max(InOutSizes.Largest, PointSize);
		InOutSizes.Sum += PointSize;
		InOutSizes.Num++;
	}
}

double FPCGExSmartCullingSettings::GetSize(const FBox& InBounds, const FPCGExSmartCullingPointSizes* InPointSizes) const
{
	if (!InPointSizes || InPointSizes->Num == 0)
	{
		return GetSize(InBounds);
	}

	switch (PointScale)
	{
	case EPCGExSmartCullingPointScale::None:
		return GetSize(InBounds);
	case EPCGExSmartCullingPointScale::Min:
		return InPointSizes->Smallest;
	case EPCGExSmartCullingPointScale::Max:
		return InPointSizes->Largest;
	case EPCGExSmartCullingPointScale::Average:
		return InPointSizes->Sum / InPointSizes->Num;
	default:
		ensureMsgf(false, TEXT("Unhandled EPCGExSmartCullingPointScale"));
		return GetSize(InBounds);
	}
}

bool FPCGExSmartCullingSettings::Compute(const FBox& InBounds, int32& OutStartDistance, int32& OutEndDistance) const
{
	return Compute(InBounds, nullptr, OutStartDistance, OutEndDistance);
}

bool FPCGExSmartCullingSettings::Compute(const FBox& InBounds, const FPCGExSmartCullingPointSizes* InPointSizes, int32& OutStartDistance, int32& OutEndDistance) const
{
	return InBounds.IsValid && ComputeForSize(GetSize(InBounds, InPointSizes), OutStartDistance, OutEndDistance);
}

bool FPCGExSmartCullingSettings::ComputeForSize(const double InSize, int32& OutStartDistance, int32& OutEndDistance) const
{
	if (!(InSize > 0) || ReferenceSize <= 0)
	{
		return false;
	}

	if (bNeverCullAbove && InSize >= NeverCullAbove)
	{
		OutStartDistance = 0;
		OutEndDistance = 0;
		return true;
	}

	// Larger entries are never culled sooner: the base is the floor of the reference, and the exponent is not negative.
	// Clamped here, not only in the details panel: override pins bypass its metadata.
	const double Base = FMath::Max(BaseDistance, 0.0);
	const double Reference = FMath::Max(ReferenceDistance, Base);
	const double End = Base + (Reference - Base) * FMath::Pow(InSize / ReferenceSize, FMath::Max(Exponent, 0.0));
	if (!FMath::IsFinite(End))
	{
		return false;
	}

	// An end distance of 0 turns culling off, so a culled entry never rounds down to it.
	OutEndDistance = static_cast<int32>(FMath::Clamp(FMath::RoundToDouble(End), 1.0, static_cast<double>(MAX_int32)));
	OutStartDistance = FMath::Clamp(FMath::RoundToInt32(OutEndDistance * FMath::Clamp(StartRatio, 0.0, 1.0)), 0, OutEndDistance);
	return true;
}

#pragma endregion

#pragma region FPCGExSmartCullingDetails

bool FPCGExSmartCullingDetails::SyncFromProfile()
{
	if (!Profile)
	{
		return false;
	}

	const UScriptStruct* SettingsStruct = FPCGExSmartCullingSettings::StaticStruct();
	if (SettingsStruct->CompareScriptStruct(&Settings, &Profile->Settings, PPF_None))
	{
		return false;
	}

	Settings = Profile->Settings;
	return true;
}

void FPCGExSmartCullingDetails::Apply(const FBox& InBounds, const FPCGExSmartCullingPointSizes* InPointSizes, int32& InOutStartDistance, int32& InOutEndDistance) const
{
	Settings.Compute(InBounds, InPointSizes, InOutStartDistance, InOutEndDistance);
}

#pragma endregion

#pragma region UPCGExSmartCullingProfile

#if WITH_EDITOR
void UPCGExSmartCullingProfile::PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent)
{
	Super::PostEditChangeProperty(PropertyChangedEvent);

	// Hosts regenerate their graphs on a re-sync: not on every tick of a slider drag.
	if (PropertyChangedEvent.ChangeType != EPropertyChangeType::Interactive)
	{
		EDITOR_NotifyHosts();
	}
}

void UPCGExSmartCullingProfile::PostEditUndo()
{
	Super::PostEditUndo();
	EDITOR_NotifyHosts();
}

void UPCGExSmartCullingProfile::EDITOR_NotifyHosts() const
{
	// Hosts first, then calls: a re-sync refreshes graphs, which may create or destroy objects mid-iteration.
	TArray<TWeakObjectPtr<UObject>> Hosts;
	for (TObjectIterator<UClass> ClassIt; ClassIt; ++ClassIt)
	{
		if (!ClassIt->ImplementsInterface(UPCGExSmartCullingHost::StaticClass()))
		{
			continue;
		}

		// A host still loading syncs in its own PostLoad.
		ForEachObjectOfClass(*ClassIt, [&Hosts](UObject* InObject)
		{
			Hosts.Add(InObject);
		}, /*bIncludeDerivedClasses=*/false, RF_ClassDefaultObject | RF_NeedLoad | RF_NeedPostLoad);
	}

	for (const TWeakObjectPtr<UObject>& WeakHost : Hosts)
	{
		if (IPCGExSmartCullingHost* Host = Cast<IPCGExSmartCullingHost>(WeakHost.Get()))
		{
			Host->EDITOR_OnSmartCullingProfileChanged(this);
		}
	}
}

void UPCGExSmartCullingProfile::EDITOR_OnPackageReloaded(const EPackageReloadPhase InPhase, FPackageReloadedEvent* InEvent)
{
	// PostPackageFixup: the hosts' references already point at the reloaded profile. Batch phases carry no event.
	if (InPhase != EPackageReloadPhase::PostPackageFixup || !InEvent)
	{
		return;
	}

	for (const TPair<UObject*, UObject*>& Repointed : InEvent->GetRepointedObjects())
	{
		if (const UPCGExSmartCullingProfile* Reloaded = Cast<UPCGExSmartCullingProfile>(Repointed.Value))
		{
			Reloaded->EDITOR_NotifyHosts();
		}
	}
}
#endif

#pragma endregion

#if WITH_EDITOR
namespace PCGExSmartCulling
{
	void EDITOR_Resync(FPCGExSmartCullingDetails& InDetails, const UPCGExSmartCullingProfile* InProfile, UObject* InOwnerSettings, FProperty* InMemberProperty)
	{
		if (!InProfile || InDetails.Profile.Get() != InProfile || !InDetails.SyncFromProfile())
		{
			return;
		}

		if (InOwnerSettings)
		{
			FPropertyChangedEvent Event(InMemberProperty, EPropertyChangeType::ValueSet);
			InOwnerSettings->PostEditChangeProperty(Event);
		}
	}
}
#endif
