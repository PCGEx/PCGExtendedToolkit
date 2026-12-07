// Copyright 2026 Timothé Lapetite and contributors
// Released under the MIT license https://opensource.org/license/MIT/

#pragma once

#include "CoreMinimal.h"

#include "PCGExSocket.generated.h"

USTRUCT(BlueprintType)
struct PCGEXFOUNDATIONS_API FPCGExSocket
{
	GENERATED_BODY()

	FPCGExSocket() = default;

	FPCGExSocket(const FName& InSocketName, const FVector& InRelativeLocation, const FRotator& InRelativeRotation, const FVector& InRelativeScale, FString InTag)
		: SocketName(InSocketName)
		  , RelativeTransform(FTransform(InRelativeRotation.Quaternion(), InRelativeLocation, InRelativeScale))
		  , Tag(InTag)
	{
	}

	FPCGExSocket(const FName& InSocketName, const FTransform& InRelativeTransform, const FString& InTag)
		: SocketName(InSocketName)
		  , RelativeTransform(InRelativeTransform)
		  , Tag(InTag)
	{
	}

	/** Whether this socket is managed by the system. */
	UPROPERTY(meta=(PCG_NotOverridable, EditCondition="false", EditConditionHides))
	bool bManaged = false;

	/** Unique name identifying this socket. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta=(PCG_Overridable, EditCondition="!bManaged", HideEditConditionToggle))
	FName SocketName = NAME_None;

	/** Transform relative to the owning point. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta=(PCG_Overridable, EditCondition="!bManaged", HideEditConditionToggle))
	FTransform RelativeTransform = FTransform::Identity;

	/** Tag associated with this socket for filtering. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta=(PCG_Overridable, EditCondition="!bManaged", HideEditConditionToggle))
	FString Tag = TEXT("");

	/** Bounds of the asset's cross-section at the socket, in the socket's own space: Y across, Z up, X flat. Invalid when it was not measured. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta=(PCG_Overridable, EditCondition="!bManaged", HideEditConditionToggle))
	FBox Section = FBox(ForceInit);

	/** Half-width of the section about the socket: its further side across. Zero when it was not measured. */
	double GetSectionHalfWidth() const
	{
		return Section.IsValid ? FMath::Max(FMath::Abs(Section.Min.Y), FMath::Abs(Section.Max.Y)) : 0;
	}
};
