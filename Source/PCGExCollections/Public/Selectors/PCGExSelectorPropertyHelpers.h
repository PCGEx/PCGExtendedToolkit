// Copyright 2026 Timothé Lapetite and contributors
// Released under the MIT license https://opensource.org/license/MIT/

#pragma once

#include "CoreMinimal.h"
#include "PCGExProperty.h"
#include "PCGExPropertyTypes.h"
#include "Core/PCGExAssetCollection.h"
#include "Core/PCGExAssetCollectionProperties.h"
#include "Selectors/PCGExSelectorRangeTypes.h"
#include "Utils/PCGExCurveLookup.h"

/**
 * Entry-property reads shared by the selectors that match per-point values against collection properties.
 * Header-only, and it pulls the property headers in: include it from the .cpp files that build shared data,
 * never from another header.
 */
namespace PCGExCollections::Selectors
{
	// Range widths and distances span many orders of magnitude (0..1 against world scale), so an absolute epsilon
	// either lumps different values together or never fires. The floor only covers an exact 0.
	constexpr double TieRelEpsilon = 1e-9;
	constexpr double TieAbsFloor = 1e-12;

	/** Tolerance within which a value ties with Smallest, the smallest one seen. */
	FORCEINLINE double RelativeTieTolerance(const double Smallest)
	{
		return FMath::Max(Smallest * TieRelEpsilon, TieAbsFloor);
	}

	/** Declared metadata type of a collection property; Unknown when the schema has none by that name. */
	inline EPCGMetadataTypes ResolvePropertyType(const UPCGExAssetCollection* Collection, const FName PropertyName)
	{
		if (!Collection || PropertyName.IsNone())
		{
			return EPCGMetadataTypes::Unknown;
		}
		const FInstancedStruct* PropStruct = Collection->CollectionProperties.GetPropertyByName(PropertyName);
		const FPCGExProperty* Base = PropStruct ? PropStruct->GetPtr<FPCGExProperty>() : nullptr;
		return Base ? Base->GetOutputType() : EPCGMetadataTypes::Unknown;
	}

	/**
	 * An entry's range, ordered (OutMin <= OutMax). TwoNumerics reads MinName and MaxName (any numeric property);
	 * Vector2 reads RangeName (any vector-compatible property: X is the start, Y the end).
	 * False when a property is missing; an unknown SourceMode resolves nothing, so the caller's
	 * "no entry resolved" error reports it.
	 */
	inline bool ResolveEntryRange(
		const FPCGExAssetCollectionEntry* Entry, const UPCGExAssetCollection* Collection,
		const EPCGExRangeSourceMode SourceMode, const FName MinName, const FName MaxName, const FName RangeName,
		double& OutMin, double& OutMax)
	{
		bool bResolved = false;
		double Min = 0.0;
		double Max = 0.0;
		switch (SourceMode)
		{
		case EPCGExRangeSourceMode::TwoNumerics:
			bResolved = Entry->TryGetPropertyValue<double>(Collection, MinName, Min)
				&& Entry->TryGetPropertyValue<double>(Collection, MaxName, Max);
			break;
		case EPCGExRangeSourceMode::Vector2:
		{
			FVector2D XY = FVector2D::ZeroVector;
			bResolved = Entry->TryGetPropertyValue<FVector2D>(Collection, RangeName, XY);
			Min = XY.X;
			Max = XY.Y;
			break;
		}
		default:
			break;
		}
		if (!bResolved)
		{
			return false;
		}

		if (Min > Max)
		{
			Swap(Min, Max);
		}
		OutMin = Min;
		OutMax = Max;
		return true;
	}

	/**
	 * Lookup for an entry's Float Curve property (entry override first, collection default second); null when the
	 * entry has none. FRuntimeFloatCurve is inline data: no asset loading, safe to bake from any thread.
	 */
	inline PCGExFloatLUT MakeEntryCurveLookup(
		const FPCGExAssetCollectionEntry* Entry, const UPCGExAssetCollection* Collection,
		const FName CurvePropertyName, const FPCGExCurveLookupDetails& CurveLookup)
	{
		const FPCGExProperty_FloatCurve* CurveProp = Entry->GetResolvedProperty<FPCGExProperty_FloatCurve>(Collection, CurvePropertyName);
		if (!CurveProp)
		{
			return nullptr;
		}

		PCGExFloatLUT Lookup = CurveLookup.MakeFloatLookup(CurveProp->Value);
		if (!Lookup || !Lookup->IsValid())
		{
			return nullptr;
		}
		return Lookup;
	}
}
