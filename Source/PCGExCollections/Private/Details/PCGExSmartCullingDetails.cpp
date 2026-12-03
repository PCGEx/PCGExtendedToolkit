// Copyright 2026 Timothé Lapetite and contributors
// Released under the MIT license https://opensource.org/license/MIT/

#include "Details/PCGExSmartCullingDetails.h"

#include "UObject/Class.h"
#include "UObject/UObjectHash.h"
#include "UObject/UObjectIterator.h"
#include "UObject/UnrealType.h"
#include "UObject/WeakObjectPtr.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(PCGExSmartCullingDetails)

#pragma region FPCGExSmartCullingSettings

double FPCGExSmartCullingSettings::GetSize(const FBox& InBounds) const
{
	const FVector Size = InBounds.GetSize();

	switch (SizeSource)
	{
	case EPCGExSmartCullingSize::Height:
		return Size.Z;
	case EPCGExSmartCullingSize::Radius:
		return Size.Size() * 0.5;
	case EPCGExSmartCullingSize::LargestAxis:
		return Size.GetMax();
	case EPCGExSmartCullingSize::EquivalentSize:
		return FMath::Pow(FMath::Max(Size.X * Size.Y * Size.Z, 0.0), 1.0 / 3.0);
	default:
		ensureMsgf(false, TEXT("Unhandled EPCGExSmartCullingSize"));
		return 0;
	}
}

bool FPCGExSmartCullingSettings::Compute(const FBox& InBounds, const double InSizeScale, int32& OutStartDistance, int32& OutEndDistance) const
{
	if (!InBounds.IsValid)
	{
		return false;
	}

	return ComputeForSize(GetSize(InBounds) * InSizeScale, OutStartDistance, OutEndDistance);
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

	// A reference below the base would cull larger entries sooner: the base is the floor of both.
	const double Reference = FMath::Max(ReferenceDistance, BaseDistance);
	const double End = BaseDistance + (Reference - BaseDistance) * FMath::Pow(InSize / ReferenceSize, Exponent);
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

void FPCGExSmartCullingDetails::Apply(const FBox& InBounds, const double InSizeScale, int32& InOutStartDistance, int32& InOutEndDistance) const
{
	Settings.Compute(InBounds, InSizeScale, InOutStartDistance, InOutEndDistance);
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

		ForEachObjectOfClass(*ClassIt, [&Hosts](UObject* InObject)
		{
			Hosts.Add(InObject);
		}, /*bIncludeDerivedClasses=*/false);
	}

	for (const TWeakObjectPtr<UObject>& WeakHost : Hosts)
	{
		if (IPCGExSmartCullingHost* Host = Cast<IPCGExSmartCullingHost>(WeakHost.Get()))
		{
			Host->EDITOR_OnSmartCullingProfileChanged(this);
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
