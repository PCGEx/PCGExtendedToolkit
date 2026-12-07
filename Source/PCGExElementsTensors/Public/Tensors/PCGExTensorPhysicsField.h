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
	class FFieldSnapshot;
}

UENUM(meta=(Bitflags, UseEnumValuesAsMaskValuesInEditor="true"))
enum class EPCGExPhysicsFieldCaptureFlags : uint8
{
	None         = 0 UMETA(Hidden),
	Construction = 1 << 0 UMETA(DisplayName = "Construction", ToolTip = "Fields the actor stores with Add Construction Field. Same in the editor and in a running game."),
	Transient    = 1 << 1 UMETA(DisplayName = "Transient", ToolTip = "Fields the actor sent during the last frame with Add Transient Field. Only a playing world has them."),
	Persistent   = 1 << 2 UMETA(DisplayName = "Persistent", ToolTip = "Fields the actor registered with Add Persistent Field. Only a playing world has them."),
};

ENUM_CLASS_FLAGS(EPCGExPhysicsFieldCaptureFlags)

UENUM()
enum class EPCGExPhysicsFieldTarget : uint8
{
	LinearForce    = 0 UMETA(DisplayName = "Linear Force", ToolTip = "Sample fields that target Linear Force."),
	LinearVelocity = 1 UMETA(DisplayName = "Linear Velocity", ToolTip = "Sample fields that target Linear Velocity."),
};

USTRUCT(BlueprintType)
struct FPCGExPhysicsFieldCaptureDetails
{
	GENERATED_BODY()

	/** Which of the actors' fields to sample. A field found under several flags counts once. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta=(PCG_NotOverridable, Bitmask, BitmaskEnum="/Script/PCGExElementsTensors.EPCGExPhysicsFieldCaptureFlags"))
	uint8 Capture = static_cast<uint8>(EPCGExPhysicsFieldCaptureFlags::Construction | EPCGExPhysicsFieldCaptureFlags::Transient | EPCGExPhysicsFieldCaptureFlags::Persistent);

	/** The physics target to sample. Fields of one target add up; targets are never mixed. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta=(PCG_NotOverridable))
	EPCGExPhysicsFieldTarget Target = EPCGExPhysicsFieldTarget::LinearForce;

	/** Attribute on the Field Actors data holding the actor references (soft object path or string). Required. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta=(PCG_Overridable))
	FName ActorReferenceAttribute = FName("ActorReference");

	/** Normalize the summed field vector before Potency scales it. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta=(PCG_Overridable))
	bool bNormalize = false;

	/** A field counts at a probe when its own vector is longer than this (raw field units). */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta=(PCG_Overridable, ClampMin=0))
	double MinContribution = 1e-3;

	/** Seconds since field creation given to time-dependent field nodes (Wave Scalar). */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta=(PCG_Overridable))
	float EvaluationTime = 0;

	/** Sample fields that contain a Random Vector node. Their value changes on every probe. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta=(PCG_NotOverridable))
	bool bAllowRandomFields = false;

	/** Suppress the warning emitted when a field actor gives no field of the Target. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Warnings and Errors", meta=(PCG_NotOverridable))
	bool bQuietMissingFieldWarning = false;

	bool Captures(const EPCGExPhysicsFieldCaptureFlags InFlag) const { return EnumHasAnyFlags(static_cast<EPCGExPhysicsFieldCaptureFlags>(Capture), InFlag); }
};

USTRUCT(BlueprintType)
struct FPCGExTensorPhysicsFieldConfig : public FPCGExTensorConfigBase
{
	GENERATED_BODY()

	FPCGExTensorPhysicsFieldConfig()
		: FPCGExTensorConfigBase(false, true)
	{
	}
};

class FPCGExTensorPhysicsField : public PCGExTensorOperation
{
public:
	FPCGExTensorPhysicsFieldConfig Config;
	TSharedPtr<const PCGExTensorPhysicsField::FFieldSnapshot> Snapshot;
	bool bNormalize = false;

	virtual PCGExTensor::FTensorSample Sample(int32 InSeedIndex, const FTransform& InProbe) const override;
};


UCLASS(MinimalAPI, BlueprintType, ClassGroup = (Procedural), Category="PCGEx|Data")
class UPCGExTensorPhysicsFieldFactory : public UPCGExTensorFactoryData
{
	GENERATED_BODY()

public:
	UPROPERTY()
	FPCGExTensorPhysicsFieldConfig Config;

	UPROPERTY()
	FPCGExPhysicsFieldCaptureDetails Details;

	/** Plain copies of the captured field commands; holds no UObject. */
	TSharedPtr<const PCGExTensorPhysicsField::FFieldSnapshot> Snapshot;

	virtual TSharedPtr<PCGExTensorOperation> CreateOperation(FPCGExContext* InContext) const override;

protected:
	virtual bool WantsPreparation(FPCGExContext* InContext) override
	{
		return true;
	}

	virtual PCGExFactories::EPreparationResult InitInternalData(FPCGExContext* InContext) override;
};

UCLASS(MinimalAPI, BlueprintType, ClassGroup = (Procedural), Category="PCGEx|Tensors|Params", meta=(PCGExNodeLibraryDoc="tensors/tensors/tensor-physics-field", Keywords="chaos physics field system master field velocity force"))
class UPCGExCreateTensorPhysicsFieldSettings : public UPCGExTensorFactoryProviderSettings
{
	GENERATED_BODY()

public:
	//~Begin UPCGSettings
#if WITH_EDITOR
	PCGEX_NODE_INFOS(TensorPhysicsField, "Tensor : Physics Field", "A tensor that samples the Chaos physics fields of the field system actors on Field Actors. Reads the fields the actors hold; nothing is played or simulated.")

#endif
	//~End UPCGSettings

protected:
	virtual TArray<FPCGPinProperties> InputPinProperties() const override;

	/** Reads level actors PCG does not track. */
	virtual bool IsCacheable() const override { return false; }

public:
	/** Base weight multiplier for this tensor. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta=(PCG_Overridable))
	double TensorWeight = 1;

	/** Multiplies the summed field vector. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta=(PCG_Overridable))
	double Potency = 1;

	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta=(PCG_Overridable, ShowOnlyInnerProperties))
	FPCGExPhysicsFieldCaptureDetails Details;

	/** Tensor mutations settings. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta = (PCG_Overridable, DisplayName="Sampling Mutations"))
	FPCGExTensorSamplingMutationsDetails Mutations;

	/** Tensor properties */
	UPROPERTY(meta=(PCG_NotOverridable, HideInDetailPanel))
	FPCGExTensorPhysicsFieldConfig Config;

	virtual UPCGExFactoryData* CreateFactory(FPCGExContext* InContext, UPCGExFactoryData* InFactory) const override;
};
