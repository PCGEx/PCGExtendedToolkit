// Copyright 2026 Max Harris and contributors
// Released under the MIT license https://opensource.org/license/MIT/

#pragma once

#include "CoreMinimal.h"
#include "Core/PCGExTensor.h"
#include "Core/PCGExTensorFactoryProvider.h"
#include "Core/PCGExTensorOperation.h"

#include "PCGExTensorPhysicsField.generated.h"

namespace PCGExTensorPhysicsField
{
	const FName SourceFieldActorsLabel = FName("Field Actors");

	/** Immutable copies of the vector field commands the field actors sent to Chaos. Defined in the .cpp. */
	class FFieldSnapshot;
}

USTRUCT(BlueprintType)
struct FPCGExTensorPhysicsFieldConfig : public FPCGExTensorConfigBase
{
	GENERATED_BODY()

	FPCGExTensorPhysicsFieldConfig()
		: FPCGExTensorConfigBase(false, true)
	{
	}

	/** Attribute on the Field Actors data holding the actor references (soft object path or string). */
	UPROPERTY()
	FName ActorReferenceAttribute = FName("ActorReference");

	/** Replace the summed vector's length with Normalized Length, keeping only its direction. */
	UPROPERTY()
	bool bNormalize = false;

	/** Length of the tensor sample when Normalize is on. Potency is not applied then. */
	UPROPERTY()
	double NormalizedLength = 1;

	/** A field contributes at a probe when its own vector is longer than this (raw field units). */
	UPROPERTY()
	double MinContribution = 1e-3;

	/** Seconds since field creation passed to the field graph. Only time-dependent nodes (Wave Scalar) read it. */
	UPROPERTY()
	float EvaluationTime = 0;

	/** Sample fields containing a Random Vector node. Their values change on every probe and every run. */
	UPROPERTY()
	bool bAllowRandomFields = true;

	/** How long (game seconds) the hidden copy of a field actor is played while it has sent no field yet. */
	UPROPERTY()
	float MaxPlaySeconds = 5;
};

/**
 * Samples a snapshot of Chaos physics fields. Thread safe: the snapshot is immutable.
 */
class FPCGExTensorPhysicsField : public PCGExTensorOperation
{
public:
	FPCGExTensorPhysicsFieldConfig Config;
	TSharedPtr<const PCGExTensorPhysicsField::FFieldSnapshot> Snapshot;

	virtual PCGExTensor::FTensorSample Sample(int32 InSeedIndex, const FTransform& InProbe) const override;
};


UCLASS(MinimalAPI, BlueprintType, ClassGroup = (Procedural), Category="PCGEx|Data")
class UPCGExTensorPhysicsFieldFactory : public UPCGExTensorFactoryData
{
	GENERATED_BODY()

public:
	UPROPERTY()
	FPCGExTensorPhysicsFieldConfig Config;

	/** Owned copies of the fields, captured on the game thread when the node ran. */
	TSharedPtr<const PCGExTensorPhysicsField::FFieldSnapshot> Snapshot;

	/** Game thread. Reads the Field Actors pin and captures what those actors send to Chaos. False on a hard error (already logged). */
	bool CaptureFields(FPCGExContext* InContext);

	virtual TSharedPtr<PCGExTensorOperation> CreateOperation(FPCGExContext* InContext) const override;
};

/**
 * Samples the Chaos physics fields of field system actors as a tensor.
 * Takes actor references on its Field Actors pin and asks each actor what it sends to Chaos: a hidden copy of the
 * actor is played in a private world (BeginPlay, Tick, Delay) and the Linear Force and Linear Velocity vector fields
 * it dispatches are recorded. The actor's own settings decide the field; the node has none for it. The recorded
 * fields are then evaluated analytically per probe; the level is never played or simulated. Overlapping fields add
 * up. Probes no field reaches give no sample.
 */
UCLASS(MinimalAPI, BlueprintType, ClassGroup = (Procedural), Category="PCGEx|Tensors|Params", meta=(Keywords="chaos physics field system master field velocity force"))
class UPCGExCreateTensorPhysicsFieldSettings : public UPCGExTensorFactoryProviderSettings
{
	GENERATED_BODY()

public:
	//~Begin UPCGSettings
#if WITH_EDITOR
	PCGEX_NODE_INFOS(TensorPhysicsField, "Tensor : Physics Field", "A tensor that samples the Chaos physics fields (Linear Force and Linear Velocity) of the field system actors plugged into Field Actors, as they are sent at play. Fields are captured again every time the node runs.")

#endif
	//~End UPCGSettings

	/** Base weight multiplier for this tensor. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta=(PCG_Overridable))
	double TensorWeight = 1;

	/**
	 * Attribute read from every data on the Field Actors pin: one actor reference per entry (point or attribute set row).
	 * Type: soft object path, or string holding an actor path. Required.
	 * "ActorReference" matches what Get Actor Data (Get Actor References mode) writes.
	 */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta=(PCG_Overridable))
	FName ActorReferenceAttribute = FName("ActorReference");

	/** Multiplies the summed field vector (raw field units, e.g. cm/s for velocity). */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta=(PCG_Overridable))
	double Potency = 1;

	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta=(PCG_NotOverridable, InlineEditConditionToggle))
	bool bNormalize = false;

	/** Replace the summed vector's length with this, keeping only its direction. Potency is not applied then. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta=(PCG_Overridable, DisplayName="Normalize", EditCondition="bNormalize"))
	double NormalizedLength = 1;

	/** A field contributes at a probe when its own vector is longer than this (raw field units). */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, AdvancedDisplay, meta=(PCG_Overridable, ClampMin=0))
	double MinContribution = 1e-3;

	/** Seconds since field creation passed to the field graph. Only time-dependent nodes (Wave Scalar) read it. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, AdvancedDisplay, meta=(PCG_Overridable))
	float EvaluationTime = 0;

	/** Sample fields containing a Random Vector node (e.g. a Master Field with noise). Their values change on every probe and every run. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, AdvancedDisplay, meta=(PCG_NotOverridable))
	bool bAllowRandomFields = true;

	/** How long (game seconds) the hidden copy of a field actor is played while it has sent no field yet. Raise it for fields activated after a longer delay. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, AdvancedDisplay, meta=(PCG_Overridable, ClampMin=0))
	float MaxPlaySeconds = 5;

	/** Tensor mutations settings. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta = (PCG_Overridable, DisplayName="Sampling Mutations"))
	FPCGExTensorSamplingMutationsDetails Mutations;

	/** Tensor properties */
	UPROPERTY(meta=(PCG_NotOverridable, HideInDetailPanel))
	FPCGExTensorPhysicsFieldConfig Config;

	virtual TArray<FPCGPinProperties> InputPinProperties() const override;
	virtual UPCGExFactoryData* CreateFactory(FPCGExContext* InContext, UPCGExFactoryData* InFactory) const override;

protected:
	/** The output depends on level actors PCG does not track; capture again on every run. */
	virtual bool IsCacheable() const override { return false; }
};
