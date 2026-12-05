// Copyright 2026 Timothé Lapetite and contributors
// Released under the MIT license https://opensource.org/license/MIT/

#pragma once

#include "CoreMinimal.h"
#include "Types/PCGExTypeOpsNumeric.h"
#include "Types/PCGExTypeOpsRotation.h"
#include "Types/PCGExTypeOpsString.h"
#include "Types/PCGExTypeOpsVector.h"

/**
 * How far apart two values of a property type are, for the selectors that score entries against per-point values.
 * The per-type primitives (Distance / MatchScore / RangeMagnitude / ExtendRange / ComputeInvRange / ApplyRemap)
 * live on PCGExTypeOps::FTypeOps<T>, gated by PCGExTypes::TTraits<T>::bSupportsDistance / bSupportsMatchScore /
 * bSupportsNormalization.
 */
namespace PCGExSelectorDistance
{
	template <typename T>
	constexpr FORCEINLINE bool IsSupported()
	{
		return PCGExTypes::TTraits<T>::bSupportsDistance || PCGExTypes::TTraits<T>::bSupportsMatchScore;
	}

	template <typename T>
	constexpr FORCEINLINE bool IsNormalizable()
	{
		return PCGExTypes::TTraits<T>::bSupportsNormalization;
	}

	// Single-value distance dispatcher: routes to FTypeOps<T>::Distance for ordered types or
	// FTypeOps<T>::MatchScore for categorical types. Returns 0 for types not supporting either.
	template <typename T>
	FORCEINLINE double Distance(const T& A, const T& B)
	{
		if constexpr (PCGExTypes::TTraits<T>::bSupportsDistance)
		{
			return PCGExTypeOps::FTypeOps<T>::Distance(A, B);
		}
		else if constexpr (PCGExTypes::TTraits<T>::bSupportsMatchScore)
		{
			return PCGExTypeOps::FTypeOps<T>::MatchScore(A, B);
		}
		else
		{
			return 0.0;
		}
	}
}
