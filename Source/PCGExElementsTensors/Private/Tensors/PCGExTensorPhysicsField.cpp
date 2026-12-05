// Copyright 2026 Max Harris and contributors
// Released under the MIT license https://opensource.org/license/MIT/

#include "Tensors/PCGExTensorPhysicsField.h"

#include "Containers/BitArray.h"
#include "Containers/PCGExManagedObjects.h"
#include "Core/PCGExContext.h"
#include "Core/PCGExTensorOperation.h"
#include "Engine/Engine.h"
#include "Engine/LatentActionManager.h"
#include "Engine/World.h"
#include "Field/FieldSystem.h"
#include "Field/FieldSystemComponent.h"
#include "Field/FieldSystemNodes.h"
#include "Field/FieldSystemTypes.h"
#include "GameFramework/Actor.h"
#include "Math/RotationMatrix.h"
#include "Metadata/Accessors/IPCGAttributeAccessor.h"
#include "Metadata/Accessors/PCGAttributeAccessorHelpers.h"
#include "Metadata/Accessors/PCGAttributeAccessorKeys.h"
#include "Metadata/PCGAttributePropertySelector.h"
#include "Metadata/PCGMetadataAttributeTraits.h"
#include "PCGContext.h"
#include "PCGData.h"
#include "PhysicsField/PhysicsFieldComponent.h"
#include "UObject/Package.h"
#include "UObject/SoftObjectPath.h"

#define LOCTEXT_NAMESPACE "PCGExCreateTensorPhysicsField"
#define PCGEX_NAMESPACE CreateTensorPhysicsField

namespace PCGExTensorPhysicsField
{
	/** The targets that push things along the field. */
	bool IsLinearTarget(const EFieldPhysicsType Type)
	{
		return Type == EFieldPhysicsType::Field_LinearForce || Type == EFieldPhysicsType::Field_LinearVelocity;
	}

	/** True when the graph contains a Random Vector node: FMath::RandRange, neither repeatable nor thread safe. */
	bool HasRandomNode(const FFieldNodeBase* Node, const int32 Depth = 0)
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
			// The output type tells which instantiation this is, as the engine's own serializer does.
			switch (Node->Type())
			{
#define PCGEX_CULLING_CASE(_ENUM, _TYPE) case FFieldNodeBase::_ENUM: { const FCullingField<_TYPE>* C = static_cast<const FCullingField<_TYPE>*>(Node); return HasRandomNode(C->Culling.Get(), Depth + 1) || HasRandomNode(C->Input.Get(), Depth + 1); }
			PCGEX_CULLING_CASE(EField_Float, float)
			PCGEX_CULLING_CASE(EField_Int32, int32)
			PCGEX_CULLING_CASE(EField_FVector, FVector)
#undef PCGEX_CULLING_CASE
			default: return false;
			}
		case FFieldNodeBase::FieldNode_FConversionField:
			if (Node->Type() == FFieldNodeBase::EField_Float) { return HasRandomNode(static_cast<const FConversionField<int32, float>*>(Node)->InputField.Get(), Depth + 1); }
			if (Node->Type() == FFieldNodeBase::EField_Int32) { return HasRandomNode(static_cast<const FConversionField<float, int32>*>(Node)->InputField.Get(), Depth + 1); }
			return false;
		default:
			return false;
		}
	}

	/**
	 * An immutable set of Linear Force and Linear Velocity vector field commands, evaluated analytically at any position.
	 * Built on the game thread; after that only Evaluate is called, from any thread. Each Evaluate builds its own
	 * field context and scratch arrays, so concurrent calls share nothing mutable.
	 */
	class FFieldSnapshot
	{
	public:
		/** Owned deep copies (the command's copy constructor duplicates nodes and metadata). */
		TArray<FFieldSystemCommand> Commands;
		float EvaluationTime = 0;
		double MinContribution = 1e-3;

		/** Additive sum of the commands whose own value exceeds MinContribution. Returns how many contributed. */
		int32 Evaluate(const FVector& Position, FVector& OutSum) const
		{
			OutSum = FVector::ZeroVector;
			int32 Contributions = 0;
			const double MinSquared = FMath::Square(FMath::Max(MinContribution, 0.0));

			// Private context and scratch per call: nodes push intermediate results onto these arrays.
			TArray<FFieldContextIndex> SampleIndices;
			SampleIndices.Emplace(0, 0);
			TArray<FVector> SamplePositions;
			SamplePositions.Add(Position);
			TArray<FVector> Results;
			Results.Init(FVector::ZeroVector, 1);

			TArray<FVector> VectorScratch;
			TArray<float> ScalarScratch;
			TArray<int32> IntegerScratch;
			TArray<FFieldContextIndex> IndexScratch;
			TArray<FFieldContextIndex> CullingIndices;

			for (const FFieldSystemCommand& Command : Commands)
			{
				Results[0] = FVector::ZeroVector;
				VectorScratch.Reset();
				ScalarScratch.Reset();
				IntegerScratch.Reset();
				IndexScratch.Reset();
				CullingIndices.Reset();

				FFieldContext Context(
					TFieldArrayView<FFieldContextIndex>(SampleIndices, 0, 1),
					TFieldArrayView<FVector>(SamplePositions, 0, 1),
					Command.MetaData, EvaluationTime,
					VectorScratch, ScalarScratch, IntegerScratch, IndexScratch, CullingIndices);

				TFieldArrayView<FVector> ResultsView(Results, 0, 1);
				static_cast<const FFieldNode<FVector>*>(Command.RootNode.Get())->Evaluate(Context, ResultsView);

				const FVector Value = Results[0];
				if (Value.ContainsNaN() || Value.SizeSquared() <= MinSquared) { continue; }
				OutSum += Value;
				Contributions++;
			}
			return Contributions;
		}
	};

	/**
	 * Copies the Linear Force and Linear Velocity vector commands of one command list into the snapshot. Each command
	 * is first paired with an equal snapshot command at GroupStart or later that InOutPaired does not mark yet; only
	 * a command left without a pair is added. Within one list every command is its own application, so equal commands
	 * are all kept. InOutPaired is indexed from GroupStart. Returns how many were added.
	 */
	int32 AppendLinearCommands(const TArray<FFieldSystemCommand>& Recorded, const int32 GroupStart, const bool bAllowRandom, TBitArray<>& InOutPaired, FFieldSnapshot& OutSnapshot, bool& bOutSkippedRandom)
	{
		int32 Added = 0;
		for (const FFieldSystemCommand& Command : Recorded)
		{
			// Scalar and integer fields (strain, dynamic state, ...) and angular targets are not flow directions.
			if (!Command.RootNode.IsValid() || Command.RootNode->Type() != FFieldNodeBase::EField_FVector || !IsLinearTarget(Command.PhysicsType)) { continue; }

			if (!bAllowRandom && HasRandomNode(Command.RootNode.Get()))
			{
				bOutSkippedRandom = true;
				continue;
			}

			InOutPaired.SetNum(OutSnapshot.Commands.Num() - GroupStart, false);

			bool bPaired = false;
			for (int32 i = GroupStart; i < OutSnapshot.Commands.Num() && !bPaired; i++)
			{
				if (InOutPaired[i - GroupStart]) { continue; }
				const FFieldSystemCommand& Other = OutSnapshot.Commands[i];
				if (Other.PhysicsType != Command.PhysicsType || !FieldsEqual(Other.RootNode, Command.RootNode)) { continue; }
				InOutPaired[i - GroupStart] = true;
				bPaired = true;
			}
			if (bPaired) { continue; }

			OutSnapshot.Commands.Add(Command);
			InOutPaired.Add(true);
			Added++;
		}
		return Added;
	}

	/**
	 * Every buffer of a world physics field a linear vector command can sit in. Does not modify the field.
	 * The buffers mirror each other (last frame and this frame, Chaos and world field), so a command found in several
	 * of them counts once; equal commands inside one buffer are separate sends (two actors with the same field, say)
	 * and all count. The snapshot commands at GroupStart or later are treated as one more mirror.
	 */
	int32 AppendFieldComponentCommands(const UPhysicsFieldComponent* Field, const int32 GroupStart, const bool bAllowRandom, FFieldSnapshot& OutSnapshot, bool& bOutSkippedRandom)
	{
		int32 Added = 0;
		TBitArray<> Paired;

		// CPUReadBuffer is the engine's own stable copy of the previous frame's Chaos fields; a live world needs it,
		// since the write buffer's transient commands are dropped when the field component ticks.
		for (const EFieldCommandBuffer Buffer : {EFieldCommandBuffer::CPUReadBuffer, EFieldCommandBuffer::CPUWriteBuffer, EFieldCommandBuffer::GPUFieldBuffer})
		{
			Paired.Reset();
			Added += AppendLinearCommands(Field->TransientCommands[static_cast<int32>(Buffer)], GroupStart, bAllowRandom, Paired, OutSnapshot, bOutSkippedRandom);
			Added += AppendLinearCommands(Field->PersistentCommands[static_cast<int32>(Buffer)], GroupStart, bAllowRandom, Paired, OutSnapshot, bOutSkippedRandom);
		}

		Paired.Reset();
		Added += AppendLinearCommands(Field->ConstructionCommands[static_cast<int32>(EFieldCommandBuffer::GPUDebugBuffer)], GroupStart, bAllowRandom, Paired, OutSnapshot, bOutSkippedRandom);
		return Added;
	}

	/**
	 * Game thread. Copies the fields currently registered in World's physics field: persistent fields and the ones
	 * dispatched during the last frame, whichever field system sent them. An editor world that is not playing only
	 * holds construction fields.
	 */
	void CaptureWorldFields(const UWorld* World, const FPCGExTensorPhysicsFieldConfig& Config, FFieldSnapshot& OutSnapshot, TArray<FString>& OutNotes)
	{
		check(IsInGameThread());
		if (!World->PhysicsField) { return; }

		bool bSkippedRandom = false;
		AppendFieldComponentCommands(World->PhysicsField, 0, Config.bAllowRandomFields, OutSnapshot, bSkippedRandom);
		if (bSkippedRandom)
		{
			OutNotes.Add(TEXT("World Fields: a field containing a Random Vector node was left out; enable Allow Random Fields to sample it."));
		}
	}

	/** A private game world that field actors are copied into and played in. Destroyed with the scope. */
	struct FScratchPlayWorld
	{
		UWorld* World = nullptr;

		FScratchPlayWorld()
		{
			// A game world: UFieldSystemComponent only gets a physics state (and so only dispatches) in one.
			World = UWorld::CreateWorld(EWorldType::Game, false, MakeUniqueObjectName(GetTransientPackage(), UWorld::StaticClass(), TEXT("PCGExFieldCapture")));
			if (!World) { return; }

			FWorldContext& Context = GEngine->CreateNewWorldContext(EWorldType::Game);
			Context.SetCurrentWorld(World);
			World->InitializeActorsForPlay(FURL());

			// The world physics field is where every dispatched command lands. Unregistered, it only records.
			if (!World->PhysicsField) { World->PhysicsField = NewObject<UPhysicsFieldComponent>(World); }
		}

		~FScratchPlayWorld()
		{
			if (!World) { return; }
			GEngine->DestroyWorldContext(World);
			World->DestroyWorld(false);
		}

		void ClearRecorded() const
		{
			for (int32 Buffer = 0; Buffer < static_cast<int32>(EFieldCommandBuffer::NumFieldBuffers); Buffer++)
			{
				World->PhysicsField->TransientCommands[Buffer].Reset();
				World->PhysicsField->PersistentCommands[Buffer].Reset();
				World->PhysicsField->ConstructionCommands[Buffer].Reset();
			}
		}

		/** Moves the linear vector commands recorded since the last clear into the snapshot. Returns how many were new. */
		int32 TakeRecorded(const int32 ActorStart, const bool bAllowRandom, FFieldSnapshot& OutSnapshot, bool& bOutSkippedRandom) const
		{
			const int32 Added = AppendFieldComponentCommands(World->PhysicsField, ActorStart, bAllowRandom, OutSnapshot, bOutSkippedRandom);
			ClearRecorded();
			return Added;
		}
	};

	/**
	 * Game thread. Finds out what each actor sends to Chaos at play, without playing the level: a copy of the actor
	 * (same class, property values and transform) is spawned in a private game world, run through BeginPlay and
	 * ticked, and every linear vector field command it dispatches is added to OutSnapshot. The source actors and
	 * their world are not touched. OutNotes gets one line per actor that could not be copied or sent nothing.
	 */
	void CaptureActorsAtPlay(const TArray<const AActor*>& Actors, const FPCGExTensorPhysicsFieldConfig& Config, FFieldSnapshot& OutSnapshot, TArray<FString>& OutNotes)
	{
		check(IsInGameThread());
		if (Actors.IsEmpty()) { return; }

		const FScratchPlayWorld Scratch;
		if (!Scratch.World)
		{
			OutNotes.Add(TEXT("Could not create the private world that field actors are played in."));
			return;
		}

		for (const AActor* Source : Actors)
		{
			const FString Name = Source->GetActorNameOrLabel();
			const FTransform Transform = Source->GetActorTransform();

			FActorSpawnParameters Params;
			Params.Template = const_cast<AActor*>(Source); // copies the instance's property values and component settings
			Params.ObjectFlags |= RF_Transient;
			Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
			Params.bDeferConstruction = true;
			AActor* Copy = Scratch.World->SpawnActor(Source->GetClass(), &Transform, Params);
			if (!Copy)
			{
				OutNotes.Add(FString::Printf(TEXT("%s: could not be copied into the private play world."), *Name));
				continue;
			}

			Scratch.ClearRecorded();
			const int32 ActorStart = OutSnapshot.Commands.Num();
			bool bSkippedRandom = false;

			Copy->FinishSpawning(Transform, false);
			Copy->SetActorTransform(Transform); // the template's own root transform must not offset the copy
			Copy->DispatchBeginPlay();
			int32 Added = Scratch.TakeRecorded(ActorStart, Config.bAllowRandomFields, OutSnapshot, bSkippedRandom);

			// Tick the copy by hand (Event Tick and its latent actions such as Delay); the world itself is never ticked.
			// Two frames always, then one-second steps until a field shows up or the time is spent.
			float Played = 0;
			for (int32 Step = 0; IsValid(Copy) && (Step < 2 || (Added == 0 && Played < Config.MaxPlaySeconds)); Step++)
			{
				const float DeltaSeconds = Step < 2 ? 1.f / 30.f : 1.f;
				Played += DeltaSeconds;
				Scratch.World->DeltaTimeSeconds = DeltaSeconds;
				Scratch.World->GetLatentActionManager().BeginFrame();
				if (Copy->CanEverTick() && Copy->IsActorTickEnabled()) { Copy->Tick(DeltaSeconds); }
				else { Scratch.World->GetLatentActionManager().ProcessLatentActions(Copy, DeltaSeconds); }
				Added += Scratch.TakeRecorded(ActorStart, Config.bAllowRandomFields, OutSnapshot, bSkippedRandom);
			}

			if (bSkippedRandom)
			{
				OutNotes.Add(FString::Printf(TEXT("%s: a field containing a Random Vector node was left out; enable Allow Random Fields to sample it."), *Name));
			}
			else if (Added == 0)
			{
				OutNotes.Add(FString::Printf(TEXT("%s: sent no Linear Force or Linear Velocity vector field within %.1f s of play."), *Name, Played));
			}

			if (IsValid(Copy)) { Copy->Destroy(); }
		}
	}

	/**
	 * Game thread. Reads one actor reference per entry (soft object path or string) from AttributeName on every input,
	 * resolving each to an actor in World. Entries that are empty, unresolved, not actors or in another world are
	 * skipped with a warning naming the input index, entry index and value; a repeated actor is kept once.
	 * Returns false, after logging the error, when an input lacks the attribute or it has another type.
	 */
	bool ReadFieldActors(FPCGExContext* InContext, const UWorld* World, const FName AttributeName, TArray<const AActor*>& OutActors)
	{
		const TArray<FPCGTaggedData> Inputs = InContext->InputData.GetInputsByPin(SourceFieldActorsLabel);
		const FText AttributeText = FText::FromName(AttributeName);

		constexpr int32 MaxWarnings = 10; // per-entry warnings past this are only counted
		int32 NumWarnings = 0;
		auto Warn = [&](const FText& Message)
		{
			if (++NumWarnings <= MaxWarnings) { PCGE_LOG_C(Warning, GraphAndLog, InContext, Message); }
		};

		TSet<const AActor*> Seen;
		for (int32 InputIndex = 0; InputIndex < Inputs.Num(); InputIndex++)
		{
			const UPCGData* Data = Inputs[InputIndex].Data;
			if (!Data) { continue; }

			FPCGAttributePropertyInputSelector Selector;
			Selector.Update(AttributeName.ToString());
			const TUniquePtr<const IPCGAttributeAccessor> Accessor = PCGAttributeAccessorHelpers::CreateConstAccessor(Data, Selector, true);
			const TUniquePtr<const IPCGAttributeAccessorKeys> Keys = PCGAttributeAccessorHelpers::CreateConstKeys(Data, Selector);
			if (!Accessor || !Keys)
			{
				PCGE_LOG_C(Error, GraphAndLog, InContext, FText::Format(
					           LOCTEXT("MissingActorAttribute", "Field Actors input {0} has no attribute '{1}' (Actor Reference Attribute). It must hold one actor reference per entry, as a soft object path or a string."),
					           FText::AsNumber(InputIndex), AttributeText));
				return false;
			}

			const uint16 Type = Accessor->GetUnderlyingType();
			const bool bIsPath = Type == PCG::Private::MetadataTypes<FSoftObjectPath>::Id;
			if (!bIsPath && Type != PCG::Private::MetadataTypes<FString>::Id)
			{
				PCGE_LOG_C(Error, GraphAndLog, InContext, FText::Format(
					           LOCTEXT("WrongActorAttributeType", "Field Actors input {0}: attribute '{1}' is {2}; it must be a soft object path or a string."),
					           FText::AsNumber(InputIndex), AttributeText, StaticEnum<EPCGMetadataTypes>()->GetDisplayNameTextByValue(Type)));
				return false;
			}

			for (int32 Entry = 0; Entry < Keys->GetNum(); Entry++)
			{
				FSoftObjectPath Path;
				if (bIsPath) { Accessor->Get<FSoftObjectPath>(Path, Entry, *Keys); }
				else
				{
					FString String;
					Accessor->Get<FString>(String, Entry, *Keys);
					Path = FSoftObjectPath(String);
				}

				const FText Where = FText::Format(LOCTEXT("EntryLocation", "Field Actors input {0}, entry {1}"), FText::AsNumber(InputIndex), FText::AsNumber(Entry));
				const FText PathText = FText::FromString(Path.ToString());

				if (Path.IsNull())
				{
					Warn(FText::Format(LOCTEXT("EmptyActorReference", "{0}: '{1}' is empty. Skipped."), Where, AttributeText));
					continue;
				}

				const UObject* Object = Path.ResolveObject();
				if (!Object)
				{
					Warn(FText::Format(LOCTEXT("UnresolvedActorReference", "{0}: '{1}' does not resolve to a loaded object. Skipped."), Where, PathText));
					continue;
				}

				const AActor* Actor = Cast<AActor>(Object);
				if (!Actor)
				{
					Warn(FText::Format(LOCTEXT("NotAnActor", "{0}: '{1}' is a {2}, not an actor. Skipped."), Where, PathText, FText::FromString(Object->GetClass()->GetName())));
					continue;
				}

				if (Actor->GetWorld() != World)
				{
					Warn(FText::Format(LOCTEXT("OtherWorld", "{0}: actor '{1}' is in world '{2}', not in this PCG component's world '{3}'. Skipped."),
					                   Where, PathText, FText::FromString(GetNameSafe(Actor->GetWorld())), FText::FromString(GetNameSafe(World))));
					continue;
				}

				bool bAlreadySeen = false;
				Seen.Add(Actor, &bAlreadySeen);
				if (!bAlreadySeen) { OutActors.Add(Actor); } // a repeated reference is captured once
			}
		}

		if (NumWarnings > MaxWarnings)
		{
			PCGE_LOG_C(Warning, GraphAndLog, InContext, FText::Format(LOCTEXT("MoreWarnings", "{0} more Field Actors entries were skipped (warnings not shown)."), FText::AsNumber(NumWarnings - MaxWarnings)));
		}
		return true;
	}
}

PCGExTensor::FTensorSample FPCGExTensorPhysicsField::Sample(const int32 InSeedIndex, const FTransform& InProbe) const
{
	PCGExTensor::FTensorSample Result;
	if (!Snapshot) { return Result; }

	// No field reached the probe: Effectors stays 0, so samplers skip this tensor.
	FVector Sum = FVector::ZeroVector;
	const int32 Contributions = Snapshot->Evaluate(InProbe.GetLocation(), Sum);
	if (Contributions == 0) { return Result; }

	if (Config.bNormalize) { Sum = Sum.GetSafeNormal() * Config.NormalizedLength; }
	else { Sum *= Config.PotencyValue.Constant; }

	// Fields that cancel still count as influence: a zero vector with Effectors > 0 (and no NaN rotation).
	Result.DirectionAndSize = Sum;
	Result.Rotation = Sum.IsNearlyZero() ? FQuat::Identity : FRotationMatrix::MakeFromX(Sum.GetSafeNormal()).ToQuat();
	Result.Effectors = Contributions;
	Result.Weight = Config.TensorWeight;

	return Config.Mutations.Mutate(InProbe, Result);
}

bool UPCGExTensorPhysicsFieldFactory::CaptureFields(FPCGExContext* InContext)
{
	using namespace PCGExTensorPhysicsField;

	// The factory provider runs on the main thread; capture reads and spawns actors.
	if (!IsInGameThread())
	{
		PCGE_LOG_C(Error, GraphAndLog, InContext, FTEXT("Tensor : Physics Field must capture fields on the game thread."));
		return false;
	}

	const UWorld* World = InContext->GetWorld();
	if (!World)
	{
		PCGE_LOG_C(Error, GraphAndLog, InContext, FTEXT("Tensor : Physics Field has no world to read fields or resolve the Field Actors references in."));
		return false;
	}

	const TSharedPtr<FFieldSnapshot> NewSnapshot = MakeShared<FFieldSnapshot>();
	NewSnapshot->EvaluationTime = Config.EvaluationTime;
	NewSnapshot->MinContribution = Config.MinContribution;

	TArray<FString> Notes;

	const bool bUseWorldFields = Config.Source == EPCGExPhysicsFieldSource::WorldFields || (Config.Source == EPCGExPhysicsFieldSource::Auto && World->IsGameWorld());
	if (bUseWorldFields)
	{
		CaptureWorldFields(World, Config, *NewSnapshot, Notes);
	}
	else
	{
		if (Config.ActorReferenceAttribute.IsNone())
		{
			PCGE_LOG_C(Error, GraphAndLog, InContext, FTEXT("Actor Reference Attribute is None. Set the attribute on the Field Actors data that holds the actor references."));
			return false;
		}

		// With no actor on the pin, the tensor is valid and gives no samples.
		TArray<const AActor*> Actors;
		if (!ReadFieldActors(InContext, World, Config.ActorReferenceAttribute, Actors)) { return false; }
		CaptureActorsAtPlay(Actors, Config, *NewSnapshot, Notes);
	}

	// Diagnostics once per generation, never per probe.
	for (const FString& Note : Notes) { PCGE_LOG_C(Warning, GraphAndLog, InContext, FText::FromString(Note)); }

	Snapshot = NewSnapshot;
	return true;
}

PCGEX_TENSOR_BOILERPLATE(
	PhysicsField,
	{
	NewFactory->Config.Mutations = Mutations;
	NewFactory->Config.TensorWeight = TensorWeight;
	NewFactory->Config.PotencyValue.Constant = Potency;
	NewFactory->Config.PotencyValue.Input = EPCGExInputValueType::Constant;
	NewFactory->Config.WeightValue.Constant = 1;
	NewFactory->Config.WeightValue.Input = EPCGExInputValueType::Constant;
	NewFactory->Config.Source = Source;
	NewFactory->Config.ActorReferenceAttribute = ActorReferenceAttribute;
	NewFactory->Config.bNormalize = bNormalize;
	NewFactory->Config.NormalizedLength = NormalizedLength;
	NewFactory->Config.MinContribution = MinContribution;
	NewFactory->Config.EvaluationTime = EvaluationTime;
	NewFactory->Config.bAllowRandomFields = bAllowRandomFields;
	NewFactory->Config.MaxPlaySeconds = MaxPlaySeconds;
	if (!NewFactory->CaptureFields(InContext)) { return nullptr; }
	},
	{
	NewOperation->Snapshot = Snapshot;
	})

TArray<FPCGPinProperties> UPCGExCreateTensorPhysicsFieldSettings::InputPinProperties() const
{
	TArray<FPCGPinProperties> PinProperties = Super::InputPinProperties();
	if (Source != EPCGExPhysicsFieldSource::WorldFields)
	{
		PCGEX_PIN_ANY(PCGExTensorPhysicsField::SourceFieldActorsLabel, "Field system actors to sample: points or attribute sets with one actor reference per entry, in the Actor Reference Attribute. The node does not search the world for actors.", Required)
	}
	return PinProperties;
}

#undef LOCTEXT_NAMESPACE
#undef PCGEX_NAMESPACE
