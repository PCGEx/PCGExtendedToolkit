// Copyright 2026 Max Harris and contributors
// Released under the MIT license https://opensource.org/license/MIT/

#include "Tensors/PCGExTensorPhysicsField.h"

#include "Containers/BitArray.h"
#include "Containers/PCGExManagedObjects.h"
#include "Core/PCGExContext.h"
#include "Core/PCGExTensorOperation.h"
#include "Engine/World.h"
#include "Field/FieldSystem.h"
#include "Field/FieldSystemComponent.h"
#include "Field/FieldSystemNodes.h"
#include "Field/FieldSystemObjects.h"
#include "Field/FieldSystemTypes.h"
#include "GameFramework/Actor.h"
#include "Metadata/Accessors/IPCGAttributeAccessor.h"
#include "Metadata/Accessors/PCGAttributeAccessorHelpers.h"
#include "Metadata/Accessors/PCGAttributeAccessorKeys.h"
#include "Metadata/PCGAttributePropertySelector.h"
#include "PCGData.h"
#include "PhysicsField/PhysicsFieldComponent.h"
#include "UObject/SoftObjectPath.h"

#define LOCTEXT_NAMESPACE "PCGExCreateTensorPhysicsField"
#define PCGEX_NAMESPACE CreateTensorPhysicsField

namespace PCGExTensorPhysicsField
{
	const FName SourceFieldActorsLabel = FName("Field Actors");

	bool HasRandomNode(const FFieldNodeBase* Node, int32 Depth = 0);

	template <typename T>
	bool CullingHasRandomNode(const FFieldNodeBase* Node, const int32 Depth)
	{
		const FCullingField<T>* Culling = static_cast<const FCullingField<T>*>(Node);
		return HasRandomNode(Culling->Culling.Get(), Depth + 1) || HasRandomNode(Culling->Input.Get(), Depth + 1);
	}

	/** True when the graph holds a Random Vector node (FMath::RandRange: not repeatable). */
	bool HasRandomNode(const FFieldNodeBase* Node, const int32 Depth)
	{
		if (!Node || Depth > 256) { return false; }

		switch (Node->SerializationType())
		{
		case FFieldNodeBase::FieldNode_FRandomVector:
			return true;
		case FFieldNodeBase::FieldNode_FSumScalar:
			{
				const FSumScalar* Sum = static_cast<const FSumScalar*>(Node);
				return HasRandomNode(Sum->ScalarRight.Get(), Depth + 1) || HasRandomNode(Sum->ScalarLeft.Get(), Depth + 1);
			}
		case FFieldNodeBase::FieldNode_FSumVector:
			{
				const FSumVector* Sum = static_cast<const FSumVector*>(Node);
				return HasRandomNode(Sum->Scalar.Get(), Depth + 1) || HasRandomNode(Sum->VectorRight.Get(), Depth + 1) || HasRandomNode(Sum->VectorLeft.Get(), Depth + 1);
			}
		case FFieldNodeBase::FieldNode_FCullingField:
			// The output type tells which instantiation this is.
			if (Node->Type() == FFieldNodeBase::EField_Float) { return CullingHasRandomNode<float>(Node, Depth); }
			if (Node->Type() == FFieldNodeBase::EField_Int32) { return CullingHasRandomNode<int32>(Node, Depth); }
			if (Node->Type() == FFieldNodeBase::EField_FVector) { return CullingHasRandomNode<FVector>(Node, Depth); }
			return false;
		case FFieldNodeBase::FieldNode_FConversionField:
			if (Node->Type() == FFieldNodeBase::EField_Float) { return HasRandomNode(static_cast<const FConversionField<int32, float>*>(Node)->InputField.Get(), Depth + 1); }
			if (Node->Type() == FFieldNodeBase::EField_Int32) { return HasRandomNode(static_cast<const FConversionField<float, int32>*>(Node)->InputField.Get(), Depth + 1); }
			return false;
		default:
			return false;
		}
	}

	/**
	 * Resolves the actor references on the Field Actors pin. Read through accessors rather than a point facade:
	 * references commonly arrive as attribute sets, and several inputs are fine.
	 */
	bool ReadFieldActors(FPCGExContext* InContext, const FName AttributeName, TSet<AActor*>& OutActors)
	{
		FPCGAttributePropertyInputSelector Selector;
		Selector.SetAttributeName(AttributeName);

		for (const FPCGTaggedData& Input : InContext->InputData.GetInputsByPin(SourceFieldActorsLabel))
		{
			if (!Input.Data) { continue; }

			const TUniquePtr<const IPCGAttributeAccessor> Accessor = PCGAttributeAccessorHelpers::CreateConstAccessor(Input.Data, Selector);
			const TUniquePtr<const IPCGAttributeAccessorKeys> Keys = PCGAttributeAccessorHelpers::CreateConstKeys(Input.Data, Selector);
			if (!Accessor || !Keys)
			{
				PCGEX_LOG_INVALID_ATTR_C(InContext, Actor Reference Attribute, AttributeName)
				return false;
			}

			if (Keys->GetNum() == 0) { continue; }

			TArray<FSoftObjectPath> Paths;
			Paths.SetNum(Keys->GetNum());
			if (!Accessor->GetRange<FSoftObjectPath>(Paths, 0, *Keys, EPCGAttributeAccessorFlags::AllowBroadcastAndConstructible))
			{
				PCGE_LOG_C(Error, GraphAndLog, InContext, FText::Format(FTEXT("Physics Field Tensor: attribute \"{0}\" on Field Actors is not a soft object path or a string."), FText::FromName(AttributeName)));
				return false;
			}

			for (const FSoftObjectPath& Path : Paths)
			{
				if (AActor* Actor = Cast<AActor>(Path.ResolveObject())) { OutActors.Add(Actor); }
			}
		}
		return true;
	}

	/** Vector field commands of one physics target. Immutable once built; Evaluate is safe from any thread. */
	class FFieldSnapshot
	{
	public:
		TArray<FFieldSystemCommand> Commands;
		FBox Bounds = FBox(ForceInit);
		float EvaluationTime = 0;
		double MinContributionSquared = 0;

		void Add(const FFieldSystemCommand& Command)
		{
			FFieldSystemCommand& Copy = Commands.Add_GetRef(Command);
			UPhysicsFieldComponent::BuildCommandBounds(Copy);
			Bounds += Copy.BoundingBox;
		}

		/** Sums the commands that reach Position. Returns how many did. */
		int32 Evaluate(const FVector& Position, FVector& OutSum) const
		{
			OutSum = FVector::ZeroVector;
			if (Commands.IsEmpty() || !Bounds.IsInsideOrOn(Position)) { return 0; }

			FFieldExecutionDatas ExecutionDatas;
			ExecutionDatas.SamplePositions.Init(Position, 1);
			ExecutionDatas.SampleIndices.Init(FFieldContextIndex(0, 0), 1);

			TArray<FVector>& Results = ExecutionDatas.VectorResults[static_cast<uint8>(EFieldCommandResultType::FinalResult)];
			Results.Init(FVector::ZeroVector, 1);
			TFieldArrayView<FVector> ResultsView(Results, 0, 1);

			FFieldContext Context(ExecutionDatas, FFieldContext::UniquePointerMap(), EvaluationTime);

			int32 Contributions = 0;
			for (const FFieldSystemCommand& Command : Commands)
			{
				// Same cull the engine applies before handing commands to a solver.
				if (!Command.BoundingBox.IsInsideOrOn(Position)) { continue; }

				Results[0] = FVector::ZeroVector;
				static_cast<const FFieldNode<FVector>*>(Command.RootNode.Get())->Evaluate(Context, ResultsView);
				Context.CullingData->bCullingActive = false; // a culling node must not cull the next command

				const FVector Value = Results[0];
				if (Value.ContainsNaN() || Value.SizeSquared() <= MinContributionSquared) { continue; }
				OutSum += Value;
				Contributions++;
			}
			return Contributions;
		}
	};

	/** Game thread. Collects the commands of the field actors into a snapshot. */
	struct FCapture
	{
		FFieldSnapshot& Snapshot;
		EFieldPhysicsType Target = EFieldPhysicsType::Field_LinearForce;
		bool bAllowRandom = false;

		TArray<FName> Owners; // per snapshot command, the actor it came from
		TMap<FName, int32> NumPerActor;
		int32 NumOtherTarget = 0;
		int32 NumRandomSkipped = 0;

		explicit FCapture(FFieldSnapshot& InSnapshot)
			: Snapshot(InSnapshot)
		{
		}

		bool Accepts(const FFieldSystemCommand& Command)
		{
			if (!Command.RootNode.IsValid() || Command.RootNode->Type() != FFieldNodeBase::EField_FVector) { return false; }

			if (Command.PhysicsType != Target)
			{
				if (Command.PhysicsType == EFieldPhysicsType::Field_LinearForce || Command.PhysicsType == EFieldPhysicsType::Field_LinearVelocity) { NumOtherTarget++; }
				return false;
			}

			if (!bAllowRandom && HasRandomNode(Command.RootNode.Get()))
			{
				NumRandomSkipped++;
				return false;
			}

			return true;
		}

		void Add(const FFieldSystemCommand& Command, const FName Owner)
		{
			Snapshot.Add(Command);
			Owners.Add(Owner);
			NumPerActor.FindOrAdd(Owner)++;
		}

		/** Fields stored with Add Construction Field. They sit in BufferCommands until the actor's construction ends. */
		void AddConstructionFields(const UFieldSystemComponent* Component, const FName Owner)
		{
			for (const FFieldObjectCommands* List : {&Component->ConstructionCommands, &Component->BufferCommands})
			{
				for (int32 i = 0; i < List->GetNumCommands(); i++)
				{
					const FFieldSystemCommand Command = List->BuildFieldCommand(i);
					if (Accepts(Command)) { Add(Command, Owner); }
				}
			}
		}

		/**
		 * Fields the actors in NumPerActor sent to the world: Chaos fields from the engine's copy of last frame,
		 * world fields from their own buffer. A field already captured from the same actor (its construction copy,
		 * or the other buffer) counts once; equal fields inside one buffer are separate sends.
		 */
		void AddSentFields(const UPhysicsFieldComponent* Field, const bool bTransient, const bool bPersistent)
		{
			TBitArray<> Paired;
			for (const EFieldCommandBuffer Buffer : {EFieldCommandBuffer::CPUReadBuffer, EFieldCommandBuffer::GPUFieldBuffer})
			{
				Paired.Init(false, Snapshot.Commands.Num());
				for (const TArray<FFieldSystemCommand>* List : {bPersistent ? &Field->PersistentCommands[static_cast<int32>(Buffer)] : nullptr, bTransient ? &Field->TransientCommands[static_cast<int32>(Buffer)] : nullptr})
				{
					if (!List) { continue; }
					for (const FFieldSystemCommand& Command : *List)
					{
						// The engine names each sent command after the actor that owns the sending component.
						if (!NumPerActor.Contains(Command.CommandName) || !Accepts(Command)) { continue; }

						bool bPaired = false;
						for (int32 i = 0; i < Snapshot.Commands.Num() && !bPaired; i++)
						{
							if (Paired[i] || Owners[i] != Command.CommandName || !FieldsEqual(Snapshot.Commands[i].RootNode, Command.RootNode)) { continue; }
							Paired[i] = true;
							bPaired = true;
						}
						if (bPaired) { continue; }

						Add(Command, Command.CommandName);
						Paired.Add(true);
					}
				}
			}
		}
	};
}

PCGExTensor::FTensorSample FPCGExTensorPhysicsField::Sample(const int32 InSeedIndex, const FTransform& InProbe) const
{
	FVector Sum = FVector::ZeroVector;
	if (!Snapshot || Snapshot->Evaluate(InProbe.GetLocation(), Sum) == 0) { return PCGExTensor::FTensorSample(); }

	if (bNormalize) { Sum.Normalize(); }

	PCGExTensor::FEffectorSamples Samples;
	Samples.Emplace_GetRef(Sum, Config.PotencyValue.Constant, Config.WeightValue.Constant);

	return Config.Mutations.Mutate(InProbe, Samples.Flatten(Config.TensorWeight));
}

PCGEX_TENSOR_BOILERPLATE(
	PhysicsField,
	{
	NewFactory->Config.Mutations = Mutations;
	NewFactory->Config.PotencyValue.Constant = Potency;
	NewFactory->Config.PotencyValue.Input = EPCGExInputValueType::Constant;
	NewFactory->Config.WeightValue.Constant = 1;
	NewFactory->Config.TensorWeight = TensorWeight;
	NewFactory->Config.WeightValue.Input = EPCGExInputValueType::Constant;
	NewFactory->Details = Details;
	},
	{
	NewOperation->Snapshot = Snapshot;
	NewOperation->bNormalize = Details.bNormalize;
	})

PCGExFactories::EPreparationResult UPCGExTensorPhysicsFieldFactory::InitInternalData(FPCGExContext* InContext)
{
	using namespace PCGExTensorPhysicsField;

	PCGExFactories::EPreparationResult Result = Super::InitInternalData(InContext);
	if (Result != PCGExFactories::EPreparationResult::Success)
	{
		return Result;
	}

	const bool bConstruction = Details.Captures(EPCGExPhysicsFieldCaptureFlags::Construction);
	const bool bTransient = Details.Captures(EPCGExPhysicsFieldCaptureFlags::Transient);
	const bool bPersistent = Details.Captures(EPCGExPhysicsFieldCaptureFlags::Persistent);
	if (!bConstruction && !bTransient && !bPersistent)
	{
		PCGE_LOG_C(Error, GraphAndLog, InContext, FTEXT("Physics Field Tensor: Capture has no flag set. Tick at least one of Construction, Transient, Persistent."));
		return PCGExFactories::EPreparationResult::Fail;
	}

	const UWorld* World = InContext->GetWorld();
	if (!World)
	{
		PCGE_LOG_C(Error, GraphAndLog, InContext, FTEXT("Could not get World reference for Physics Field Tensor"));
		return PCGExFactories::EPreparationResult::Fail;
	}

	// The provider element runs on the game thread: actors and their field nodes are UObjects.
	TSet<AActor*> FieldActors;
	if (!ReadFieldActors(InContext, Details.ActorReferenceAttribute, FieldActors))
	{
		return PCGExFactories::EPreparationResult::Fail;
	}

	const TSharedPtr<FFieldSnapshot> NewSnapshot = MakeShared<FFieldSnapshot>();
	NewSnapshot->EvaluationTime = Details.EvaluationTime;
	NewSnapshot->MinContributionSquared = FMath::Square(FMath::Max(Details.MinContribution, 0.0));

	FCapture Capture(*NewSnapshot);
	Capture.Target = Details.Target == EPCGExPhysicsFieldTarget::LinearVelocity ? EFieldPhysicsType::Field_LinearVelocity : EFieldPhysicsType::Field_LinearForce;
	Capture.bAllowRandom = Details.bAllowRandomFields;

	int32 NumWithoutComponent = 0;
	FName FirstWithoutComponent = NAME_None;
	for (const AActor* Actor : FieldActors)
	{
		if (!IsValid(Actor))
		{
			continue;
		}

		TArray<UFieldSystemComponent*> Components;
		Actor->GetComponents(Components);
		if (Components.IsEmpty())
		{
			if (NumWithoutComponent++ == 0) { FirstWithoutComponent = Actor->GetFName(); }
			continue;
		}

		Capture.NumPerActor.FindOrAdd(Actor->GetFName());
		if (bConstruction)
		{
			for (const UFieldSystemComponent* Component : Components) { Capture.AddConstructionFields(Component, Actor->GetFName()); }
		}
	}

	// Transient and persistent fields only exist while the world plays.
	const bool bPlaying = World->IsGameWorld();
	if ((bTransient || bPersistent) && bPlaying && World->PhysicsField)
	{
		Capture.AddSentFields(World->PhysicsField, bTransient, bPersistent);
	}

	if (NumWithoutComponent > 0)
	{
		PCGE_LOG_C(Warning, GraphAndLog, InContext, FText::Format(FTEXT("Physics Field Tensor: {0} actor(s) on Field Actors have no Field System component (first: {1})."), FText::AsNumber(NumWithoutComponent), FText::FromName(FirstWithoutComponent)));
	}

	int32 NumWithoutField = 0;
	FName FirstWithoutField = NAME_None;
	for (const TPair<FName, int32>& Pair : Capture.NumPerActor)
	{
		if (Pair.Value == 0 && NumWithoutField++ == 0) { FirstWithoutField = Pair.Key; }
	}

	const FText TargetText = StaticEnum<EPCGExPhysicsFieldTarget>()->GetDisplayNameTextByValue(static_cast<int64>(Details.Target));
	if (NumWithoutField > 0 && !Details.bQuietMissingFieldWarning)
	{
		const bool bOnlyConstructionRead = !bPlaying && (bTransient || bPersistent);
		PCGE_LOG_C(Warning, GraphAndLog, InContext, FText::Format(
			           bOnlyConstructionRead
				           ? FTEXT("Physics Field Tensor: {0} field actor(s) hold no {1} construction field (first: {2}). This world is not playing, so Transient and Persistent fields are not available.")
				           : FTEXT("Physics Field Tensor: {0} field actor(s) gave no {1} vector field for the ticked Capture flags (first: {2})."),
			           FText::AsNumber(NumWithoutField), TargetText, FText::FromName(FirstWithoutField)));
	}

	if (Capture.NumOtherTarget > 0 && NewSnapshot->Commands.IsEmpty())
	{
		PCGE_LOG_C(Warning, GraphAndLog, InContext, FText::Format(FTEXT("Physics Field Tensor: Target is {0}, but the {1} linear field(s) found use the other target."), TargetText, FText::AsNumber(Capture.NumOtherTarget)));
	}

	if (Capture.NumRandomSkipped > 0)
	{
		PCGE_LOG_C(Warning, GraphAndLog, InContext, FText::Format(FTEXT("Physics Field Tensor: {0} field(s) with a Random Vector node were left out. Enable Allow Random Fields to sample them."), FText::AsNumber(Capture.NumRandomSkipped)));
	}

	Snapshot = NewSnapshot;
	return PCGExFactories::EPreparationResult::Success;
}

TArray<FPCGPinProperties> UPCGExCreateTensorPhysicsFieldSettings::InputPinProperties() const
{
	TArray<FPCGPinProperties> PinProperties = Super::InputPinProperties();
	PCGEX_PIN_ANY(PCGExTensorPhysicsField::SourceFieldActorsLabel, "Points or attribute sets with references to the field system actors to sample", Required)
	return PinProperties;
}

#undef LOCTEXT_NAMESPACE
#undef PCGEX_NAMESPACE
