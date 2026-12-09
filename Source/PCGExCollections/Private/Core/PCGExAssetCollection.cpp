// Copyright 2026 Timothé Lapetite and contributors
// Released under the MIT license https://opensource.org/license/MIT/

#include "Core/PCGExAssetCollection.h"
#include "Core/PCGExCollectionTags.h"
#include "Core/PCGExStagingBoundsModifier.h"
#include "PCGExCollectionsCustomVersion.h"

#include "PCGExLog.h"
#include "PCGExProperty.h"
#include "PCGExPropertySchemaAsset.h"
#include "StaticMeshResources.h"
#include "Algo/BinarySearch.h"
#include "Algo/RemoveIf.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "Helpers/PCGExArrayHelpers.h"
#include "Helpers/PCGExObjectNotifyHelpers.h"
#include "Helpers/PCGExRandomHelpers.h"
#include "Selectors/PCGExSelectorHelpers.h"
#include "UObject/Package.h"
#include "UObject/UnrealType.h"
#include "UObject/UObjectGlobals.h"

#if WITH_EDITOR
#include "Editor.h"
#include "ObjectTools.h"
#include "ScopedTransaction.h"
#include "AssetRegistry/AssetData.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "Core/PCGExCollectionHelpers.h"
#include "Engine/Level.h"
#include "HAL/IConsoleManager.h"
#include "Hash/Blake3.h"
#include "Helpers/PCGExCollectionStagingPipeline.h"
#include "Helpers/PCGExCollectionsHelpers.h"
#include "IAssetTools.h"
#include "Misc/ScopedSlowTask.h"
#include "Serialization/MemoryWriter.h"
#include "Serialization/ObjectAndNameAsStringProxyArchive.h"
#include "UObject/GCObjectScopeGuard.h"
#include "UObject/ICookInfo.h"
#include "UObject/Script.h"
#include "UObject/StructOnScope.h"
#endif

bool FPCGExEntryAccessResult::IsType(PCGExAssetCollection::FTypeId TypeId) const
{
	return Entry ? Entry->IsType(TypeId) : false;
}

double FPCGExEntryAccessResult::GetWeightNormalizer() const
{
	if (Pool)
	{
		return Pool->RawWeightSum;
	}

	// No pick produced this entry, so the honest denominator is the pool its host owns in full.
	if (!Host)
	{
		return 0;
	}

	const TSharedPtr<PCGExAssetCollection::FCache> Cache = const_cast<UPCGExAssetCollection*>(Host)->PinCache();
	return Cache && Cache->Main ? Cache->Main->RawWeightSum : 0;
}

#pragma region FPCGExAssetStagingData

bool FPCGExAssetStagingData::FindSocket(FName InName, const FPCGExSocket*& OutSocket) const
{
	for (const FPCGExSocket& Socket : Sockets)
	{
		if (Socket.SocketName == InName)
		{
			OutSocket = &Socket;
			return true;
		}
	}
	return false;
}

bool FPCGExAssetStagingData::FindSocket(FName InName, const FString& Tag, const FPCGExSocket*& OutSocket) const
{
	for (const FPCGExSocket& Socket : Sockets)
	{
		if (Socket.SocketName == InName && Socket.Tag == Tag)
		{
			OutSocket = &Socket;
			return true;
		}
	}
	return false;
}

#pragma endregion

namespace PCGExAssetCollection
{
	// Shared helper: sorts Order by Weights ascending, converts Weights to cumulative sums.
	// Used by both FMicroCache::BuildFromWeights() and FCategory::Compile().
	double CompileWeightedOrder(TArray<int32>& Weights, TArray<int32>& Order)
	{
		PCGExArrayHelpers::ArrayOfIndices(Order, Weights.Num());

		Order.Sort([&Weights](int32 A, int32 B)
		{
			return Weights[A] < Weights[B];
		});
		Weights.Sort([](int32 A, int32 B)
		{
			return A < B;
		});

		double WeightSum = 0;
		for (int32 i = 0; i < Weights.Num(); i++)
		{
			WeightSum += Weights[i];
			Weights[i] = static_cast<int32>(WeightSum);
		}
		return WeightSum;
	}

#pragma region FEntryIdBank

	void FEntryIdBank::Deposit(const uint32 InExactKey, const uint32 InLooseKey, const int32 InEntryId)
	{
		if (InEntryId == 0 || (InExactKey == 0 && InLooseKey == 0))
		{
			return;
		}

		const int32 DepositIndex = Deposits.Add(FDeposit{InEntryId, false});
		if (InExactKey != 0)
		{
			ExactToDeposits.FindOrAdd(InExactKey).Add(DepositIndex);
		}
		if (InLooseKey != 0)
		{
			LooseToDeposits.FindOrAdd(InLooseKey).Add(DepositIndex);
		}
	}

	void FEntryIdBank::Deposit(const UPCGExAssetCollection* InCollection, TFunctionRef<uint32(const FPCGExAssetCollectionEntry&, int32)> InKeyFunc)
	{
		if (!InCollection)
		{
			return;
		}
		InCollection->ForEachEntry([this, &InKeyFunc](const FPCGExAssetCollectionEntry* Entry, const int32 Index)
		{
			Deposit(InKeyFunc(*Entry, Index), 0, Entry->EntryId);
		});
	}

	int32 FEntryIdBank::ClaimExact(const uint32 InExactKey)
	{
		ensureMsgf(!bLooseClaimStarted, TEXT("FEntryIdBank: exact claims must all happen before the first loose claim."));

		if (InExactKey == 0)
		{
			return 0;
		}

		if (const TArray<int32>* Bucket = ExactToDeposits.Find(InExactKey))
		{
			for (const int32 DepositIndex : *Bucket)
			{
				FDeposit& D = Deposits[DepositIndex];
				if (!D.bClaimed)
				{
					D.bClaimed = true;
					return D.EntryId;
				}
			}
		}
		return 0;
	}

	int32 FEntryIdBank::ClaimLoose(const uint32 InLooseKey)
	{
		bLooseClaimStarted = true;

		if (InLooseKey == 0)
		{
			return 0;
		}

		if (const TArray<int32>* Bucket = LooseToDeposits.Find(InLooseKey))
		{
			for (const int32 DepositIndex : *Bucket)
			{
				FDeposit& D = Deposits[DepositIndex];
				if (!D.bClaimed)
				{
					D.bClaimed = true;
					return D.EntryId;
				}
			}
		}
		return 0;
	}

#pragma endregion

#pragma region FMicroCache

	int32 FMicroCache::GetPick(int32 Index, EPCGExIndexPickMode PickMode) const
	{
		switch (PickMode)
		{
		default:
		case EPCGExIndexPickMode::Ascending:
			return GetPickAscending(Index);
		case EPCGExIndexPickMode::Descending:
			return GetPickDescending(Index);
		case EPCGExIndexPickMode::WeightAscending:
			return GetPickWeightAscending(Index);
		case EPCGExIndexPickMode::WeightDescending:
			return GetPickWeightDescending(Index);
		}
	}

	int32 FMicroCache::GetPickAscending(int32 Index) const
	{
		return Order.IsValidIndex(Index) ? Index : -1;
	}

	int32 FMicroCache::GetPickDescending(int32 Index) const
	{
		return Order.IsValidIndex(Index) ? (Order.Num() - 1) - Index : -1;
	}

	int32 FMicroCache::GetPickWeightAscending(int32 Index) const
	{
		return Order.IsValidIndex(Index) ? Order[Index] : -1;
	}

	int32 FMicroCache::GetPickWeightDescending(int32 Index) const
	{
		return Order.IsValidIndex(Index) ? Order[(Order.Num() - 1) - Index] : -1;
	}

	int32 FMicroCache::GetPickRandom(int32 Seed) const
	{
		if (Order.IsEmpty())
		{
			return -1;
		}
		return Order[FRandomStream(Seed).RandRange(0, Order.Num() - 1)];
	}

	int32 FMicroCache::GetPickRandomWeighted(int32 Seed) const
	{
		if (Order.IsEmpty())
		{
			return -1;
		}

		const int32 Threshold = FRandomStream(Seed).RandRange(0, static_cast<int32>(WeightSum) - 1);
		// Weights is a sorted cumulative array after BuildFromWeights -- first bucket > Threshold.
		const int32 Pick = Algo::UpperBound(Weights, Threshold);
		return Order[FMath::Min(Pick, Order.Num() - 1)];
	}

	void FMicroCache::BuildFromWeights(TConstArrayView<int32> InWeights)
	{
		const int32 NumEntries = InWeights.Num();

		Weights.SetNumUninitialized(NumEntries);
		for (int32 i = 0; i < NumEntries; i++)
		{
			Weights[i] = InWeights[i] + 1; // +1 to ensure non-zero (Weight=0 entries are already excluded by Validate)
		}

		WeightSum = CompileWeightedOrder(Weights, Order);
	}

#pragma endregion

#pragma region FCategory

	int32 FCategory::GetPick(int32 Index, EPCGExIndexPickMode PickMode) const
	{
		switch (PickMode)
		{
		default:
		case EPCGExIndexPickMode::Ascending:
			return GetPickAscending(Index);
		case EPCGExIndexPickMode::Descending:
			return GetPickDescending(Index);
		case EPCGExIndexPickMode::WeightAscending:
			return GetPickWeightAscending(Index);
		case EPCGExIndexPickMode::WeightDescending:
			return GetPickWeightDescending(Index);
		}
	}

	int32 FCategory::GetPickAscending(int32 Index) const
	{
		return Indices.IsValidIndex(Index) ? Indices[Index] : -1;
	}

	int32 FCategory::GetPickDescending(int32 Index) const
	{
		return Indices.IsValidIndex(Index) ? Indices[(Indices.Num() - 1) - Index] : -1;
	}

	int32 FCategory::GetPickWeightAscending(int32 Index) const
	{
		return Order.IsValidIndex(Index) ? Indices[Order[Index]] : -1;
	}

	int32 FCategory::GetPickWeightDescending(int32 Index) const
	{
		return Order.IsValidIndex(Index) ? Indices[Order[(Order.Num() - 1) - Index]] : -1;
	}

	int32 FCategory::GetPickRandom(int32 Seed) const
	{
		if (Order.IsEmpty())
		{
			return -1;
		}
		return Indices[Order[FRandomStream(Seed).RandRange(0, Order.Num() - 1)]];
	}

	int32 FCategory::GetPickRandomWeighted(int32 Seed) const
	{
		if (Order.IsEmpty())
		{
			return -1;
		}
		const int32 Threshold = FRandomStream(Seed).RandRange(0, static_cast<int32>(WeightSum) - 1);
		// Weights is a sorted cumulative array after Compile -- first bucket > Threshold.
		const int32 Pick = Algo::UpperBound(Weights, Threshold);
		return Indices[Order[FMath::Min(Pick, Order.Num() - 1)]];
	}

	void FCategory::Reserve(int32 InNum)
	{
		Indices.Reserve(InNum);
		Weights.Reserve(InNum);
		Order.Reserve(InNum);
	}

	void FCategory::Shrink()
	{
		Indices.Shrink();
		Weights.Shrink();
		Order.Shrink();
	}

	void FCategory::RegisterEntry(int32 Index, const FPCGExAssetCollectionEntry* InEntry)
	{
		Entries.Add(InEntry);
		Indices.Add(Index);
		Weights.Add(InEntry->Weight + 1);
		RawWeightSum += InEntry->Weight;
	}

	void FCategory::Compile()
	{
		Shrink();
		WeightSum = CompileWeightedOrder(Weights, Order);
	}

#pragma endregion

#pragma region FCache

	FCache::FCache()
	{
		Main = MakeShared<FCategory>(NAME_None);
		Uncategorized = MakeShared<FCategory>(NAME_None);
	}

	// Every valid entry goes into Main. An entry with a Category additionally gets a named
	// sub-category slot (created on first encounter, dense index in CategoryNameToIndex); an
	// entry without one goes to Uncategorized, which is NOT name-addressable.
	void FCache::RegisterEntry(int32 Index, const FPCGExAssetCollectionEntry* InEntry)
	{
		check(InEntry);

		FPCGExAssetCollectionEntry* MutableEntry = const_cast<FPCGExAssetCollectionEntry*>(InEntry);
		FPCGExAssetStagingData& Staging = MutableEntry->Staging;

		if (const FPCGExStagingBoundsModifier* Modifier = Staging.BoundsStagingModifier.GetPtr<FPCGExStagingBoundsModifier>())
		{
			Staging.AlteredBounds = Modifier->ComputeAlteredBounds(Staging.Bounds);
		}
		else
		{
			Staging.AlteredBounds = Staging.Bounds;
		}

		// Once per entry, not per pool -- every entry registers into two pools below.
		MutableEntry->BuildMicroCache();

		Main->RegisterEntry(Index, InEntry);

		if (InEntry->Category.IsNone())
		{
			Uncategorized->RegisterEntry(Index, InEntry);
			return;
		}

		if (const int32* IdxPtr = CategoryNameToIndex.Find(InEntry->Category))
		{
			Categories[*IdxPtr]->RegisterEntry(Index, InEntry);
		}
		else
		{
			TSharedPtr<FCategory> Category = MakeShared<FCategory>(InEntry->Category);
			const int32 NewIdx = Categories.Add(Category);
			CategoryNameToIndex.Add(InEntry->Category, NewIdx);
			Category->RegisterEntry(Index, InEntry);
		}
	}

	void FCache::Compile()
	{
		Main->Compile();

		// No categorized entries means Uncategorized holds exactly Main's content: alias it and
		// drop the duplicate. Pool-pointer-keyed consumers (shared-data cache) dedupe for free.
		if (Categories.IsEmpty())
		{
			Uncategorized = Main;
			return;
		}

		Uncategorized->Compile();
		for (const TSharedPtr<FCategory>& Category : Categories)
		{
			Category->Compile();
		}
	}
#pragma endregion
}

#pragma region FPCGExAssetCollectionEntry

const FInstancedStruct* FPCGExAssetCollectionEntry::ResolvePropertySlot(
	const UPCGExAssetCollection* OwningCollection, const FName PropertyName, const UScriptStruct* RequiredType) const
{
	// Guard once here so a nameless enabled slot can never satisfy a NAME_None query.
	if (PropertyName.IsNone() || !RequiredType)
	{
		return nullptr;
	}

	if (const FInstancedStruct* Slot = PropertyOverrides.FindEnabledSlot(PropertyName, RequiredType))
	{
		return Slot;
	}

	return OwningCollection ? OwningCollection->ResolveCategoryPropertySlot(Category, PropertyName, RequiredType) : nullptr;
}

const FPCGExProperty* FPCGExAssetCollectionEntry::GetResolvedPropertyBase(const UPCGExAssetCollection* OwningCollection, FName PropertyName) const
{
	const FInstancedStruct* Slot = ResolvePropertySlot(OwningCollection, PropertyName, FPCGExProperty::StaticStruct());
	return Slot ? Slot->GetPtr<FPCGExProperty>() : nullptr;
}

const FPCGExFittingVariations& FPCGExAssetCollectionEntry::GetVariations(const UPCGExAssetCollection* ParentCollection) const
{
	if (VariationMode == EPCGExEntryVariationMode::Global || ParentCollection->GlobalVariationMode == EPCGExGlobalVariationRule::Overrule)
	{
		return ParentCollection->GlobalVariations;
	}

	if (VariationMode == EPCGExEntryVariationMode::None)
	{
		// Identity ranges, NOT a skip: Apply() must keep drawing from the random stream exactly
		// as a Local entry with default values would, so seed-dependent downstream results are
		// unaffected by the None/Local distinction.
		static const FPCGExFittingVariations IdentityVariations;
		return IdentityVariations;
	}

	return Variations;
}

const FPCGExLeanScaleToFitDetails* FPCGExAssetCollectionEntry::GetScaleToFitOverride(const UPCGExAssetCollection* ParentCollection) const
{
	if (ParentCollection && ParentCollection->GlobalScaleToFitMode == EPCGExGlobalVariationRule::Overrule)
	{
		return &ParentCollection->GlobalScaleToFit;
	}

	switch (ScaleToFitSource)
	{
	case EPCGExEntryVariationMode::Local:
		return &ScaleToFit;
	case EPCGExEntryVariationMode::Global:
		return ParentCollection ? &ParentCollection->GlobalScaleToFit : nullptr;
	default:
		return nullptr;
	}
}

const FPCGExLeanJustificationDetails* FPCGExAssetCollectionEntry::GetJustificationOverride(const UPCGExAssetCollection* ParentCollection) const
{
	if (ParentCollection && ParentCollection->GlobalJustificationMode == EPCGExGlobalVariationRule::Overrule)
	{
		return &ParentCollection->GlobalJustification;
	}

	switch (JustificationSource)
	{
	case EPCGExEntryVariationMode::Local:
		return &Justification;
	case EPCGExEntryVariationMode::Global:
		return ParentCollection ? &ParentCollection->GlobalJustification : nullptr;
	default:
		return nullptr;
	}
}

const FPCGExAssetGrammarDetails* FPCGExAssetCollectionEntry::GetEffectiveGrammar(const UPCGExAssetCollection* Host) const
{
	if (!bIsSubCollection)
	{
		// Leaf: Local vs Global, honoring collection-level Overrule.
		const bool bUseGlobal =
			GrammarSource == EPCGExEntryVariationMode::Global ||
			(Host && Host->GlobalGrammarMode == EPCGExGlobalVariationRule::Overrule);
		return bUseGlobal && Host ? &Host->GlobalAssetGrammar : &AssetGrammar;
	}

	// Subcollection: Inherit / Override / Flatten.
	if (!SubCollection)
	{
		return nullptr;
	}
	switch (SubGrammarMode)
	{
	case EPCGExGrammarSubCollectionMode::Inherit:
		return &SubCollection->SubCollectionGrammar;
	case EPCGExGrammarSubCollectionMode::Override:
		return &AssetGrammar;
	default: // Flatten -- no module emitted for the subcollection itself; leaves contribute directly.
		return nullptr;
	}
}

double FPCGExAssetCollectionEntry::GetGrammarSize(
	const UPCGExAssetCollection* Host,
	const EPCGExGrammarAxes Axis,
	FPCGExGrammarSizeCache* SizeCache) const
{
	const FPCGExGrammarSizeCacheKey CacheKey{this, Axis};
	if (SizeCache)
	{
		if (const double* CachedSize = SizeCache->Find(CacheKey))
		{
			return *CachedSize;
		}
	}

	const FPCGExAssetGrammarDetails* Resolved = GetEffectiveGrammar(Host);
	const double Size = !Resolved
		? 0.0
		: (bIsSubCollection
			? Resolved->GetSubCollectionSize(SubCollection, Axis, SizeCache)
			: Resolved->GetLeafSize(Staging.Bounds, Axis));

	if (SizeCache)
	{
		SizeCache->Add(CacheKey, Size);
	}
	return Size;
}

bool FPCGExAssetCollectionEntry::FixModuleInfos(
	const UPCGExAssetCollection* Host,
	FPCGSubdivisionSubmodule& OutModule,
	const EPCGExGrammarAxes Axis,
	FPCGExGrammarSizeCache* SizeCache) const
{
	const FPCGExAssetGrammarDetails* Resolved = GetEffectiveGrammar(Host);
	if (!Resolved)
	{
		return false;
	}
	return bIsSubCollection
		? Resolved->FixSubCollection(SubCollection, Axis, OutModule, SizeCache)
		: Resolved->FixLeaf(Staging.Bounds, Axis, OutModule);
}

#if WITH_EDITOR
void FPCGExAssetCollectionEntry::EDITOR_Sanitize()
{
	// Base implementation - override in derived classes
}
#endif

bool FPCGExAssetCollectionEntry::Validate(const UPCGExAssetCollection* ParentCollection)
{
	if (Weight <= 0)
	{
		return false;
	}

	if (bIsSubCollection)
	{
		if (!SubCollection)
		{
			return false;
		}
		SubCollection->LoadCache();
	}
	return true;
}

namespace PCGExAssetCollection
{
	int32 GetNestedPickSeed(const int32 InSeed)
	{
		// Negative salt: the micro pick salts with the point index, which never is.
		return PCGExRandomHelpers::GetSeed(InSeed, -1);
	}

	// Aggregate child entry extents per the collection's SubcollectionBoundsMode.
	// Children must have their Staging.Bounds already filled (caller ensures this via the
	// recursive pass before this runs). Invalid or zero-volume children are skipped.
	// Returned box is centered at origin -- center offsets are intentionally not aggregated.
	FBox AggregateSubcollectionBounds(const UPCGExAssetCollection* Child, EPCGExSubcollectionBoundsMode Mode)
	{
		if (!Child)
		{
			return FBox(ForceInit);
		}

		FVector UnionMin(FLT_MAX, FLT_MAX, FLT_MAX);
		FVector UnionMax(-FLT_MAX, -FLT_MAX, -FLT_MAX);
		FVector MaxExt = FVector::ZeroVector;
		FVector SumExt = FVector::ZeroVector;
		int32 Count = 0;
		FVector WeightedSumExt = FVector::ZeroVector;
		double TotalWeight = 0;

		Child->ForEachEntry([&](const FPCGExAssetCollectionEntry* Entry, int32 /*Idx*/)
		{
			if (!Entry)
			{
				return;
			}
			const FBox& ChildBox = Entry->Staging.Bounds;
			if (!ChildBox.IsValid)
			{
				return;
			}

			const FVector ChildExt = ChildBox.GetExtent();
			if (ChildExt.IsNearlyZero())
			{
				return;
			}

			UnionMin = UnionMin.ComponentMin(ChildBox.Min);
			UnionMax = UnionMax.ComponentMax(ChildBox.Max);
			MaxExt = MaxExt.ComponentMax(ChildExt);
			SumExt += ChildExt;
			Count++;

			const double W = PCGExCollections::Selectors::EntryEffectiveWeight(Entry);
			WeightedSumExt += ChildExt * W;
			TotalWeight += W;
		});

		if (Count == 0)
		{
			return FBox(ForceInit);
		}

		FVector Extents;
		switch (Mode)
		{
		default:
		case EPCGExSubcollectionBoundsMode::UnionAABB:
			// Reconstruct extents from the union min/max, centered at origin.
			Extents = (UnionMax - UnionMin) * 0.5;
			break;
		case EPCGExSubcollectionBoundsMode::MeanExtents:
			Extents = SumExt / static_cast<double>(Count);
			break;
		case EPCGExSubcollectionBoundsMode::WeightedMean:
			Extents = (TotalWeight > 0) ? WeightedSumExt / TotalWeight : (SumExt / static_cast<double>(Count));
			break;
		case EPCGExSubcollectionBoundsMode::MaxExtents:
			Extents = MaxExt;
			break;
		}

		return FBox(-Extents, Extents);
	}
}

void FPCGExAssetCollectionEntry::UpdateStaging(const UPCGExAssetCollection* OwningCollection, int32 InInternalIndex, bool bRecursive)
{
	Staging.InternalIndex = InInternalIndex;

	if (bIsSubCollection)
	{
		Staging.Bounds = FBox(ForceInit);
		if (SubCollection)
		{
			Staging.Path = FSoftObjectPath(SubCollection.GetPathName());
			if (bRecursive)
			{
				SubCollection->RebuildStagingData(true);
			}

			// Aggregate child bounds per the owning collection's policy. Children are now staged
			// (either because bRecursive ran them, or because they were already up-to-date).
			const EPCGExSubcollectionBoundsMode Mode = OwningCollection
				? OwningCollection->SubcollectionBoundsMode
				: EPCGExSubcollectionBoundsMode::UnionAABB;
			Staging.Bounds = PCGExAssetCollection::AggregateSubcollectionBounds(SubCollection, Mode);
		}
		else
		{
			Staging.Path = FSoftObjectPath{};
		}
	}
}

void FPCGExAssetCollectionEntry::PostUpdateStaging()
{
	// TODO : Update grammar values where relevant
}

void FPCGExAssetCollectionEntry::SetAssetPath(const FSoftObjectPath& InPath)
{
	// A new asset invalidates externally-authored staging content -- the authoring system
	// re-pins bAuthored on its next rebuild if it is still authoritative.
	Staging.bAuthored = false;
	Staging.Path = InPath;
}

void FPCGExAssetCollectionEntry::GetAssetPaths(TSet<FSoftObjectPath>& OutPaths) const
{
	// Skip empty/unset slots: a null staged path is never a loadable/cookable asset, and it would
	// otherwise pollute preload sets and the cook-dependency walk (mirrors EDITOR_GetSourceAssetPaths).
	if (Staging.Path.IsValid())
	{
		OutPaths.Emplace(Staging.Path);
	}
}

#if WITH_EDITOR
void FPCGExAssetCollectionEntry::EDITOR_GetSourceAssetPaths(TSet<FSoftObjectPath>& OutPaths) const
{
	// Default: the staged path is the source path for most entry types.
	// Types that bake into an embedded asset (e.g. level → exported data asset)
	// must override to advertise their external source reference instead.
	if (Staging.Path.IsValid())
	{
		OutPaths.Emplace(Staging.Path);
	}
}

void FPCGExAssetCollectionEntry::EDITOR_GetStagingLevelReads(TSet<FName>& OutLevelPackages) const
{
	if (bIsSubCollection)
	{
		return;
	}

	if (const FName WholeLevel = GetSourceLevelPath().GetLongPackageFName(); !WholeLevel.IsNone())
	{
		OutLevelPackages.Add(WholeLevel);
	}

	// An actor source path is a subobject of its map, OFPA included.
	TSet<FSoftObjectPath> SourcePaths;
	EDITOR_GetSourceAssetPaths(SourcePaths);
	for (const FSoftObjectPath& Path : SourcePaths)
	{
		if (Path.IsSubobject())
		{
			OutLevelPackages.Add(Path.GetLongPackageFName());
		}
	}
}

FSoftObjectPath FPCGExAssetCollectionEntry::EDITOR_GetThumbnailAssetPath() const
{
	// Live SubCollection ref, not Staging.Path: staging can lag a just-assigned reference.
	if (bIsSubCollection)
	{
		return SubCollection ? FSoftObjectPath(SubCollection.GetPathName()) : FSoftObjectPath();
	}
	return Staging.Path;
}

FString FPCGExAssetCollectionEntry::EDITOR_GetDisplayName() const
{
	return EDITOR_GetThumbnailAssetPath().GetAssetName();
}
#endif

void FPCGExAssetCollectionEntry::BuildMicroCache()
{
	MicroCache = nullptr;
}

void FPCGExAssetCollectionEntry::ClearManagedSockets()
{
	Staging.Sockets.SetNum(Algo::RemoveIf(Staging.Sockets, [](const FPCGExSocket& Socket)
	{
		return Socket.bManaged;
	}));
}

#pragma endregion

// All API methods follow the same pattern: pick from cache → if subcollection, recurse
// into it (using weighted random for the nested pick) → otherwise return entry + host.
// Tag-inheriting variants accumulate tags from the hierarchy as they recurse.
#pragma region API

FPCGExEntryAccessResult UPCGExAssetCollection::GetEntryAt(int32 Index) const
{
	FPCGExEntryAccessResult Result;

	const PCGExAssetCollection::FCache* ThisCache = const_cast<UPCGExAssetCollection*>(this)->LoadCache();
	const int32 Pick = ThisCache->Main->GetPick(Index, EPCGExIndexPickMode::Ascending);
	if (const FPCGExAssetCollectionEntry* Entry = GetEntryAtRawIndex(Pick))
	{
		Result.Entry = Entry;
		Result.Host = this;
		Result.Pool = ThisCache->Main.Get();
	}
	return Result;
}

int32 UPCGExAssetCollection::FindRawIndexByEntryId(const int32 InEntryId) const
{
	if (InEntryId == 0)
	{
		return INDEX_NONE;
	}

	const PCGExAssetCollection::FCache* ThisCache = const_cast<UPCGExAssetCollection*>(this)->LoadCache();
	const int32* RawIndex = ThisCache->EntryIdToRawIndex.Find(InEntryId);
	return RawIndex ? *RawIndex : INDEX_NONE;
}

FPCGExEntryAccessResult UPCGExAssetCollection::GetEntryRaw(int32 RawIndex) const
{
	FPCGExEntryAccessResult Result;

	if (const FPCGExAssetCollectionEntry* Entry = GetEntryAtRawIndex(RawIndex))
	{
		Result.Entry = Entry;
		Result.Host = this;
	}
	return Result;
}

void UPCGExAssetCollection::GetTypeGlobalsStructs(TArray<const UScriptStruct*>& OutStructs) const
{
	// Lineage-resolved: a derived type without its own registered block still answers its
	// ancestor's struct through the seam (GetTypeGlobalsInternal chains to Super), so that
	// is the block it provides.
	PCGExAssetCollection::FTypeInfo TypeInfo;
	if (PCGExAssetCollection::FTypeRegistry::Get().GetInfoResolved(GetTypeId(), TypeInfo) && TypeInfo.GlobalsStruct)
	{
		OutStructs.AddUnique(TypeInfo.GlobalsStruct);
	}
}

FPCGExEntryAccessResult UPCGExAssetCollection::GetEntry(int32 Index, int32 Seed, EPCGExIndexPickMode PickMode) const
{
	FPCGExEntryAccessResult Result;

	const PCGExAssetCollection::FCache* ThisCache = const_cast<UPCGExAssetCollection*>(this)->LoadCache();
	const int32 PickedIndex = ThisCache->Main->GetPick(Index, PickMode);
	const FPCGExAssetCollectionEntry* Entry = GetEntryAtRawIndex(PickedIndex);

	if (!Entry)
	{
		return Result;
	}

	if (Entry->HasValidSubCollection())
	{
		return Entry->GetSubCollectionPtr()->GetEntryWeightedRandom(PCGExAssetCollection::GetNestedPickSeed(Seed));
	}

	Result.Entry = Entry;
	Result.Host = this;
	Result.Pool = ThisCache->Main.Get();
	return Result;
}

FPCGExEntryAccessResult UPCGExAssetCollection::GetEntryRandom(int32 Seed) const
{
	FPCGExEntryAccessResult Result;

	const PCGExAssetCollection::FCache* ThisCache = const_cast<UPCGExAssetCollection*>(this)->LoadCache();
	const int32 PickedIndex = ThisCache->Main->GetPickRandom(Seed);
	const FPCGExAssetCollectionEntry* Entry = GetEntryAtRawIndex(PickedIndex);

	if (!Entry)
	{
		return Result;
	}

	if (Entry->HasValidSubCollection())
	{
		return Entry->GetSubCollectionPtr()->GetEntryRandom(PCGExAssetCollection::GetNestedPickSeed(Seed));
	}

	Result.Entry = Entry;
	Result.Host = this;
	Result.Pool = ThisCache->Main.Get();
	return Result;
}

FPCGExEntryAccessResult UPCGExAssetCollection::GetEntryWeightedRandom(int32 Seed) const
{
	FPCGExEntryAccessResult Result;

	const PCGExAssetCollection::FCache* ThisCache = const_cast<UPCGExAssetCollection*>(this)->LoadCache();
	const int32 PickedIndex = ThisCache->Main->GetPickRandomWeighted(Seed);
	const FPCGExAssetCollectionEntry* Entry = GetEntryAtRawIndex(PickedIndex);

	if (!Entry)
	{
		return Result;
	}

	if (Entry->HasValidSubCollection())
	{
		return Entry->GetSubCollectionPtr()->GetEntryWeightedRandom(PCGExAssetCollection::GetNestedPickSeed(Seed));
	}

	Result.Entry = Entry;
	Result.Host = this;
	Result.Pool = ThisCache->Main.Get();
	return Result;
}

// With tag inheritance

FPCGExEntryAccessResult UPCGExAssetCollection::GetEntryRaw(int32 RawIndex, uint8 TagInheritance, TSet<FName>& OutTags) const
{
	FPCGExEntryAccessResult Result;

	const FPCGExAssetCollectionEntry* Entry = GetEntryAtRawIndex(RawIndex);

	if (!Entry)
	{
		return Result;
	}

	if (Entry->HasValidSubCollection())
	{
		if (TagInheritance & static_cast<uint8>(EPCGExAssetTagInheritance::Collection))
		{
			PCGExCollections::Tags::AppendTags(*Entry, static_cast<uint8>(EPCGExAssetTagInheritance::Collection), this, OutTags);
		}
	}
	if (TagInheritance & static_cast<uint8>(EPCGExAssetTagInheritance::Asset))
	{
		PCGExCollections::Tags::AppendEntryTags(*Entry, this, OutTags);
	}

	Result.Entry = Entry;
	Result.Host = this;
	return Result;
}

FPCGExEntryAccessResult UPCGExAssetCollection::GetEntryWeightedRandom(int32 Seed, uint8 TagInheritance, TSet<FName>& OutTags) const
{
	FPCGExEntryAccessResult Result;

	const PCGExAssetCollection::FCache* ThisCache = const_cast<UPCGExAssetCollection*>(this)->LoadCache();
	const int32 PickedIndex = ThisCache->Main->GetPickRandomWeighted(Seed);
	const FPCGExAssetCollectionEntry* Entry = GetEntryAtRawIndex(PickedIndex);

	if (!Entry)
	{
		return Result;
	}

	if (Entry->HasValidSubCollection())
	{
		if (TagInheritance & static_cast<uint8>(EPCGExAssetTagInheritance::Hierarchy))
		{
			PCGExCollections::Tags::AppendEntryTags(*Entry, this, OutTags);
		}
		if (TagInheritance & static_cast<uint8>(EPCGExAssetTagInheritance::Collection))
		{
			PCGExCollections::Tags::AppendTags(*Entry, static_cast<uint8>(EPCGExAssetTagInheritance::Collection), this, OutTags);
		}
		return Entry->GetSubCollectionPtr()->GetEntryWeightedRandom(PCGExAssetCollection::GetNestedPickSeed(Seed), TagInheritance, OutTags);
	}

	if (TagInheritance & static_cast<uint8>(EPCGExAssetTagInheritance::Asset))
	{
		PCGExCollections::Tags::AppendEntryTags(*Entry, this, OutTags);
	}

	Result.Entry = Entry;
	Result.Host = this;
	Result.Pool = ThisCache->Main.Get();
	return Result;
}

#pragma endregion

#pragma region Cache

// Thread-safe lazy cache initialization. Read-lock fast path returns only a fresh cache;
// stale drops happen under the write lock (resetting the shared ptr under a read lock races
// concurrent readers on the control block).
PCGExAssetCollection::FCache* UPCGExAssetCollection::LoadCache()
{
	{
		FReadScopeLock ReadScopeLock(CacheLock);
		if (!bCacheNeedsRebuild && Cache)
		{
			return Cache.Get();
		}
	}

	{
		FWriteScopeLock WriteScopeLock(CacheLock);
		if (bCacheNeedsRebuild)
		{
			// Clearing the flag claims the rebuild -- a peer must not drop the cache this thread
			// is about to build.
			Cache.Reset();
			bCacheNeedsRebuild = false;
		}
		if (Cache)
		{
			return Cache.Get();
		}
	}

	// Outside the lock -- BuildCacheFromEntryPtrs takes the write lock itself (FRWLock is non-reentrant).
	BuildCache();

	FReadScopeLock ReadScopeLock(CacheLock);
	return Cache.Get();
}

TSharedPtr<PCGExAssetCollection::FCache> UPCGExAssetCollection::PinCache()
{
	LoadCache();
	FReadScopeLock ReadScopeLock(CacheLock);
	return Cache;
}

void UPCGExAssetCollection::PinCaches(TArray<TSharedPtr<PCGExAssetCollection::FCache>>& OutPins)
{
	const TSharedPtr<PCGExAssetCollection::FCache> Pinned = PinCache();
	if (!Pinned)
	{
		return;
	}

	OutPins.Add(Pinned);

	// FlatHosts is already transitive -- one flat pass pins the whole subcollection tree.
	for (UPCGExAssetCollection* Host : Pinned->FlatHosts)
	{
		if (Host && Host != this)
		{
			if (TSharedPtr<PCGExAssetCollection::FCache> SubPinned = Host->PinCache())
			{
				OutPins.Add(MoveTemp(SubPinned));
			}
		}
	}
}

void UPCGExAssetCollection::InvalidateCache()
{
	// Takes the write lock -- never call while holding CacheLock.
	FWriteScopeLock WriteScopeLock(CacheLock);
	Cache.Reset();
	bCacheNeedsRebuild = true;
}

void UPCGExAssetCollection::BuildCache()
{
	// Per-class implementation calls BuildCacheFromEntries(Entries)
}

#pragma endregion

void UPCGExAssetCollection::PostRename(UObject* OldOuter, const FName OldName)
{
	Super::PostRename(OldOuter, OldName);

#if WITH_EDITOR
	if (GetOutermost() != GetTransientPackage())
	{
		EDITOR_OnHostRelocated();
	}
#endif
}

void UPCGExAssetCollection::PostDuplicate(bool bDuplicateForPIE)
{
	Super::PostDuplicate(bDuplicateForPIE);

	// Duplicates get a new identity; PIE copies keep the same GUID
	if (!bDuplicateForPIE)
	{
#if WITH_EDITOR
		// A host's re-key already minted this one ahead (EDITOR_RekeyForHostDuplicate): keep it.
		if (bEDITOR_CollectionGUIDMintedAhead)
		{
			bEDITOR_CollectionGUIDMintedAhead = false;
		}
		else
		{
			EDITOR_PreviousCollectionGUID = CollectionGUID;
			CollectionGUID = GenerateNewGUID();
		}
#else
		CollectionGUID = GenerateNewGUID();
#endif
	}

#if WITH_EDITOR
	// PostLoad doesn't fire on duplicates, so any stale ImportOverrides on the source would
	// carry into the duplicate's first paint. PIE copies are transient -- skip the heal.
	if (!bDuplicateForPIE)
	{
		CollectionProperties.ReconcileImportOverrides();
	}

	EDITOR_SetDirty();
#endif
}

void UPCGExAssetCollection::PostEditImport()
{
	Super::PostEditImport();

	// Paste/import gets a new identity
	CollectionGUID = GenerateNewGUID();

#if WITH_EDITOR
	EDITOR_SetDirty();
#endif
}

#if WITH_EDITOR
uint32 UPCGExAssetCollection::EDITOR_RekeyForHostDuplicate()
{
	// Its own PostDuplicate already ran: the GUID in place is fresh.
	if (EDITOR_PreviousCollectionGUID != 0)
	{
		const uint32 PreviousGUID = EDITOR_PreviousCollectionGUID;
		EDITOR_PreviousCollectionGUID = 0;
		return PreviousGUID;
	}

	// Still pending: mint now, and have that PostDuplicate keep it.
	const uint32 PreviousGUID = CollectionGUID;
	CollectionGUID = GenerateNewGUID();
	bEDITOR_CollectionGUIDMintedAhead = true;
	return PreviousGUID;
}
#endif

#if WITH_EDITOR
namespace PCGExAssetCollectionMigration
{
	static constexpr int32 CurrentGrammarSchemaVersion = 1;
	static constexpr int32 CurrentFittingSchemaVersion = 1;

	/**
	 * Migrate one entry's variation mode from the always-on era (v0) to opt-in (v1).
	 *
	 * 'Local' was both the old default and the old delta-serialization baseline, so entries
	 * authored as Local never wrote the byte to disk and now load as None (the new default).
	 * Intent is recovered from the data itself: authored ranges mean Local, untouched ranges
	 * mean None. Global entries always serialized their byte and are left alone (their parked
	 * local values are kept too). Behaviorally lossless either way: GetVariations resolves
	 * None to identity ranges, which is exactly what a Local entry with default values was.
	 *
	 * Returns true if the entry was modified.
	 */
	bool MigrateEntryVariationsV0ToV1(FPCGExAssetCollectionEntry* Entry)
	{
		if (!Entry || Entry->VariationMode == EPCGExEntryVariationMode::Global)
		{
			return false;
		}

		static const FPCGExFittingVariations Defaults;
		const bool bIsDefault = FPCGExFittingVariations::StaticStruct()->CompareScriptStruct(&Entry->Variations, &Defaults, 0);

		const EPCGExEntryVariationMode Desired = bIsDefault ? EPCGExEntryVariationMode::None : EPCGExEntryVariationMode::Local;
		if (Entry->VariationMode == Desired)
		{
			return false;
		}

		Entry->VariationMode = Desired;
		return true;
	}

	// TODO: sparse storage for entry variations (FPCGExFittingVariations stays inline on every entry).
	// GetVariations() is the single read funnel, so consumers won't notice a storage change.

	/** Migrate one entry's grammar data from v0 to v1. Returns true if a downgrade warning
	 *  should be emitted for this entry (legacy Min/Max/Average on a leaf). */
	bool MigrateEntryGrammarV0ToV1(FPCGExAssetCollectionEntry* Entry)
	{
		if (!Entry)
		{
			return false;
		}

		bool bWarn = false;
		if (Entry->bIsSubCollection && Entry->SubGrammarMode == EPCGExGrammarSubCollectionMode::Override)
		{
			// Old Override stored its data in CollectionGrammar_DEPRECATED. Hoist it into AssetGrammar.
			Entry->AssetGrammar.MigrateFromLegacyCollectionGrammar(Entry->CollectionGrammar_DEPRECATED);
		}
		else if (!Entry->bIsSubCollection)
		{
			// Leaf: migrate AssetGrammar's internal _DEPRECATED fields.
			bWarn = Entry->AssetGrammar.MigrateFromV0Internal();
		}
		// Subcollection entries with Inherit/Flatten: nothing to migrate at the entry level --
		// the source data lives on the subcollection's own SubCollectionGrammar (migrated by
		// that collection's own PostLoad).
		return bWarn;
	}
}
#endif

void UPCGExAssetCollection::Serialize(FArchive& Ar)
{
	Ar.UsingCustomVersion(FPCGExCollectionsCustomVersion::GUID);

	Super::Serialize(Ar);

#if WITH_EDITORONLY_DATA
	if (Ar.IsLoading() && Ar.IsPersistent() && !Ar.IsTransacting())
	{
		LoadedCollectionsVersion = Ar.CustomVer(FPCGExCollectionsCustomVersion::GUID);
	}
#endif
}

void UPCGExAssetCollection::PreSave(const FObjectPreSaveContext ObjectSaveContext)
{
	{
#if WITH_EDITOR
		// The cooker reports any load made while it saves this package unless the load declares its type.
		FCookLoadScope CookLoadScope(GetCookLoadType());
#endif

		RunTypeStatesPreSave(ObjectSaveContext);

		ForEachEntry([this, ObjectSaveContext](FPCGExAssetCollectionEntry* Entry, int32)
		{
			if (Entry)
			{
				Entry->OnHostPreSave(this, ObjectSaveContext);
			}
		});
	}

	Super::PreSave(ObjectSaveContext);
}

void UPCGExAssetCollection::PostLoad()
{
	Super::PostLoad();

	// Per-entry migrations (see FPCGExAssetCollectionEntry::OnHostPostLoad).
	{
		bool bEntryRewritten = false;
		ForEachEntry([this, &bEntryRewritten](FPCGExAssetCollectionEntry* Entry, int32 /*Index*/)
		{
			if (Entry && Entry->OnHostPostLoad(this))
			{
				bEntryRewritten = true;
			}
		});
#if WITH_EDITOR
		if (bEntryRewritten)
		{
			(void)MarkPackageDirty();
		}
#endif
	}

#if WITH_EDITORONLY_DATA
	// Single-pipeline slot migration: the legacy StagingPipeline pointer becomes the first
	// element of the composable StagingPipelines array. Runs once; subsequent loads no-op.
	if (StagingPipeline_DEPRECATED)
	{
		StagingPipelines.Add(StagingPipeline_DEPRECATED);
		StagingPipeline_DEPRECATED = nullptr;
	}
#endif

#if WITH_EDITOR
	// Grammar schema migration, legacy packages only: a fresh collection also reads schema version 0.
	const bool bPreVersionedPackage = LoadedCollectionsVersion < FPCGExCollectionsCustomVersion::SchemaMigrationsGatedByCustomVersion;
	if (bPreVersionedPackage && GrammarSchemaVersion < PCGExAssetCollectionMigration::CurrentGrammarSchemaVersion)
	{
		int32 DowngradedEntries = 0;
		int32 DisabledEntries = 0;

		if (GlobalAssetGrammar.MigrateFromV0Internal())
		{
			DowngradedEntries++;
		}

		// SubCollectionGrammar is a new v1 field; its source data lives on the legacy CollectionGrammar slot.
		SubCollectionGrammar.MigrateFromLegacyCollectionGrammar(CollectionGrammar_DEPRECATED);

		ForEachEntry([&DowngradedEntries, &DisabledEntries](FPCGExAssetCollectionEntry* Entry, int32 /*Index*/)
		{
			if (PCGExAssetCollectionMigration::MigrateEntryGrammarV0ToV1(Entry))
			{
				DowngradedEntries++;
			}
			if (Entry && !Entry->bIsSubCollection && Entry->AssetGrammar.Axes == static_cast<uint8>(EPCGExGrammarAxes::None))
			{
				DisabledEntries++;
			}
		});

		if (DowngradedEntries > 0)
		{
			UE_LOG(LogPCGEx, Warning,
			       TEXT("[PCGEx] Grammar migration: %d entr%s in '%s' had legacy Min/Max/Average size mode -- downgraded to X-bounds. Review and reconfigure axes if needed."),
			       DowngradedEntries, DowngradedEntries == 1 ? TEXT("y") : TEXT("ies"), *GetName());
		}
		if (DisabledEntries > 0)
		{
			UE_LOG(LogPCGEx, Log,
			       TEXT("[PCGEx] Grammar migration: %d entr%s in '%s' had empty Symbol -- grammar disabled (Axes=None)."),
			       DisabledEntries, DisabledEntries == 1 ? TEXT("y") : TEXT("ies"), *GetName());
		}

		GrammarSchemaVersion = PCGExAssetCollectionMigration::CurrentGrammarSchemaVersion;

		(void)MarkPackageDirty();
	}

	// Entry variations opt-in migration (v0 -> v1), legacy packages only. VariationMode's default
	// flipped from Local to None; this pass recovers authored intent from the serialized data (see
	// MigrateEntryVariationsV0ToV1).
	if (bPreVersionedPackage && FittingSchemaVersion < PCGExAssetCollectionMigration::CurrentFittingSchemaVersion)
	{
		ForEachEntry([](FPCGExAssetCollectionEntry* Entry, int32 /*Index*/)
		{
			PCGExAssetCollectionMigration::MigrateEntryVariationsV0ToV1(Entry);
		});

		FittingSchemaVersion = PCGExAssetCollectionMigration::CurrentFittingSchemaVersion;

		(void)MarkPackageDirty();
	}
#endif

#if WITH_EDITOR
	// Self-heal HeaderId collisions saved to disk before the dedup pass landed (or introduced
	// later via copy-paste in a build that lacked the runtime fix). MarkPackageDirty only when
	// something actually changed, so clean assets stay clean on load.
	if (SyncPropertySchemaAndRemapEntries())
	{
		(void)MarkPackageDirty();
	}

	// Heal stale CollectionProperties.ImportOverrides at load time so the customization's
	// drift path doesn't have to fire mid-layout (which would leave the property tree's
	// child count stale until a refresh).
	if (CollectionProperties.ReconcileImportOverridesAtLoad())
	{
		(void)MarkPackageDirty();
	}

	// Rows are read by name and output through the schema-owned fields they mirror, and an import can
	// change both while this asset is unloaded. In place: a full sync here would drop the rows of an
	// import that failed to load.
	if (SyncPropertyOverridesInPlace())
	{
		(void)MarkPackageDirty();
	}

	// Re-staging stale entries is not done here: it lives in FPCGExCollectionsEditorModule::OnAssetLoaded,
	// with its sibling triggers.
#endif
}

void UPCGExAssetCollection::BeginDestroy()
{
	InvalidateCache();
	Super::BeginDestroy();
}

void UPCGExAssetCollection::RebuildStagingData(bool bRecursive)
{
	SyncEntryIds();

	ForEachEntry([this, bRecursive](FPCGExAssetCollectionEntry* InEntry, int32 i)
	{
		InEntry->UpdateStaging(this, i, bRecursive);
		InEntry->PostUpdateStaging();
	});
	InvalidateCache();
}

bool UPCGExAssetCollection::BuildCacheFromEntryPtrs(TConstArrayView<FPCGExAssetCollectionEntry*> InEntries)
{
	FWriteScopeLock WriteScopeLock(CacheLock);

	if (Cache)
	{
		return true;
	}

	Cache = MakeShared<PCGExAssetCollection::FCache>();
	bCacheNeedsRebuild = false;

	const int32 NumEntriesCount = InEntries.Num();
	Cache->Main->Reserve(NumEntriesCount);

	// Collect direct subcollection children while iterating entries. Recursion into their
	// FlatHosts is deferred to after the loop because LoadCache() on a sub-collection takes
	// its own CacheLock and we want to release the write path here before that happens.
	TSet<UPCGExAssetCollection*> DirectSubs;

	for (int32 i = 0; i < NumEntriesCount; i++)
	{
		FPCGExAssetCollectionEntry* Entry = InEntries[i];

		// Null = unset row in a heterogeneous collection. Skipped, but still consumes
		// raw index i so pointer-array order stays aligned with raw entry indices.
		if (!Entry)
		{
			continue;
		}

		if (Entry->EntryId != 0)
		{
			// FindOrAdd, not Add: copy-paste can leave duplicate ids until SyncEntryIds runs, and
			// first-seen-keeps-its-id is that function's contract too.
			Cache->EntryIdToRawIndex.FindOrAdd(Entry->EntryId, i);
		}

		if (!Entry->Validate(this))
		{
			continue;
		}

		Cache->RegisterEntry(i, Entry);

		if (Entry->HasValidSubCollection())
		{
			if (UPCGExAssetCollection* Sub = const_cast<UPCGExAssetCollection*>(Entry->GetSubCollectionPtr()))
			{
				if (Sub != this)
				{
					DirectSubs.Add(Sub);
				}
			}
		}
	}

	Cache->Compile();

	// Materialize FlatHosts: self + every transitively reachable subcollection, deduplicated.
	// Walks sub-collections via ForEachEntry (direct Entries array read -- no lock on the
	// sub-collection's cache). This avoids calling LoadCache() on sub-collections, which
	// could re-enter the cache build on a cycle (A→B→A) and deadlock on our own CacheLock.
	// Cycles are handled by the Visited set.
	TSet<UPCGExAssetCollection*> Visited;
	Visited.Add(this);
	Cache->FlatHosts.Add(this);

	TArray<UPCGExAssetCollection*> Stack;
	for (UPCGExAssetCollection* Sub : DirectSubs)
	{
		bool bAlreadyVisited = false;
		Visited.Add(Sub, &bAlreadyVisited);
		if (!bAlreadyVisited)
		{
			Stack.Add(Sub);
		}
	}

	while (!Stack.IsEmpty())
	{
		UPCGExAssetCollection* Current = Stack.Pop(EAllowShrinking::No);
		Cache->FlatHosts.Add(Current);

		Current->ForEachEntry([&Visited, &Stack](const FPCGExAssetCollectionEntry* E, int32 /*Idx*/)
		{
			if (!E || !E->HasValidSubCollection())
			{
				return;
			}
			if (UPCGExAssetCollection* Sub = const_cast<UPCGExAssetCollection*>(E->GetSubCollectionPtr()))
			{
				bool bAlreadyVisited = false;
				Visited.Add(Sub, &bAlreadyVisited);
				if (!bAlreadyVisited)
				{
					Stack.Add(Sub);
				}
			}
		});
	}

	return true;
}

bool UPCGExAssetCollection::SyncEntryIds()
{
	TSet<int32> SeenIds;
	SeenIds.Reserve(NumEntries());
	bool bAnyChanged = false;

	ForEachEntry([&SeenIds, &bAnyChanged](FPCGExAssetCollectionEntry* InEntry, int32 i)
	{
		// Copy-paste preserves the source's EntryId; without this catch, external references
		// (variant collections) would alias the duplicates. First-seen keeps its id.
		bool bAlreadySeen = false;
		if (InEntry->EntryId != 0)
		{
			SeenIds.Add(InEntry->EntryId, &bAlreadySeen);
		}
		if (InEntry->EntryId == 0 || bAlreadySeen)
		{
			do
			{
				InEntry->EntryId = GetTypeHash(FGuid::NewGuid());
			}
			while (InEntry->EntryId == 0 || SeenIds.Contains(InEntry->EntryId));
			SeenIds.Add(InEntry->EntryId);
			bAnyChanged = true;
		}
	});

	// The cache indexes ids (FCache::EntryIdToRawIndex); callers outside RebuildStagingData rely on this.
	if (bAnyChanged)
	{
		InvalidateCache();
	}
	return bAnyChanged;
}

void UPCGExAssetCollection::EDITOR_RegisterTrackingKeys(FPCGExContext* Context) const
{
	Context->EDITOR_TrackPath(this);
	ForEachEntry([Context](const FPCGExAssetCollectionEntry* InEntry, int32 i)
	{
		if (!InEntry->bIsSubCollection)
		{
			return;
		}
		if (const UPCGExAssetCollection* SubCollection = InEntry->GetSubCollectionPtr())
		{
			SubCollection->EDITOR_RegisterTrackingKeys(Context);
		}
	});
}

bool UPCGExAssetCollection::HasCircularDependency(const UPCGExAssetCollection* OtherCollection) const
{
	if (!OtherCollection)
	{
		return false;
	}
	if (OtherCollection == this)
	{
		return true;
	}

	// Seeded with this: callers may ask before the reference to OtherCollection exists, so the walk has no path back here to find.
	TSet<const UPCGExAssetCollection*> References;
	References.Add(this);
	return OtherCollection->HasCircularDependency(References);
}

bool UPCGExAssetCollection::HasCircularDependency(TSet<const UPCGExAssetCollection*>& InReferences) const
{
	// InReferences is the active recursion stack, not "ever visited." Pop on the way back
	// up so DAG diamonds (two siblings pointing to the same descendant) don't false-positive
	// as cycles -- caller's ClearSubCollection() on a false positive wipes valid entries.
	bool bAlreadyOnStack = false;
	InReferences.Add(this, &bAlreadyOnStack);
	if (bAlreadyOnStack)
	{
		return true;
	}

	bool bCircularDependency = false;
	ForEachEntry([&](const FPCGExAssetCollectionEntry* InEntry, int32 i)
	{
		if (bCircularDependency)
		{
			return;
		}
		// Skip leaf entries: a parked SubCollection ref is not a cycle edge.
		if (!InEntry->bIsSubCollection)
		{
			return;
		}
		if (const UPCGExAssetCollection* Other = InEntry->GetSubCollectionPtr())
		{
			bCircularDependency = Other->HasCircularDependency(InReferences);
		}
	});

	InReferences.Remove(this);
	return bCircularDependency;
}

namespace PCGExAssetCollectionWalk
{
	// The one entry walk behind GetAssetPaths and the cook walk; bSkipEditorOnly drops entries the cook writes without their asset.
	void WalkAssetPaths(const UPCGExAssetCollection* Collection, TSet<FSoftObjectPath>& OutPaths, const PCGExAssetCollection::ELoadingFlags Flags, const bool bSkipEditorOnly)
	{
		const bool bCollectionOnly = Flags == PCGExAssetCollection::ELoadingFlags::RecursiveCollectionsOnly;
		const bool bRecursive = bCollectionOnly || Flags == PCGExAssetCollection::ELoadingFlags::Recursive;

		Collection->ForEachEntry([&](const FPCGExAssetCollectionEntry* InEntry, int32)
		{
			if (InEntry->bIsSubCollection)
			{
				if (bRecursive && InEntry->SubCollection)
				{
					// "Collections only" skips this level's own assets; everything nested loads in full.
					WalkAssetPaths(InEntry->SubCollection, OutPaths, PCGExAssetCollection::ELoadingFlags::Recursive, bSkipEditorOnly);
				}
				return;
			}
			if (!bCollectionOnly && !(bSkipEditorOnly && InEntry->IsEditorOnly()))
			{
				InEntry->GetAssetPaths(OutPaths);
			}
		});
	}
}

void UPCGExAssetCollection::GetAssetPaths(TSet<FSoftObjectPath>& OutPaths, PCGExAssetCollection::ELoadingFlags Flags) const
{
	PCGExAssetCollectionWalk::WalkAssetPaths(this, OutPaths, Flags, /*bSkipEditorOnly=*/false);
}

void UPCGExAssetCollection::GatherPropertySoftObjectPaths(TSet<FSoftObjectPath>& OutPaths) const
{
	// Collection-level defaults, then every entry's and every category's rows. Shared by the
	// editor cook-dependency walk and runtime preloading -- every tier that can hold a soft
	// path must be represented here or packaged builds resolve it to null with no editor symptom.
	PCGExProperties::GatherSoftObjectPaths(CollectionProperties, OutPaths);
	ForEachPropertyRows([&OutPaths](const FPCGExPropertyOverrides& Rows)
	{
		PCGExProperties::GatherSoftObjectPaths(Rows, OutPaths);
	});
}

void UPCGExAssetCollection::GatherPropertyOutputDependencies(TSet<FSoftObjectPath>& OutPaths) const
{
	PCGExProperties::GatherOutputDependencies(CollectionProperties, OutPaths);
	ForEachPropertyRows([&OutPaths](const FPCGExPropertyOverrides& Rows)
	{
		PCGExProperties::GatherOutputDependencies(Rows, OutPaths);
	});
}

void UPCGExAssetCollection::ForEachPropertyRows(TFunctionRef<void(const FPCGExPropertyOverrides& Rows)> Visitor) const
{
	ForEachEntry([&Visitor](const FPCGExAssetCollectionEntry* Entry, int32 /*Idx*/)
	{
		Visitor(Entry->PropertyOverrides);
	});
	for (const FPCGExCategoryOverrides& Row : CategoryOverrides)
	{
		Visitor(Row.PropertyOverrides);
	}
}

void UPCGExAssetCollection::ForEachPropertyRows(TFunctionRef<void(FPCGExPropertyOverrides& Rows)> Visitor)
{
	ForEachEntry([&Visitor](FPCGExAssetCollectionEntry* Entry, int32 /*Idx*/)
	{
		Visitor(Entry->PropertyOverrides);
	});
	for (FPCGExCategoryOverrides& Row : CategoryOverrides)
	{
		Visitor(Row.PropertyOverrides);
	}
}

#if WITH_EDITOR
void UPCGExAssetCollection::GetCookDependencyAssetPaths(TSet<FSoftObjectPath>& OutPaths) const
{
	GatherCookAssetPaths(OutPaths);
	GatherPropertySoftObjectPaths(OutPaths);
}

bool UPCGExAssetCollection::IsCookedForRuntime() const
{
	return GetCookLoadType() == ECookLoadType::UsedInGame;
}

ECookLoadType UPCGExAssetCollection::GetCookLoadType() const
{
	switch (CookScope)
	{
	case EPCGExCollectionCookScope::Runtime:
		return ECookLoadType::UsedInGame;
	case EPCGExCollectionCookScope::EditorOnly:
		return ECookLoadType::EditorOnly;
	default:
		UE_LOG(LogPCGEx, Error, TEXT("'%s' has an unknown cook scope (%d); cooking it as runtime content."), *GetPathName(), static_cast<int32>(CookScope));
		return ECookLoadType::UsedInGame;
	}
}

void UPCGExAssetCollection::GatherCookAssetPaths(TSet<FSoftObjectPath>& OutPaths) const
{
	PCGExAssetCollectionWalk::WalkAssetPaths(this, OutPaths, PCGExAssetCollection::ELoadingFlags::Recursive, /*bSkipEditorOnly=*/true);
}
#endif

void UPCGExAssetCollection::RefreshCollectionPropertiesFromEntries(
	EPCGExSchemaMergePolicy Policy,
	TConstArrayView<FInstancedStruct> InheritedDefaults)
{
	// Source ordering (see header for full reasoning):
	//   1. InheritedDefaults (caller-computed common-ancestor view) -- wins under FirstWins.
	//   2. Per-entry contributors (each entry's enabled override slots).
	//   3. Existing CollectionProperties -- loses to both above; survives only for
	//      manual-only schema entries.
	SyncPropertySchemaAndRemapEntries();

	TArray<TArray<FInstancedStruct>> Sources;
	Sources.Reserve(2 + NumEntries());

	// Source #0: caller-supplied inherited defaults. Empty when the caller has no chain context
	// (manual collection rebuilds, etc.) -- in that case the merge falls through to contributors.
	if (!InheritedDefaults.IsEmpty())
	{
		Sources.Add(TArray<FInstancedStruct>(InheritedDefaults));
	}

	// One source per entry whose enabled overrides carry self-contained (name+type+value)
	// FInstancedStructs -- the same shape BuildSchema produces on the collection side, so
	// they double as schema declarations for the union.
	ForEachEntry([&Sources](const FPCGExAssetCollectionEntry* InEntry, int32 /*Idx*/)
	{
		if (!InEntry)
		{
			return;
		}
		TArray<FInstancedStruct> EntrySource;
		for (const FPCGExPropertyOverrideEntry& Slot : InEntry->PropertyOverrides.Overrides)
		{
			if (Slot.bEnabled && Slot.Value.IsValid())
			{
				EntrySource.Add(Slot.Value);
			}
		}
		if (!EntrySource.IsEmpty())
		{
			Sources.Add(MoveTemp(EntrySource));
		}
	});

	// Existing manual schema appended LAST -- loses on name collision under FirstWins, survives as
	// the sole source for properties no entry contributes.
	Sources.Add(CollectionProperties.BuildSchema());

	// Nothing authored anywhere: leave existing state untouched (avoids no-op churn).
	if (Sources.Num() == 1 && Sources.Last().IsEmpty())
	{
		return;
	}

	const PCGExProperties::FSchemaMergeResult MergeResult = PCGExProperties::MergeSchemas(Sources, Policy);
	PCGExProperties::LogSchemaConflicts(MergeResult, this);
	PCGExProperties::ApplyMergeResultToSchemas(CollectionProperties, MergeResult.Merged);

	// Overrides may have arrived from heterogenous sources (e.g. per-actor components whose
	// schemas had their own HeaderIds), so SyncToSchema's HeaderId match would miss and
	// reset values to defaults. Realign HeaderIds by name first.
	TArray<FInstancedStruct> CanonicalSchema = CollectionProperties.BuildSchema();

#if WITH_EDITOR
	TMap<FName, int32> CanonicalHeaderIdsByName;
	CanonicalHeaderIdsByName.Reserve(CanonicalSchema.Num());
	for (const FInstancedStruct& SchemaProp : CanonicalSchema)
	{
		if (const FPCGExProperty* P = SchemaProp.GetPtr<FPCGExProperty>())
		{
			if (P->HeaderId != 0 && !P->PropertyName.IsNone())
			{
				CanonicalHeaderIdsByName.Add(P->PropertyName, P->HeaderId);
			}
		}
	}
#endif

	ForEachEntry([&CanonicalSchema
#if WITH_EDITOR
			, &CanonicalHeaderIdsByName
#endif
		](FPCGExAssetCollectionEntry* InEntry, int32 /*Idx*/)
		{
			if (!InEntry)
			{
				return;
			}
#if WITH_EDITOR
			for (FPCGExPropertyOverrideEntry& Slot : InEntry->PropertyOverrides.Overrides)
			{
				if (FPCGExProperty* P = Slot.GetPropertyMutable())
				{
					if (const int32* CanonicalId = CanonicalHeaderIdsByName.Find(P->PropertyName))
					{
						P->HeaderId = *CanonicalId;
					}
				}
			}
#endif
			InEntry->PropertyOverrides.SyncToSchema(CanonicalSchema);
		});

#if WITH_EDITOR
	// Category rows are NOT schema contributors -- they can only refine a declared name -- but
	// they carry the same HeaderId binding and must be realigned the same way.
	for (FPCGExCategoryOverrides& Row : CategoryOverrides)
	{
		for (FPCGExPropertyOverrideEntry& Slot : Row.PropertyOverrides.Overrides)
		{
			if (FPCGExProperty* P = Slot.GetPropertyMutable())
			{
				if (const int32* CanonicalId = CanonicalHeaderIdsByName.Find(P->PropertyName))
				{
					P->HeaderId = *CanonicalId;
				}
			}
		}
	}
#endif
	SyncCategoryOverridesToSchema(CanonicalSchema);
}

bool UPCGExAssetCollection::SyncPropertySchemaAndRemapEntries()
{
	bool bRemapped = false;
	CollectionProperties.SyncAllSchemasAndRemap([this, &bRemapped](TConstArrayView<FPCGExHeaderIdRemap> Remaps)
	{
		bRemapped = true;
		ForEachPropertyRows([&Remaps](FPCGExPropertyOverrides& Rows)
		{
			Rows.ApplyHeaderIdRemap(Remaps);
		});
	});
	return bRemapped;
}

FPCGExCategoryOverrides* UPCGExAssetCollection::FindCategoryOverridesRow(const FName InCategory)
{
	return const_cast<FPCGExCategoryOverrides*>(static_cast<const UPCGExAssetCollection*>(this)->FindCategoryOverridesRow(InCategory));
}

const FPCGExCategoryOverrides* UPCGExAssetCollection::FindCategoryOverridesRow(const FName InCategory) const
{
	if (InCategory.IsNone())
	{
		return nullptr;
	}
	return CategoryOverrides.FindByPredicate(
		[InCategory](const FPCGExCategoryOverrides& Row) { return Row.Category == InCategory; });
}

const FInstancedStruct* UPCGExAssetCollection::ResolveCategoryPropertySlot(
	const FName InCategory, const FName PropertyName, const UScriptStruct* RequiredType) const
{
	if (PropertyName.IsNone() || !RequiredType)
	{
		return nullptr;
	}

	if (const FPCGExPropertyOverrides* Layer = FindCategoryOverrides(InCategory))
	{
		if (const FInstancedStruct* Slot = Layer->FindEnabledSlot(PropertyName, RequiredType))
		{
			return Slot;
		}
	}

	// GetPropertyByName, not FindByName: the latter ignores the schema's ImportOverrides.
	const FInstancedStruct* Default = CollectionProperties.GetPropertyByName(PropertyName);
	if (Default && Default->IsValid() && Default->GetScriptStruct()->IsChildOf(RequiredType))
	{
		return Default;
	}

	return nullptr;
}

void UPCGExAssetCollection::SyncCategoryOverridesToSchema(const TArray<FInstancedStruct>& Schema)
{
#if WITH_EDITOR
	// Editor-only: outside it SyncToSchema's identity maps are compiled out and every slot is
	// rebuilt from schema defaults with bEnabled=false, i.e. it would wipe authored rows.
	for (FPCGExCategoryOverrides& Row : CategoryOverrides)
	{
		Row.PropertyOverrides.SyncToSchema(Schema);
	}
#endif
}

#if WITH_EDITOR
void UPCGExAssetCollection::PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent)
{
	// Skip Interactive ticks: the sync + staging-rebuild chain below tears down the dragged
	// widget (breaking undo) and floods PCG with per-tick re-cooks. Super still propagates
	// the Interactive event for live preview.
	const EPropertyChangeType::Type ChangeType = PropertyChangedEvent.ChangeType;
	if (ChangeType == EPropertyChangeType::Interactive)
	{
		Super::PostEditChangeProperty(PropertyChangedEvent);
		return;
	}

	// Property-editor row copies. Duplicate (FPropertyNode::DuplicateArrayEntry) inserts the raw copy at Index and
	// deep-copies the Instanced subobjects of the element pushed to Index + 1; SyncEntryIds keeps the first id, so
	// Index + 1 is the copy. Paste imports with PPF_InstanceSubobjects: fresh subobjects, soft refs as they were.
	if (const FArrayProperty* EntriesProperty = FindEntriesProperty(GetClass()); EntriesProperty && PropertyChangedEvent.Property)
	{
		const int32 Index = PropertyChangedEvent.GetArrayIndex(EntriesProperty->GetName());
		if (ChangeType == EPropertyChangeType::Duplicate && PropertyChangedEvent.Property == EntriesProperty)
		{
			const FPCGExAssetCollectionEntry* Original = GetMutableEntryRaw(Index);
			FPCGExAssetCollectionEntry* Copy = GetMutableEntryRaw(Index + 1);
			const UScriptStruct* CopyStruct = EDITOR_GetEntryScriptStruct(Index + 1);

			// Only while it is still the engine's raw copy: same payload type, same id until SyncEntryIds.
			if (Original && Copy && CopyStruct == EDITOR_GetEntryScriptStruct(Index) && Copy->EntryId == Original->EntryId)
			{
				Copy->EntryId = 0;
				PCGExCollectionHelpers::DetachCopiedEntry(CopyStruct, Copy, Original, this);
			}
		}
		else if (ChangeType == EPropertyChangeType::ValueSet)
		{
			const FStructProperty* RowProperty = CastField<FStructProperty>(EntriesProperty->Inner);
			const FStructProperty* ValueProperty = CastField<FStructProperty>(PropertyChangedEvent.Property);
			const bool bRowReplaced = PropertyChangedEvent.Property == EntriesProperty->Inner
				|| (RowProperty && ValueProperty && ValueProperty->GetOwnerStruct() == RowProperty->Struct && ValueProperty->Struct == TBaseStructure<FInstancedStruct>::Get());

			// The pasted row is a copy: like a duplicate it takes a new id, so the clipboard's original keeps its own.
			FPCGExAssetCollectionEntry* Pasted = bRowReplaced ? GetMutableEntryRaw(Index) : nullptr;
			if (Pasted)
			{
				Pasted->EntryId = 0;
				PCGExCollectionHelpers::DetachCopiedEntry(EDITOR_GetEntryScriptStruct(Index), Pasted, nullptr, this);
			}
		}
	}

	// Default-to-structural is the safe bias; only a positive "leaf is an FPCGExProperty value
	// field" identification opts out, and array shape changes always force structural anyway.
	bool bIsValueOnlyLeafEdit = bEDITOR_RowValuesOnlyEdit;
	bool bIsStructuralSchemaChange = false;
	bool bIsSchemaValueLeafEdit = false;

	if (!bEDITOR_RowValuesOnlyEdit && PropertyChangedEvent.MemberProperty)
	{
		const FName PropName = PropertyChangedEvent.MemberProperty->GetFName();
		if (PropName == GET_MEMBER_NAME_CHECKED(UPCGExAssetCollection, CollectionProperties))
		{
			const bool bArrayShapeChange =
				ChangeType == EPropertyChangeType::ArrayAdd ||
				ChangeType == EPropertyChangeType::ArrayRemove ||
				ChangeType == EPropertyChangeType::ArrayClear ||
				ChangeType == EPropertyChangeType::ArrayMove ||
				ChangeType == EPropertyChangeType::Duplicate;

			// IsChildOf, not equality: plugin-registered FPCGExProperty subtypes must classify
			// the same way as built-in ones.
			const FProperty* LeafProperty = PropertyChangedEvent.Property;
			const UScriptStruct* LeafOwner = LeafProperty ? Cast<UScriptStruct>(LeafProperty->GetOwnerStruct()) : nullptr;
			const bool bLeafIsFPCGExPropertyValue = LeafOwner && LeafOwner->IsChildOf(FPCGExProperty::StaticStruct());

			bIsValueOnlyLeafEdit = !bArrayShapeChange && bLeafIsFPCGExPropertyValue;
			bIsStructuralSchemaChange = !bIsValueOnlyLeafEdit;
			bIsSchemaValueLeafEdit = bIsValueOnlyLeafEdit;
		}
		// Rows only refine already-declared names, so a value edit here can't alter the schema.
		// Shape changes still have to re-sync: EditFixedSize suppresses add/insert/delete/duplicate
		// and reset-to-default, but NOT paste, which can change both row count and slot types.
		else if (PropName == GET_MEMBER_NAME_CHECKED(UPCGExAssetCollection, CategoryOverrides))
		{
			const bool bArrayShapeChange =
				ChangeType == EPropertyChangeType::ArrayAdd ||
				ChangeType == EPropertyChangeType::ArrayRemove ||
				ChangeType == EPropertyChangeType::ArrayClear ||
				ChangeType == EPropertyChangeType::ArrayMove ||
				ChangeType == EPropertyChangeType::Duplicate;

			// A row's Tags set never shapes the schema: adding or removing a tag stays a value edit.
			const FProperty* LeafProperty = PropertyChangedEvent.Property;
			const bool bRowTagsEdit = LeafProperty
				&& LeafProperty->GetOwnerStruct() == FPCGExCategoryOverrides::StaticStruct()
				&& LeafProperty->GetFName() == GET_MEMBER_NAME_CHECKED(FPCGExCategoryOverrides, Tags);

			bIsValueOnlyLeafEdit = !bArrayShapeChange || bRowTagsEdit;
			bIsStructuralSchemaChange = !bIsValueOnlyLeafEdit;
		}
		// Programmatic / reflection edits that bypass the outer CollectionProperties UPROPERTY.
		else if (const UStruct* OwnerStruct = PropertyChangedEvent.MemberProperty->GetOwnerStruct();
			OwnerStruct == FPCGExPropertySchema::StaticStruct() || OwnerStruct == FPCGExPropertySchemaCollection::StaticStruct())
		{
			bIsStructuralSchemaChange = true;
		}
	}

	// Heavy O(N) work -- grammar context recovery, structural rebuild, circular-dep walk -- is
	// guarded on !bIsValueOnlyLeafEdit so a 1000-entry collection doesn't pay it for a single
	// property tweak. Cache invalidation + optional staging rebuild always run so downstream
	// consumers see fresh data regardless of which path we took.
	if (!bIsValueOnlyLeafEdit)
	{
		// Grammar context recovery: FPCGExAssetGrammarDetails is shared across leaf/subcollection
		// contexts; flipping bIsSubCollection can leave Size in the now-invalid enum subset -- snap back.
		GlobalAssetGrammar.ValidateContext(/*bIsSubCollection=*/false);
		SubCollectionGrammar.ValidateContext(/*bIsSubCollection=*/true);
		ForEachEntry([](FPCGExAssetCollectionEntry* Entry, int32 /*Index*/)
		{
			if (Entry)
			{
				Entry->AssetGrammar.ValidateContext(Entry->bIsSubCollection);
			}
		});
	}

	if (bIsStructuralSchemaChange)
	{
		SyncPropertyOverridesToEntries();
	}
	else if (bIsSchemaValueLeafEdit)
	{
		// A schema leaf can be a structural field (AllowedClass, Range, bounds) that entry and category rows
		// mirror, so they re-sync. SyncToSchema takes its fast path: no reallocation, and a value is only
		// rewritten to follow the choice it stands on.
		SyncPropertyOverridesToEntries();
	}

	(void)MarkPackageDirty();
	Super::PostEditChangeProperty(PropertyChangedEvent);

	if (!bIsValueOnlyLeafEdit)
	{
		// Sub-collection refs can only change on structural edits -- value-only edits can't create cycles.
		// Skip leaf entries: a parked ref (survives bIsSubCollection toggles) must not be cleared here.
		ForEachEntry([this](FPCGExAssetCollectionEntry* InEntry, int32 i)
		{
			if (!InEntry->bIsSubCollection)
			{
				return;
			}
			const UPCGExAssetCollection* Other = InEntry->GetSubCollectionPtr();
			if (Other && HasCircularDependency(Other))
			{
				UE_LOG(LogPCGEx, Error, TEXT("Prevented circular dependency trying to nest \"%s\" inside \"%s\""), *GetNameSafe(Other), *GetNameSafe(this));
				InEntry->ClearSubCollection();
			}
		});
	}

	EDITOR_SetDirty();

	if (!bSuppressStagingRebuild)
	{
		EDITOR_RebuildStagingData();
	}
}

const FPCGExPropertySchemaCollection* UPCGExAssetCollection::EDITOR_GetRowSchema() const
{
	return &CollectionProperties;
}

void UPCGExAssetCollection::EDITOR_ForEachPropertyRows(TFunctionRef<void(FPCGExPropertyOverrides& Rows, bool bIsImportLayer)> Visitor)
{
	Visitor(CollectionProperties.ImportOverrides, true);
	ForEachPropertyRows([&Visitor](FPCGExPropertyOverrides& Rows)
	{
		Visitor(Rows, false);
	});
}

void UPCGExAssetCollection::EDITOR_NotifyRowsChanged()
{
	// Through the virtual so subclasses react as to any edit. No member to name: the rows live in several.
	TGuardValue<bool> ValuesOnly(bEDITOR_RowValuesOnlyEdit, true);
	FPropertyChangedEvent Event(nullptr, EPropertyChangeType::ValueSet);
	PostEditChangeProperty(Event);
}

void UPCGExAssetCollection::EDITOR_OnImportedSchemaChanged(UPCGExPropertySchemaAsset* Asset)
{
	// The collection-level rows first, and only in place: entries resolve their defaults through them, and
	// reshaping that layer under a live panel is the schema customization's job (parked buffers).
	CollectionProperties.SyncImportOverridesInPlace();

	// Then the standard structural path: entry and category SyncToSchema, staging, view refresh.
	FPropertyChangedEvent Event(
		FindFProperty<FProperty>(UPCGExAssetCollection::StaticClass(), GET_MEMBER_NAME_CHECKED(UPCGExAssetCollection, CollectionProperties)),
		EPropertyChangeType::ValueSet);
	PostEditChangeProperty(Event);
}

bool UPCGExAssetCollection::EDITOR_ResolveInheritedValue(const FPCGExPropertyRowSite& Site, const FName PropertyName, FInstancedStruct& Out) const
{
	if (Site.bIsImportLayer)
	{
		return IPCGExPropertyRowHost::EDITOR_ResolveInheritedValue(Site, PropertyName, Out);
	}

	// A category row contributes no layer of its own; an entry row names its category. The site is a panel copy as
	// often as live storage, so the category is read off the view, never looked up in Entries.
	FName Category = NAME_None;
	if (Site.Outer.IsValid())
	{
		const UScriptStruct* OuterStruct = Site.Outer.GetScriptStruct();
		if (OuterStruct->IsChildOf(FPCGExAssetCollectionEntry::StaticStruct()))
		{
			Category = Site.Outer.Get<FPCGExAssetCollectionEntry>().Category;
		}
		else if (!OuterStruct->IsChildOf(FPCGExCategoryOverrides::StaticStruct()))
		{
			return IPCGExPropertyRowHost::EDITOR_ResolveInheritedValue(Site, PropertyName, Out);
		}
	}

	const FInstancedStruct* Slot = ResolveCategoryPropertySlot(Category, PropertyName, FPCGExProperty::StaticStruct());
	if (!Slot)
	{
		return false;
	}
	Out = *Slot;
	return true;
}

void UPCGExAssetCollection::SyncPropertyOverridesToEntries()
{
	// Remap must happen before the SyncToSchema loop below -- SyncToSchema's HeaderId index
	// aliases collided entries otherwise, and one side's authored values fall through to
	// schema defaults.
	SyncPropertySchemaAndRemapEntries();

	TArray<FInstancedStruct> Schema = CollectionProperties.BuildSchema();
	ForEachEntry([&Schema](FPCGExAssetCollectionEntry* InEntry, int32 i)
	{
		InEntry->PropertyOverrides.SyncToSchema(Schema);
	});
	SyncCategoryOverridesToSchema(Schema);
}

bool UPCGExAssetCollection::SyncPropertyOverridesInPlace()
{
	TArray<FPCGExPropertyResolved> Resolved;
	CollectionProperties.Resolve(Resolved);
	if (Resolved.IsEmpty())
	{
		return false;
	}

	// One cache for every row: a patched property's effective list is built once, not once per entry.
	FPCGExResolvedChoicesCache ChoicesCache;
	bool bChanged = false;
	ForEachPropertyRows([&Resolved, &ChoicesCache, &bChanged](FPCGExPropertyOverrides& Rows)
	{
		bChanged |= Rows.SyncInPlace(Resolved, &ChoicesCache);
	});
	return bChanged;
}

void UPCGExAssetCollection::EDITOR_CollectUsedCategories(TSet<FName>& OutCategories) const
{
	ForEachEntry([&OutCategories](const FPCGExAssetCollectionEntry* InEntry, int32 /*i*/)
	{
		if (InEntry && !InEntry->Category.IsNone())
		{
			OutCategories.Add(InEntry->Category);
		}
	});
}

FPCGExCategoryOverrides* UPCGExAssetCollection::EDITOR_FindCategoryOverridesRow(const FName InCategory)
{
	return FindCategoryOverridesRow(InCategory);
}

FPCGExCategoryOverrides* UPCGExAssetCollection::EDITOR_FindOrAddCategoryOverrides(const FName InCategory)
{
	if (InCategory.IsNone())
	{
		return nullptr;
	}

	for (FPCGExCategoryOverrides& Row : CategoryOverrides)
	{
		if (Row.Category == InCategory)
		{
			return &Row;
		}
	}

	FPCGExCategoryOverrides& Row = CategoryOverrides.Emplace_GetRef(InCategory);
	Row.PropertyOverrides.SyncToSchema(CollectionProperties.BuildSchema());
	return &Row;
}

bool UPCGExAssetCollection::EDITOR_RenameCategoryOverrides(const FName OldCategory, const FName NewCategory)
{
	if (OldCategory == NewCategory || OldCategory.IsNone() || NewCategory.IsNone())
	{
		return false;
	}

	const int32 SourceIdx = CategoryOverrides.IndexOfByPredicate(
		[OldCategory](const FPCGExCategoryOverrides& Row) { return Row.Category == OldCategory; });

	if (SourceIdx == INDEX_NONE)
	{
		return false;
	}

	const int32 DestIdx = CategoryOverrides.IndexOfByPredicate(
		[NewCategory](const FPCGExCategoryOverrides& Row) { return Row.Category == NewCategory; });

	// A destination that exists but authors nothing is a vacancy, not a conflict: rekey into it so
	// the source's values survive. Keyed on authored content, never on the row's mere presence.
	if (DestIdx == INDEX_NONE || !CategoryOverrides[DestIdx].HasAnyAuthored())
	{
		if (DestIdx != INDEX_NONE)
		{
			CategoryOverrides.RemoveAt(DestIdx);
		}
		const int32 MovedIdx = (DestIdx != INDEX_NONE && DestIdx < SourceIdx) ? SourceIdx - 1 : SourceIdx;
		CategoryOverrides[MovedIdx].Category = NewCategory;
		return true;
	}

	// Nothing lost = the destination already says it all, so absorbing the source is silent.
	const FString Lost = CategoryOverrides[DestIdx].DescribeCollisionLoss(CategoryOverrides[SourceIdx]);
	if (!Lost.IsEmpty())
	{
		UE_LOG(LogPCGEx, Warning,
		       TEXT("Merged category \"%s\" into existing \"%s\" in \"%s\": the destination row wins, so these were dropped. %s"),
		       *OldCategory.ToString(), *NewCategory.ToString(), *GetNameSafe(this), *Lost);
	}

	CategoryOverrides.RemoveAt(SourceIdx);
	return true;
}

int32 UPCGExAssetCollection::EDITOR_CleanupUnusedCategoryOverrides()
{
	TSet<FName> Used;
	EDITOR_CollectUsedCategories(Used);

	// Category-matches-no-entry is the ONLY criterion: an all-disabled row is what in-progress
	// authoring looks like, so removing on emptiness would delete exactly that.
	return CategoryOverrides.RemoveAll([&Used](const FPCGExCategoryOverrides& Row)
	{
		return Row.Category.IsNone() || !Used.Contains(Row.Category);
	});
}

bool UPCGExAssetCollection::EDITOR_RemoveCategoryOverrides(const FName InCategory)
{
	if (InCategory.IsNone())
	{
		return false;
	}
	return CategoryOverrides.RemoveAll([InCategory](const FPCGExCategoryOverrides& Row)
	{
		return Row.Category == InCategory;
	}) > 0;
}

bool UPCGExAssetCollection::EDITOR_HasAnyStagingPipeline() const
{
	for (const TObjectPtr<UPCGExCollectionStagingPipeline>& Pipeline : StagingPipelines)
	{
		if (Pipeline)
		{
			return true;
		}
	}
	return false;
}

namespace PCGExAssetCollectionDiag
{
	/** Turns "the rebuild dirties my collection and I changed nothing" into a named field. */
	bool bLogStagingChanges = false;
	FAutoConsoleVariableRef CVarLogStagingChanges(
		TEXT("pcgex.LogStagingChanges"),
		bLogStagingChanges,
		TEXT("Log which entry/property caused a collection staging rebuild to mark the package dirty."));

	/** Placeholder result means the difference lives in a nested or non-reflected member. */
	FString FindFirstDifferingProperty(const UScriptStruct* Struct, const void* A, const void* B)
	{
		for (TFieldIterator<FProperty> It(Struct); It; ++It)
		{
			if (const FProperty* Prop = *It; !Prop->Identical_InContainer(A, B, 0))
			{
				return Prop->GetName();
			}
		}
		return TEXT("<none reflected>");
	}
}

void UPCGExAssetCollection::EDITOR_DispatchPipelinePreRebuild()
{
	if (bEDITOR_PipelineDispatchGuard || IsRunningCookCommandlet() || !EDITOR_HasAnyStagingPipeline())
	{
		return;
	}

	// Session baseline for every owner path: hooks can mutate collection-level state the per-entry
	// diffs can't see, and EDITOR_FinalizeStagingRebuild diffs against this to tell.
	EDITOR_SnapshotForComparison(EDITOR_SessionPreState);

	// Undo snapshot up front: hooks may mutate entries before the per-entry Modify inside
	// EDITOR_RebuildEntryStaging. Modify(false): dirtying here would churn every pipeline-bearing
	// collection on every rebuild; the finalize tail diffs whole-object state instead.
	Modify(false);

	TGuardValue<bool> DispatchGuard(bEDITOR_PipelineDispatchGuard, true);
	FEditorScriptExecutionGuard ScriptGuard;

	for (UPCGExCollectionStagingPipeline* Pipeline : StagingPipelines)
	{
		if (!Pipeline)
		{
			continue;
		}
		TGuardValue<TObjectPtr<UPCGExAssetCollection>> TargetCollectionGuard(Pipeline->TargetCollection, this);
		TGuardValue<int32> TargetIndexGuard(Pipeline->TargetEntryIndex, INDEX_NONE);
		// After the target stamp: CreateContext overrides may read GetTargetCollection.
		Pipeline->EDITOR_BeginSession();
		Pipeline->OnPreRebuild(this);
	}
}

void UPCGExAssetCollection::EDITOR_DispatchPipelineEntry(int32 EntryIndex, bool bIsSubCollection)
{
	if (bEDITOR_PipelineDispatchGuard || IsRunningCookCommandlet() || !EDITOR_HasAnyStagingPipeline())
	{
		return;
	}

	TGuardValue<bool> DispatchGuard(bEDITOR_PipelineDispatchGuard, true);
	FEditorScriptExecutionGuard ScriptGuard;

	for (UPCGExCollectionStagingPipeline* Pipeline : StagingPipelines)
	{
		if (!Pipeline)
		{
			continue;
		}
		TGuardValue<TObjectPtr<UPCGExAssetCollection>> TargetCollectionGuard(Pipeline->TargetCollection, this);
		TGuardValue<int32> TargetIndexGuard(Pipeline->TargetEntryIndex, EntryIndex);
		Pipeline->OnProcessEntry(this, EntryIndex, bIsSubCollection);
	}
}

void UPCGExAssetCollection::EDITOR_DispatchPipelinePostRebuild(const bool bHasChanges)
{
	if (bEDITOR_PipelineDispatchGuard || IsRunningCookCommandlet() || !EDITOR_HasAnyStagingPipeline())
	{
		return;
	}

	TGuardValue<bool> DispatchGuard(bEDITOR_PipelineDispatchGuard, true);
	FEditorScriptExecutionGuard ScriptGuard;

	for (UPCGExCollectionStagingPipeline* Pipeline : StagingPipelines)
	{
		if (!Pipeline)
		{
			continue;
		}
		TGuardValue<TObjectPtr<UPCGExAssetCollection>> TargetCollectionGuard(Pipeline->TargetCollection, this);
		TGuardValue<int32> TargetIndexGuard(Pipeline->TargetEntryIndex, INDEX_NONE);
		Pipeline->OnPostRebuild(this, bHasChanges);
	}
}

void UPCGExAssetCollection::EDITOR_EndPipelineSession()
{
	// Only the level that began the session may end it: a rebuild nested inside a hook never
	// dispatched a pre hook, so it must not release the outer session's contexts or baseline.
	if (bEDITOR_PipelineDispatchGuard)
	{
		return;
	}

	EDITOR_SessionPreState.Empty();
	for (UPCGExCollectionStagingPipeline* Pipeline : StagingPipelines)
	{
		if (Pipeline)
		{
			Pipeline->EDITOR_EndSession();
		}
	}
}

bool UPCGExAssetCollection::EDITOR_SessionChangedSinceSnapshot()
{
	// No baseline (no pipeline, cooking) or a nested level: nothing this level can attribute to hooks.
	if (bEDITOR_PipelineDispatchGuard || EDITOR_SessionPreState.IsEmpty())
	{
		return false;
	}

	TArray<uint8> Now;
	EDITOR_SnapshotForComparison(Now);
	return Now != EDITOR_SessionPreState;
}

void UPCGExAssetCollection::EDITOR_CommitHookChanges()
{
	Modify(true);
	LastRebuiltUtc = FDateTime::UtcNow();
	InvalidateCache();
	(void)MarkPackageDirty();
	PCGExEditor::NotifyObjectChanged(this);
}

void UPCGExAssetCollection::EDITOR_FinalizeStagingRebuild(bool bHasChanges)
{
	// Suppressed like the batch path: an override that rebuilds this collection must not open a
	// nested session and release the live pipeline contexts.
	auto RunNativePost = [this]()
	{
		TGuardValue<int32> SuppressGuard(EDITOR_PostStagingRebuildSuppressDepth, EDITOR_PostStagingRebuildSuppressDepth + 1);
		EDITOR_OnPostStagingRebuild();
	};

	// Pre/entry hooks may have mutated collection-level state the entry diffs can't see.
	if (!bHasChanges && EDITOR_SessionChangedSinceSnapshot())
	{
		EDITOR_CommitHookChanges();
		bHasChanges = true;
	}

	if (bHasChanges)
	{
		// Native extension point first (actor component schema merges, shared-collection
		// compaction), then the pipeline so its OnPostRebuild operates on final state.
		RunNativePost();
		EDITOR_DispatchPipelinePostRebuild(true);

		// Content is final here -- persist the mosaic so it survives editor restarts.
		EDITOR_BakeThumbnailToPackage();
	}
	else
	{
		// Nothing changed: pipelines still get their post hook; the native post work and the bake would
		// dirty the package for nothing. A post-hook mutation promotes the session (native post runs last).
		EDITOR_DispatchPipelinePostRebuild(false);
		if (EDITOR_SessionChangedSinceSnapshot())
		{
			EDITOR_CommitHookChanges();
			RunNativePost();
			EDITOR_BakeThumbnailToPackage();
		}
	}

	EDITOR_EndPipelineSession();
}

void UPCGExAssetCollection::EDITOR_StampSchemaVersionsCurrent()
{
	GrammarSchemaVersion = PCGExAssetCollectionMigration::CurrentGrammarSchemaVersion;
	FittingSchemaVersion = PCGExAssetCollectionMigration::CurrentFittingSchemaVersion;
}

void UPCGExAssetCollection::EDITOR_BakeThumbnailToPackage()
{
	// Needs the editor engine + thumbnail manager, so no-op in commandlets/cooks; never render mid-GC.
	if (!GEditor || IsRunningCommandlet() || IsGarbageCollecting())
	{
		return;
	}

	// Empty collections render nothing (CanVisualizeAsset == false) -- leave the class icon.
	if (NumEntries() <= 0)
	{
		return;
	}

	// Cells resolve child paths through the asset registry; skip while its initial scan is in flight
	// so a load-time rebuild doesn't bake a half-resolved mosaic.
	const FAssetRegistryModule& AssetRegistryModule = FModuleManager::LoadModuleChecked<FAssetRegistryModule>("AssetRegistry");
	if (AssetRegistryModule.Get().IsLoadingAssets())
	{
		return;
	}

	UPackage* Package = GetOutermost();
	if (!Package || Package == GetTransientPackage())
	{
		return;
	}

	// Render via our renderer + CacheThumbnail into the package's (in-memory) thumbnail map.
	// This alone does NOT dirty the package, so without the MarkPackageDirty below a normal Save
	// never serializes the map (SaveThumbnails only runs for packages that actually get saved) --
	// the thumbnail would stay session-only. Only dirty when a thumbnail was actually produced.
	if (ThumbnailTools::GenerateThumbnailForObjectToSaveToDisk(this))
	{
		(void)MarkPackageDirty();
	}
}

void UPCGExAssetCollection::EDITOR_SnapshotForComparison(TArray<uint8>& OutBytes)
{
	OutBytes.Reset();

	FMemoryWriter Writer(OutBytes, /*bIsPersistent=*/true);

	// Refs as path strings: a reallocated pointer must not read as a content change. ArNoDelta
	// forces absolute state -- delta-vs-defaults elides the fields a hook is likeliest to reset.
	FObjectAndNameAsStringProxyArchive Ar(Writer, /*bInLoadIfFindFails=*/false);
	Ar.ArNoDelta = true;

	Serialize(Ar);
}

void UPCGExAssetCollection::EDITOR_RebuildStagingData()
{
	InvalidateCache();

	if (EDITOR_PostStagingRebuildSuppressDepth == 0)
	{
		EDITOR_DispatchPipelinePreRebuild();
		EDITOR_RunTypeStatesPreStaging();
	}

	// Same identity contract as the runtime RebuildStagingData: ids are settled before entries
	// re-stage. After pipeline pre-rebuild hooks, which may add or replace entries.
	const bool bIdsChanged = SyncEntryIds();

	// Dirty on actual change, not on "a rebuild ran" -- else every project-wide rebuild rewrites
	// every collection on disk. Undo snapshots happen per entry, so bailing here is safe.
	int32 NumChanged = EDITOR_SanitizeAndRebuildStagingData(/*bRecursive=*/ false);
	if (bIdsChanged)
	{
		NumChanged++;
	}

	// Hook-only mutations are caught by the finalize tail's session diff.
	const bool bHasChanges = NumChanged > 0;
	if (bHasChanges)
	{
		Modify(true);
		LastRebuiltUtc = FDateTime::UtcNow();
		(void)MarkPackageDirty();
		PCGExEditor::NotifyObjectChanged(this);
	}

	if (EDITOR_PostStagingRebuildSuppressDepth == 0)
	{
		EDITOR_FinalizeStagingRebuild(bHasChanges);
	}
}

void UPCGExAssetCollection::EDITOR_RebuildStagingData_Recursive()
{
	// Not RebuildStagingData(true): its recursion gives subcollections a bare runtime restage and never dirties them.
	UPCGExAssetCollection* Self = this;
	EDITOR_RebuildStagingData_Batch(MakeArrayView(&Self, 1), /*bIncludeSubCollections=*/ true);
}

#pragma region Staleness

namespace PCGExAssetCollectionFingerprint
{
	/** Adds an OFPA level's on-disk external actor packages: what ULevel::GetOnDiskExternalActorPackages lists,
	 *  minus its disk scan. False = the set can't be told right now, so neither can a digest over it. */
	bool AppendExternalActorPackages(const IAssetRegistry& AssetRegistry, const FName LevelPackage, const bool bActorSource, TSet<FName>& OutPackageNames)
	{
		TArray<FAssetData> PackageAssets;
		AssetRegistry.GetAssetsByPackageName(LevelPackage, PackageAssets, /*bIncludeOnlyOnDiskAssets=*/ true);

		const FTopLevelAssetPath WorldClassPath = UWorld::StaticClass()->GetClassPathName();
		const FAssetData* WorldAsset = PackageAssets.FindByPredicate([&WorldClassPath](const FAssetData& Asset)
		{
			return Asset.AssetClassPath == WorldClassPath;
		});

		if (!WorldAsset || !ULevel::GetIsLevelUsingExternalActorsFromAsset(*WorldAsset))
		{
			return true;
		}

		// World Partition: refused as a level source, so the map alone stands for it. An actor source is read
		// live from the open level, which no registry digest covers.
		if (ULevel::GetIsLevelPartitionedFromAsset(*WorldAsset))
		{
			return !bActorSource;
		}

		// A gathering registry can know the map and only part of its actor folder.
		if (AssetRegistry.IsGathering())
		{
			return false;
		}

		FARFilter Filter;
		Filter.bIncludeOnlyOnDiskAssets = true;
		Filter.bRecursivePaths = true;
		for (const FString& ExternalActorsPath : ULevel::GetExternalActorsPaths(LevelPackage.ToString()))
		{
			if (!ExternalActorsPath.IsEmpty())
			{
				Filter.PackagePaths.Add(FName(ExternalActorsPath));
			}
		}

		// Packages, not assets: a child actor shares its parent's package.
		AssetRegistry.EnumerateAssets(Filter, [&OutPackageNames](const FAssetData& ActorAsset)
		{
			OutPackageNames.Add(ActorAsset.PackageName);
			return true;
		});

		return true;
	}

	/** Folds the packages, plus the actor packages of the levels among them, into a digest. 0 = cannot determine. */
	uint64 Digest(const IAssetRegistry& AssetRegistry, TArray<FName>& PackageNames, const FName WholeLevel, const TArray<FName>& ActorLevels, const bool bLoadedMustMatch)
	{
		// An OFPA level saves each actor into its own package, so the map's hash alone misses actor-only edits.
		TSet<FName> ExternalPackageNames;
		if (PackageNames.Contains(WholeLevel) && !AppendExternalActorPackages(AssetRegistry, WholeLevel, /*bActorSource=*/ false, ExternalPackageNames))
		{
			return 0;
		}

		for (const FName& ActorLevel : ActorLevels)
		{
			if (!AppendExternalActorPackages(AssetRegistry, ActorLevel, /*bActorSource=*/ true, ExternalPackageNames))
			{
				return 0;
			}
		}

		PackageNames.Append(ExternalPackageNames.Array());

		// TSet order isn't stable between runs.
		PackageNames.Sort(FNameLexicalLess());

		FBlake3 Hasher;
		int32 NumResolved = 0;

		// Registry-cached from the package headers, so this loads nothing. One call, one registry lock for the set.
		const TArray<TOptional<FAssetPackageData>> PackageDatas = AssetRegistry.GetAssetPackageDatasCopy(PackageNames);

		for (int32 i = 0; i < PackageNames.Num(); i++)
		{
			// Zero = can't answer yet.
			const TOptional<FAssetPackageData>& PackageData = PackageDatas[i];
			if (!PackageData.IsSet() || PackageData->GetPackageSavedHash().IsZero())
			{
				continue;
			}

			if (bLoadedMustMatch)
			{
				// A loaded copy read from other bytes than the registry's (disk changed under it) is what got staged.
				const UPackage* Loaded = FindObjectFast<UPackage>(nullptr, PackageNames[i]);
				const FIoHash LoadedHash = Loaded ? Loaded->GetSavedHash() : FIoHash();
				if (!LoadedHash.IsZero() && LoadedHash != PackageData->GetPackageSavedHash())
				{
					return 0;
				}
			}

			// Name in the digest so dropping a source reads as a change, not "the rest still match".
			// UTF8, not TCHAR: sizeof(TCHAR) varies by platform and would churn the digest cross-OS.
			const FTCHARToUTF8 PackageNameUtf8(*PackageNames[i].ToString());
			Hasher.Update(MakeMemoryView(PackageNameUtf8.Get(), PackageNameUtf8.Length()));
			Hasher.Update(MakeMemoryView(PackageData->GetPackageSavedHash().GetBytes(), sizeof(FIoHash::ByteArray)));
			NumResolved++;
		}

		// All-or-nothing: a digest over a partially resolved set is indistinguishable from a real
		// change once the registry catches up. 0 = "cannot determine", never "unchanged".
		if (NumResolved != PackageNames.Num())
		{
			return 0;
		}

		uint64 Fingerprint = 0;
		const FBlake3Hash Result = Hasher.Finalize();
		static_assert(sizeof(Fingerprint) <= sizeof(FBlake3Hash::ByteArray), "Digest too small to fold into a fingerprint.");
		FMemory::Memcpy(&Fingerprint, Result.GetBytes(), sizeof(Fingerprint));

		// 0 is reserved for "no baseline".
		return Fingerprint != 0 ? Fingerprint : 1;
	}

	/** bLoadedMustMatch also answers 0 when a loaded source package no longer matches the registry: the caller
	 *  just staged from that copy and has no on-disk digest to claim. */
	uint64 Compute(const FPCGExAssetCollectionEntry* InEntry, UPCGExAssetCollection::FSourceFingerprintCache* Cache, const bool bLoadedMustMatch)
	{
		IAssetRegistry* AssetRegistry = IAssetRegistry::Get();
		if (!InEntry || InEntry->bIsSubCollection || !AssetRegistry)
		{
			return 0;
		}

		// Not Staging.Path -- for entries that bake in-place it points at the collection's own package.
		TSet<FSoftObjectPath> SourcePaths;
		InEntry->EDITOR_GetSourceAssetPaths(SourcePaths);

		// Levels the entry reads actors from: the one it sources whole, or the one an actor source lives in.
		const FName WholeLevel = InEntry->GetSourceLevelPath().GetLongPackageFName();
		TArray<FName> ActorLevels;

		// Package granularity: paths can share a package (Blueprint "_C") and the hash covers the file.
		TArray<FName> PackageNames;
		PackageNames.Reserve(SourcePaths.Num());
		for (const FSoftObjectPath& Path : SourcePaths)
		{
			const FName PackageName = Path.GetLongPackageFName();
			if (PackageName.IsNone())
			{
				continue;
			}

			PackageNames.AddUnique(PackageName);
			if (Path.IsSubobject() && PackageName != WholeLevel)
			{
				ActorLevels.AddUnique(PackageName);
			}
		}

		if (!Cache)
		{
			return Digest(*AssetRegistry, PackageNames, WholeLevel, ActorLevels, bLoadedMustMatch);
		}

		// The digest is a function of these inputs and of registry state, which a cache's scope holds still.
		// ':' and '|' can't appear in a package name.
		PackageNames.Sort(FNameLexicalLess());
		FString Key;
		for (const FName& PackageName : PackageNames)
		{
			PackageName.AppendString(Key);
			Key += PackageName == WholeLevel ? TEXT(":L|") : ActorLevels.Contains(PackageName) ? TEXT(":A|") : TEXT(":|");
		}
		if (bLoadedMustMatch)
		{
			Key += TEXT("M");
		}

		if (const uint64* Cached = Cache->ByInputs.Find(Key))
		{
			return *Cached;
		}

		const uint64 Fingerprint = Digest(*AssetRegistry, PackageNames, WholeLevel, ActorLevels, bLoadedMustMatch);
		Cache->ByInputs.Add(MoveTemp(Key), Fingerprint);
		return Fingerprint;
	}
}

uint64 UPCGExAssetCollection::EDITOR_ComputeEntrySourceFingerprint(const FPCGExAssetCollectionEntry* InEntry, FSourceFingerprintCache* Cache, const bool bLoadedMustMatch)
{
	return PCGExAssetCollectionFingerprint::Compute(InEntry, Cache, bLoadedMustMatch);
}

int32 UPCGExAssetCollection::EDITOR_RebuildStaleEntries()
{
	if (bSuppressStagingRebuild)
	{
		return 0;
	}

	// Stale identity by EntryId, not raw index: OnPreRebuild may add or remove entries before the batch.
	TSet<int32> StaleIds;
	FSourceFingerprintCache FingerprintCache;
	ForEachEntry([&StaleIds, &FingerprintCache](const FPCGExAssetCollectionEntry* InEntry, int32 /*i*/)
	{
		if (InEntry->bIsSubCollection)
		{
			return;
		}

		// No baseline -- treating it as stale would mass-rebuild the project on first load.
		if (InEntry->StagingSourceFingerprint == 0)
		{
			return;
		}

		const uint64 Current = EDITOR_ComputeEntrySourceFingerprint(InEntry, &FingerprintCache);

		// Not knowing isn't knowing it changed.
		if (Current == 0)
		{
			return;
		}

		if (Current != InEntry->StagingSourceFingerprint)
		{
			StaleIds.Add(InEntry->EntryId);
		}
	});

	if (StaleIds.IsEmpty())
	{
		return 0;
	}

	return EDITOR_RebuildEntriesStaging([&StaleIds](const FPCGExAssetCollectionEntry* InEntry)
	{
		return StaleIds.Contains(InEntry->EntryId);
	});
}

int32 UPCGExAssetCollection::EDITOR_RebuildEntriesStaging(TFunctionRef<bool(const FPCGExAssetCollectionEntry*)> Filter)
{
	if (bSuppressStagingRebuild)
	{
		return 0;
	}

	// No match, no session -- the pre-rebuild hooks would run for nothing.
	bool bAnyMatch = false;
	ForEachEntry([&Filter, &bAnyMatch](const FPCGExAssetCollectionEntry* InEntry, int32 /*i*/)
	{
		bAnyMatch = bAnyMatch || Filter(InEntry);
	});

	if (!bAnyMatch)
	{
		return 0;
	}

	EDITOR_DispatchPipelinePreRebuild();
	EDITOR_RunTypeStatesPreStaging();

	// Matched again after the hooks: OnPreRebuild may add or remove entries before the batch.
	TArray<int32> Indices;
	ForEachEntry([&Filter, &Indices](const FPCGExAssetCollectionEntry* InEntry, int32 i)
	{
		if (Filter(InEntry))
		{
			Indices.Add(i);
		}
	});

	int32 NumChanged = 0;
	{
		// Suppress per-entry post-rebuild hook firings; emit one tail call after the batch.
		TGuardValue<int32> SuppressGuard(EDITOR_PostStagingRebuildSuppressDepth, EDITOR_PostStagingRebuildSuppressDepth + 1);
		for (int32 Index : Indices)
		{
			if (EDITOR_RebuildEntryStaging(Index))
			{
				NumChanged++;
			}
		}
	}

	// The tail skips the native post work and the thumbnail bake itself when nothing changed.
	EDITOR_FinalizeStagingRebuild(NumChanged > 0);
	return NumChanged;
}

#pragma endregion

bool UPCGExAssetCollection::EDITOR_RestageEntryIfChanged(FPCGExAssetCollectionEntry* InEntry, int32 EntryIndex, bool bRecursive)
{
	if (!InEntry)
	{
		return false;
	}

	// Modify(false) snapshots for undo without dirtying -- dirty stays conditional on the diff.
	Modify(false);

	// Null for payload-less rows -- undiffable, so they report changed rather than skip.
	const UScriptStruct* EntryStruct = EDITOR_GetEntryScriptStruct(EntryIndex);

	FStructOnScope PreState;
	if (EntryStruct)
	{
		PreState.Initialize(EntryStruct);
		EntryStruct->CopyScriptStruct(PreState.GetStructMemory(), InEntry);
	}

	InEntry->EDITOR_Sanitize();
	InEntry->UpdateStaging(this, EntryIndex, bRecursive);
	InEntry->PostUpdateStaging();

	// Refresh even when staging is identical, or the entry re-reports stale on every load -- but
	// never clobber a good baseline with 0. The registry answers differently at different moments,
	// so 0 now and a real digest next pass makes the entry oscillate and dirty every rebuild.
	if (const uint64 Fingerprint = PCGExAssetCollectionFingerprint::Compute(InEntry, nullptr, /*bLoadedMustMatch=*/ true); Fingerprint != 0)
	{
		InEntry->StagingSourceFingerprint = Fingerprint;
	}

	EDITOR_DispatchPipelineEntry(EntryIndex, InEntry->bIsSubCollection);

	// Undiffable row: can't prove it unchanged, so report changed.
	if (!EntryStruct)
	{
		return true;
	}

	// PortFlags 0: exact comparison.
	if (EntryStruct->CompareScriptStruct(InEntry, PreState.GetStructMemory(), 0))
	{
		return false;
	}

	UE_CLOG(PCGExAssetCollectionDiag::bLogStagingChanges, LogPCGEx, Warning,
	        TEXT("[PCGEx] Rebuild changed '%s' entry %d -- first differing property: '%s'."),
	        *GetName(), EntryIndex,
	        *PCGExAssetCollectionDiag::FindFirstDifferingProperty(EntryStruct, InEntry, PreState.GetStructMemory()));

	return true;
}

bool UPCGExAssetCollection::EDITOR_RebuildEntryStaging(int32 EntryIndex)
{
	if (bSuppressStagingRebuild)
	{
		return false;
	}

	if (!IsValidIndex(EntryIndex))
	{
		return false;
	}

	// Hook-initiated restages (e.g. Blueprint RestageEntry called from a StagingPipeline hook)
	// must be finalize-quiet: the owning session fires EDITOR_FinalizeStagingRebuild once at
	// its own tail. Standalone calls keep full session semantics (pre-dispatch + finalize).
	TGuardValue<int32> HookSuppressGuard(
		EDITOR_PostStagingRebuildSuppressDepth,
		EDITOR_PostStagingRebuildSuppressDepth + (bEDITOR_PipelineDispatchGuard ? 1 : 0));

	// Direct single-entry sessions fire the pre hook themselves; batch loops (stale entries)
	// already fired it before suppressing.
	if (EDITOR_PostStagingRebuildSuppressDepth == 0)
	{
		EDITOR_DispatchPipelinePreRebuild();
		EDITOR_RunTypeStatesPreStaging();
	}

	bool bChanged = false;
	ForEachEntry([this, EntryIndex, &bChanged](FPCGExAssetCollectionEntry* InEntry, int32 i)
	{
		if (i != EntryIndex)
		{
			return;
		}
		bChanged = EDITOR_RestageEntryIfChanged(InEntry, i, false);
	});

	if (bChanged)
	{
		InvalidateCache();
		(void)MarkPackageDirty();
		PCGExEditor::NotifyObjectChanged(this);
	}
	if (EDITOR_PostStagingRebuildSuppressDepth == 0)
	{
		EDITOR_FinalizeStagingRebuild(bChanged);
	}
	return bChanged;
}

#pragma region Batch rebuild

namespace PCGExAssetCollectionRebuildOrder
{
	/** Visits what Collection's staging reads: its subcollection rows, then, unless bSubCollectionsOnly, the collections
	 *  its entries copy staging from. */
	void ForEachDependency(const UPCGExAssetCollection* Collection, const bool bSubCollectionsOnly, TFunctionRef<void(UPCGExAssetCollection*)> Visitor)
	{
		TArray<const UPCGExAssetCollection*> Sources;
		Collection->ForEachEntry([&Sources, &Visitor, bSubCollectionsOnly](const FPCGExAssetCollectionEntry* Entry, int32 /*Index*/)
		{
			if (!Entry)
			{
				return;
			}

			// The rows recursive staging follows: a ref parked on a toggled-off row is not one.
			if (Entry->HasValidSubCollection())
			{
				Visitor(const_cast<UPCGExAssetCollection*>(Entry->GetSubCollectionPtr()));
				return;
			}

			if (bSubCollectionsOnly)
			{
				return;
			}

			Sources.Reset();
			Entry->EDITOR_GetStagingSourceCollections(Sources);
			for (const UPCGExAssetCollection* Source : Sources)
			{
				if (Source)
				{
					Visitor(const_cast<UPCGExAssetCollection*>(Source));
				}
			}
		});
	}

	/** Adds every subcollection Root reaches, at any depth, to Scope. */
	void AddSubCollections(const UPCGExAssetCollection* Root, TSet<const UPCGExAssetCollection*>& Scope)
	{
		TSet<const UPCGExAssetCollection*> Visited;
		Visited.Add(Root);
		TArray<const UPCGExAssetCollection*> Stack;
		Stack.Add(Root);

		while (!Stack.IsEmpty())
		{
			const UPCGExAssetCollection* Current = Stack.Pop(EAllowShrinking::No);
			ForEachDependency(Current, /*bSubCollectionsOnly=*/ true, [&Visited, &Stack, &Scope](UPCGExAssetCollection* SubCollection)
			{
				bool bAlreadyVisited = false;
				Visited.Add(SubCollection, &bAlreadyVisited);
				if (!bAlreadyVisited)
				{
					Scope.Add(SubCollection);
					Stack.Add(SubCollection);
				}
			});
		}
	}

	/** Post-order walk over every dependency: a collection is listed after everything it reads. Lists only collections in
	 *  Scope and never enters one in Done. */
	struct FWalk
	{
		const TSet<const UPCGExAssetCollection*>& Scope;
		const TSet<const UPCGExAssetCollection*>* Done = nullptr;
		TSet<const UPCGExAssetCollection*> Visited;
		TArray<UPCGExAssetCollection*> Order;

		explicit FWalk(const TSet<const UPCGExAssetCollection*>& InScope, const TSet<const UPCGExAssetCollection*>* InDone = nullptr)
			: Scope(InScope), Done(InDone)
		{
		}

		void Visit(UPCGExAssetCollection* Collection)
		{
			bool bAlreadyVisited = false;
			Visited.Add(Collection, &bAlreadyVisited);
			if (bAlreadyVisited || (Done && Done->Contains(Collection)))
			{
				return;
			}

			VisitDependencies(Collection);
			if (Scope.Contains(Collection))
			{
				Order.Add(Collection);
			}
		}

		void VisitDependencies(const UPCGExAssetCollection* Collection)
		{
			ForEachDependency(Collection, /*bSubCollectionsOnly=*/ false, [this](UPCGExAssetCollection* Dependency)
			{
				Visit(Dependency);
			});
		}
	};

	FText RebuildingText(const UPCGExAssetCollection* Collection)
	{
		return FText::Format(NSLOCTEXT("PCGEx", "RebuildingCollection", "Rebuilding '{0}'..."), FText::FromString(Collection->GetName()));
	}

	/** One batch: each collection rebuilt at most once, plus once more when its own hooks added dependencies. */
	struct FBatchRun
	{
		FScopedSlowTask& SlowTask;
		const bool bIncludeSubCollections;
		TSet<const UPCGExAssetCollection*> Scope;
		TSet<const UPCGExAssetCollection*> Ordered;
		TSet<const UPCGExAssetCollection*> Done;
		TSet<const UPCGExAssetCollection*> Changed;
		UPCGExAssetCollection::FBatchRebuildResult Result;

		FBatchRun(FScopedSlowTask& InSlowTask, const TArray<UPCGExAssetCollection*>& InOrder, const bool bInIncludeSubCollections)
			: SlowTask(InSlowTask), bIncludeSubCollections(bInIncludeSubCollections)
		{
			for (const UPCGExAssetCollection* Collection : InOrder)
			{
				Scope.Add(Collection);
				Ordered.Add(Collection);
			}
			Result.NumCollections = InOrder.Num();
		}

		void Rebuild(UPCGExAssetCollection* Collection)
		{
			bool bAlreadyDone = false;
			Done.Add(Collection, &bAlreadyDone);
			if (bAlreadyDone)
			{
				return;
			}

			if (!Collection->EDITOR_CanBeModified())
			{
				Result.NumSkipped++;
				UE_LOG(LogPCGEx, Warning, TEXT("[PCGEx] Rebuild Staging: '%s' is read-only (cooked, or outside the writable folders) -- skipped."), *Collection->GetPathName());
				return;
			}

			RunSession(Collection);
			Result.NumRebuilt++;

			// Dependencies its pipeline hooks added: those first, then this collection again so it reads them.
			if (bIncludeSubCollections)
			{
				AddSubCollections(Collection, Scope);
			}

			FWalk Missing(Scope, &Done);
			Missing.VisitDependencies(Collection);
			if (Missing.Order.IsEmpty())
			{
				return;
			}

			const int32 NumRebuiltBefore = Result.NumRebuilt;
			for (UPCGExAssetCollection* Dependency : Missing.Order)
			{
				if (!Ordered.Contains(Dependency))
				{
					Result.NumCollections++;
				}
				SlowTask.EnterProgressFrame(0.0f, RebuildingText(Dependency));
				Rebuild(Dependency);
			}

			// Read-only dependencies kept their staging: nothing new to read.
			if (Result.NumRebuilt > NumRebuiltBefore)
			{
				RunSession(Collection);
			}
		}

		void RunSession(UPCGExAssetCollection* Collection)
		{
			const FDateTime PreviousRebuild = Collection->LastRebuiltUtc;
			Collection->EDITOR_RebuildStagingData();
			if (Collection->LastRebuiltUtc != PreviousRebuild)
			{
				Changed.Add(Collection);
			}
		}
	};
}

TArray<UPCGExAssetCollection*> UPCGExAssetCollection::EDITOR_GetRebuildOrder(TConstArrayView<UPCGExAssetCollection*> InCollections, const bool bIncludeSubCollections)
{
	TSet<const UPCGExAssetCollection*> Scope;
	for (const UPCGExAssetCollection* Collection : InCollections)
	{
		if (Collection)
		{
			Scope.Add(Collection);
		}
	}

	if (bIncludeSubCollections)
	{
		for (const UPCGExAssetCollection* Collection : InCollections)
		{
			if (Collection)
			{
				PCGExAssetCollectionRebuildOrder::AddSubCollections(Collection, Scope);
			}
		}
	}

	PCGExAssetCollectionRebuildOrder::FWalk Walk(Scope);
	for (UPCGExAssetCollection* Collection : InCollections)
	{
		if (Collection)
		{
			Walk.Visit(Collection);
		}
	}

	return MoveTemp(Walk.Order);
}

UPCGExAssetCollection::FBatchRebuildResult UPCGExAssetCollection::EDITOR_RebuildStagingData_Batch(TConstArrayView<UPCGExAssetCollection*> InCollections, const bool bIncludeSubCollections)
{
	const TArray<UPCGExAssetCollection*> Order = EDITOR_GetRebuildOrder(InCollections, bIncludeSubCollections);
	if (Order.IsEmpty())
	{
		return FBatchRebuildResult();
	}

	// The level releases below run garbage collections.
	TGCObjectsScopeGuard<UPCGExAssetCollection> KeepAlive(Order);

	// A level stays loaded until the last collection of the order that reads it is done.
	TMap<FName, int32> LastReader;
	for (int32 i = 0; i < Order.Num(); i++)
	{
		TSet<FName> Levels;
		Order[i]->ForEachEntry([&Levels](const FPCGExAssetCollectionEntry* Entry, int32 /*Index*/)
		{
			if (Entry)
			{
				Entry->EDITOR_GetStagingLevelReads(Levels);
			}
		});

		for (const FName& Level : Levels)
		{
			LastReader.Add(Level, i);
		}
	}

	FScopedSlowTask SlowTask(static_cast<float>(Order.Num()), NSLOCTEXT("PCGEx", "RebuildingCollections", "Rebuilding collection staging..."));
	SlowTask.MakeDialogDelayed(0.5f, /*bShowCancelButton=*/ true);

	PCGExAssetCollectionRebuildOrder::FBatchRun Run(SlowTask, Order, bIncludeSubCollections);

	for (int32 i = 0; i < Order.Num(); i++)
	{
		if (SlowTask.ShouldCancel())
		{
			Run.Result.bCancelled = true;
			break;
		}

		SlowTask.EnterProgressFrame(1.0f, PCGExAssetCollectionRebuildOrder::RebuildingText(Order[i]));
		Run.Rebuild(Order[i]);

		TSet<FName> Keep;
		for (const TPair<FName, int32>& Reader : LastReader)
		{
			if (Reader.Value > i)
			{
				Keep.Add(Reader.Key);
			}
		}
		PCGExCollections::FlushLevelReadReleases(&Keep);
	}

	// What was kept for a later reader, a cancel included.
	PCGExCollections::FlushLevelReadReleases();

	Run.Result.NumChanged = Run.Changed.Num();
	return Run.Result;
}

TArray<UPCGExAssetCollection*> UPCGExAssetCollection::EDITOR_LoadProjectCollections()
{
	const FAssetRegistryModule& AssetRegistryModule = FModuleManager::LoadModuleChecked<FAssetRegistryModule>("AssetRegistry");
	const IAssetRegistry& AssetRegistry = AssetRegistryModule.Get();

	FARFilter Filter;
	Filter.ClassPaths.Add(StaticClass()->GetClassPathName());
	Filter.bRecursiveClasses = true;

	TArray<FAssetData> AssetDataList;
	AssetRegistry.GetAssets(Filter, AssetDataList);

	TArray<UPCGExAssetCollection*> Collections;
	Collections.Reserve(AssetDataList.Num());
	{
		FScopedSlowTask LoadTask(static_cast<float>(AssetDataList.Num()), NSLOCTEXT("PCGEx", "LoadingCollections", "Loading collections..."));
		LoadTask.MakeDialogDelayed(0.5f);

		for (const FAssetData& AssetData : AssetDataList)
		{
			LoadTask.EnterProgressFrame(1.0f);
			if (UPCGExAssetCollection* Collection = Cast<UPCGExAssetCollection>(AssetData.GetAsset()))
			{
				Collections.Add(Collection);
			}
		}
	}

	return Collections;
}

void UPCGExAssetCollection::EDITOR_RebuildStagingData_Project()
{
	// The registry already lists every collection asset.
	const TArray<UPCGExAssetCollection*> Collections = EDITOR_LoadProjectCollections();
	EDITOR_RebuildStagingData_Batch(Collections, /*bIncludeSubCollections=*/ false);
}

bool UPCGExAssetCollection::EDITOR_CanBeModified() const
{
	// Nothing on disk to refuse.
	if (HasAnyFlags(RF_Transient) || GetPackage() == GetTransientPackage())
	{
		return true;
	}

	return EDITOR_CanBeModified(FAssetData(this, FAssetData::ECreationFlags::SkipAssetRegistryTagsGathering));
}

bool UPCGExAssetCollection::EDITOR_CanBeModified(const FAssetData& InAssetData)
{
	return !IAssetTools::Get().IsAssetReadOnly(InAssetData);
}

#pragma endregion

int32 UPCGExAssetCollection::EDITOR_SanitizeAndRebuildStagingData(bool bRecursive)
{
	int32 NumChanged = 0;
	ForEachEntry([this, bRecursive, &NumChanged](FPCGExAssetCollectionEntry* InEntry, int32 i)
	{
		if (EDITOR_RestageEntryIfChanged(InEntry, i, bRecursive))
		{
			NumChanged++;
		}
	});
	return NumChanged;
}

void UPCGExAssetCollection::EDITOR_AddBrowserSelectionTyped(const TArray<FAssetData>& InAssetData)
{
	FScopedTransaction Transaction(INVTEXT("Add Browser Selection to Collection"));
	Modify(true);

	// Partition: any collection asset (any type, not just the host's class) becomes a subcollection
	// entry; everything else goes to the type-specific EDITOR_AddBrowserSelectionInternal. GetAsset()
	// loads the package, fine for a user-driven editor action.
	TArray<FAssetData> RegularAssets;
	TArray<UPCGExAssetCollection*> SubCollectionAssets;
	RegularAssets.Reserve(InAssetData.Num());

	for (const FAssetData& AssetData : InAssetData)
	{
		UClass* AssetClass = AssetData.GetClass();
		if (!AssetClass || !AssetClass->IsChildOf(StaticClass()))
		{
			RegularAssets.Add(AssetData);
			continue;
		}

		if (UPCGExAssetCollection* Sub = Cast<UPCGExAssetCollection>(AssetData.GetAsset()))
		{
			SubCollectionAssets.Add(Sub);
			continue;
		}

		RegularAssets.Add(AssetData);
	}

	if (!SubCollectionAssets.IsEmpty())
	{
		EDITOR_AddSubCollectionEntries(SubCollectionAssets);
	}

	if (!RegularAssets.IsEmpty())
	{
		EDITOR_AddBrowserSelectionInternal(RegularAssets);
	}

	SyncPropertyOverridesToEntries();
	(void)MarkPackageDirty();
	FCoreUObjectDelegates::BroadcastOnObjectModified(this);
}

void UPCGExAssetCollection::EDITOR_AddSubCollectionEntries(const TArray<UPCGExAssetCollection*>& InSubCollections)
{
	if (InSubCollections.IsEmpty())
	{
		return;
	}

	// Reflection only grows the per-class Entries array; bIsSubCollection/SubCollection live on the
	// base struct, so the new element is written through a base pointer. Any collection type is accepted.
	const FArrayProperty* ArrayProp = FindEntriesProperty(GetClass());
	if (!ArrayProp)
	{
		return;
	}

	const FStructProperty* InnerProp = CastField<FStructProperty>(ArrayProp->Inner);
	if (!InnerProp || !InnerProp->Struct || !InnerProp->Struct->IsChildOf(FPCGExAssetCollectionEntry::StaticStruct()))
	{
		return;
	}

	void* ArrayData = ArrayProp->ContainerPtrToValuePtr<void>(this);
	FScriptArrayHelper ArrayHelper(ArrayProp, ArrayData);

	// Build a set of subcollections already referenced by existing subcollection entries
	// so drag-dropping the same asset twice doesn't create duplicates -- matches the
	// dedupe behavior of MeshCollection / ActorCollection / PCGDataAssetCollection's
	// EDITOR_AddBrowserSelectionInternal implementations.
	TSet<const UPCGExAssetCollection*> AlreadyReferenced;
	ForEachEntry([&AlreadyReferenced](const FPCGExAssetCollectionEntry* Entry, int32 /*Idx*/)
	{
		if (Entry->HasValidSubCollection())
		{
			AlreadyReferenced.Add(Entry->GetSubCollectionPtr());
		}
	});

	for (UPCGExAssetCollection* Sub : InSubCollections)
	{
		if (!Sub || Sub == this)
		{
			continue;
		}
		if (AlreadyReferenced.Contains(Sub))
		{
			continue;
		}
		if (HasCircularDependency(Sub))
		{
			continue;
		}

		const int32 NewIdx = ArrayHelper.AddValue();
		FPCGExAssetCollectionEntry* NewEntry = reinterpret_cast<FPCGExAssetCollectionEntry*>(ArrayHelper.GetRawPtr(NewIdx));
		NewEntry->bIsSubCollection = true;
		NewEntry->SubCollection = Sub;
		AlreadyReferenced.Add(Sub);
	}
}

void UPCGExAssetCollection::EDITOR_AddBrowserSelectionInternal(const TArray<FAssetData>& InAssetData)
{
	// Override in derived classes
}

const UScriptStruct* UPCGExAssetCollection::EDITOR_GetEntryScriptStruct(int32 RawIndex) const
{
	const FArrayProperty* ArrayProp = FindEntriesProperty(GetClass());
	const FStructProperty* InnerProp = ArrayProp ? CastField<FStructProperty>(ArrayProp->Inner) : nullptr;

	if (InnerProp && InnerProp->Struct && InnerProp->Struct->IsChildOf(FPCGExAssetCollectionEntry::StaticStruct()))
	{
		return InnerProp->Struct;
	}

	return nullptr;
}

FPCGExAssetCollectionEntry* UPCGExAssetCollection::EDITOR_AddEntry(const UScriptStruct* EntryStruct)
{
	return AddEntryOfType(EntryStruct);
}
#endif

const FArrayProperty* UPCGExAssetCollection::FindEntriesProperty(const UClass* InClass)
{
	return InClass ? CastField<FArrayProperty>(InClass->FindPropertyByName(PCGExAssetCollection::EntriesPropertyName)) : nullptr;
}

FPCGExAssetCollectionEntry* UPCGExAssetCollection::AddEntryOfType(const UScriptStruct* EntryStruct)
{
	const FArrayProperty* ArrayProp = FindEntriesProperty(GetClass());
	const FStructProperty* InnerProp = ArrayProp ? CastField<FStructProperty>(ArrayProp->Inner) : nullptr;

	if (!InnerProp || !InnerProp->Struct || !InnerProp->Struct->IsChildOf(FPCGExAssetCollectionEntry::StaticStruct()))
	{
		return nullptr;
	}

	// Requests for a BASE of the native type are honored: the element is created native and
	// the caller copies the base portion (how subcollection rows transfer in).
	if (EntryStruct && !InnerProp->Struct->IsChildOf(EntryStruct))
	{
		return nullptr;
	}

	void* ArrayData = ArrayProp->ContainerPtrToValuePtr<void>(this);
	FScriptArrayHelper ArrayHelper(ArrayProp, ArrayData);
	const int32 NewIndex = ArrayHelper.AddValue();
	return reinterpret_cast<FPCGExAssetCollectionEntry*>(ArrayHelper.GetRawPtr(NewIndex));
}
