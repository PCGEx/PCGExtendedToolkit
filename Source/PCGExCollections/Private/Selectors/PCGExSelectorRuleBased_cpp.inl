// Copyright 2026 Timothé Lapetite and contributors
// Released under the MIT license https://opensource.org/license/MIT/

#include "Selectors/PCGExSelectorRuleBased.h"

#include "PCGExProperty.h"
#include "PCGExPropertyTypes.h"
#include "Containers/PCGExManagedObjects.h"
#include "Core/PCGExAssetCollection.h"
#include "Core/PCGExAssetCollectionProperties.h"
#include "Core/PCGExContext.h"
#include "Data/PCGExData.h"
#include "Details/PCGExSettingsDetails.h"
#include "Helpers/PCGExMetaHelpers.h"
#include "Helpers/PCGExMetaHelpersMacros.h"
#include "Selectors/PCGExSelectorDistance.h"
#include "Selectors/PCGExSelectorHelpers.h"
#include "Selectors/PCGExSelectorPropertyHelpers.h"
#include "Templates/Greater.h"

namespace PCGExSelectorRuleBased
{
	/** Whether the pick draws by weight. The others must not let the weight source cost an entry its place. */
	bool PickReadsWeights(const FPCGExSelectorRuleBasedConfig& Config)
	{
		switch (Config.Pick)
		{
		case EPCGExSelectorRulePick::Random:
		case EPCGExSelectorRulePick::Narrowest:
			return true;
		case EPCGExSelectorRulePick::Nearest:
			return Config.Pool != EPCGExSelectorRulePool::Best;
		default:
			return false;
		}
	}

	/** Keep the candidates Keep(EntryIndex) accepts, in place and in order. */
	template <typename KeepFn>
	FORCEINLINE void Compact(FPCGExRuleBasedScratch::FCandidateArray& Candidates, KeepFn&& Keep)
	{
		const int32 Num = Candidates.Num();
		int32 WriteIndex = 0;
		for (int32 ReadIndex = 0; ReadIndex < Num; ++ReadIndex)
		{
			const int32 EntryIndex = Candidates[ReadIndex];
			if (Keep(EntryIndex))
			{
				Candidates[WriteIndex++] = EntryIndex;
			}
		}
		Candidates.SetNum(WriteIndex, EAllowShrinking::No);
	}

#pragma region Columns

	/** Compare and Nearest rules: the property value per entry, in its declared type. */
	template <typename T>
	class TValueColumn : public FPCGExSelectorRuleColumn
	{
	public:
		TArray<T> Values;

		// Range of the resolved values; only captured for a normalized Nearest rule on a normalizable type.
		T Min{};
		T Max{};
		bool bHasMinMax = false;
	};

	/** Range rules: each entry's range, already ordered (Min <= Max). */
	class FRangeColumn : public FPCGExSelectorRuleColumn
	{
	public:
		TArray<double> Mins;
		TArray<double> Maxs;
	};

	/** Curve rules: one lookup per entry, null where unresolved. */
	class FCurveColumn : public FPCGExSelectorRuleColumn
	{
	public:
		TArray<PCGExFloatLUT> Lookups;
	};

	template <typename T>
	TSharedPtr<FPCGExSelectorRuleColumn> BuildValueColumnT(
		const UPCGExAssetCollection* Collection,
		const PCGExAssetCollection::FCategory* Target,
		const FPCGExSelectorRule& Rule)
	{
		const int32 N = Target->Entries.Num();
		TSharedPtr<TValueColumn<T>> Column = MakeShared<TValueColumn<T>>();
		Column->ValueType = PCGExTypes::TTraits<T>::Type;
		Column->Values.SetNum(N);
		Column->EntryResolved.Init(false, N);

		constexpr bool bTypeIsNormalizable = PCGExSelectorDistance::IsNormalizable<T>();
		const bool bTrackRange = bTypeIsNormalizable && Rule.Type == EPCGExSelectorRuleType::Nearest && Rule.bNormalize;
		bool bFirstResolved = true;

		for (int32 i = 0; i < N; ++i)
		{
			const FPCGExAssetCollectionEntry* Entry = Target->Entries[i];
			if (!Entry)
			{
				continue;
			}
			T Value{};
			if (!Entry->TryGetPropertyValue<T>(Collection, Rule.PropertyName, Value))
			{
				continue;
			}
			Column->Values[i] = Value;
			Column->EntryResolved[i] = true;
			++Column->ResolvedCount;

			if constexpr (bTypeIsNormalizable)
			{
				if (bTrackRange)
				{
					if (bFirstResolved)
					{
						Column->Min = Value;
						Column->Max = Value;
						bFirstResolved = false;
					}
					else
					{
						PCGExTypeOps::FTypeOps<T>::ExtendRange(Column->Min, Column->Max, Value, Value);
					}
				}
			}
		}

		Column->bHasMinMax = bTrackRange && !bFirstResolved;
		return Column;
	}

	/** Typed column of a Compare or Nearest rule. Null when the property is missing, or has no distance for a Nearest rule. */
	TSharedPtr<FPCGExSelectorRuleColumn> BuildValueColumn(
		const UPCGExAssetCollection* Collection,
		const PCGExAssetCollection::FCategory* Target,
		const FPCGExSelectorRule& Rule)
	{
		const EPCGMetadataTypes Type = PCGExCollections::Selectors::ResolvePropertyType(Collection, Rule.PropertyName);
		const bool bNeedsDistance = Rule.Type == EPCGExSelectorRuleType::Nearest;
		TSharedPtr<FPCGExSelectorRuleColumn> Column;

#define PCGEX_RULE_BUILD_COLUMN(_TYPE, _NAME) \
		if (!bNeedsDistance || PCGExSelectorDistance::IsSupported<_TYPE>()) { Column = BuildValueColumnT<_TYPE>(Collection, Target, Rule); }

		PCGEX_EXECUTEWITHRIGHTTYPE(Type, PCGEX_RULE_BUILD_COLUMN)
#undef PCGEX_RULE_BUILD_COLUMN

		return Column;
	}

	TSharedPtr<FPCGExSelectorRuleColumn> BuildRangeColumn(
		const UPCGExAssetCollection* Collection,
		const PCGExAssetCollection::FCategory* Target,
		const FPCGExSelectorRule& Rule)
	{
		const int32 N = Target->Entries.Num();
		TSharedPtr<FRangeColumn> Column = MakeShared<FRangeColumn>();
		Column->ValueType = EPCGMetadataTypes::Double;
		Column->Mins.SetNumZeroed(N);
		Column->Maxs.SetNumZeroed(N);
		Column->EntryResolved.Init(false, N);

		for (int32 i = 0; i < N; ++i)
		{
			const FPCGExAssetCollectionEntry* Entry = Target->Entries[i];
			if (!Entry)
			{
				continue;
			}

			// One property name serves both sources: the start of an XX range, or the whole XY range.
			if (!PCGExCollections::Selectors::ResolveEntryRange(
				Entry, Collection, Rule.RangeSource, Rule.PropertyName, Rule.MaxPropertyName, Rule.PropertyName,
				Column->Mins[i], Column->Maxs[i]))
			{
				continue;
			}

			Column->EntryResolved[i] = true;
			++Column->ResolvedCount;
		}

		return Column;
	}

	TSharedPtr<FPCGExSelectorRuleColumn> BuildCurveColumn(
		const UPCGExAssetCollection* Collection,
		const PCGExAssetCollection::FCategory* Target,
		const FPCGExSelectorRule& Rule,
		const FPCGExCurveLookupDetails& CurveLookup)
	{
		const int32 N = Target->Entries.Num();
		TSharedPtr<FCurveColumn> Column = MakeShared<FCurveColumn>();
		Column->Lookups.SetNum(N);
		Column->EntryResolved.Init(false, N);

		for (int32 i = 0; i < N; ++i)
		{
			const FPCGExAssetCollectionEntry* Entry = Target->Entries[i];
			if (!Entry)
			{
				continue;
			}

			PCGExFloatLUT Lookup = PCGExCollections::Selectors::MakeEntryCurveLookup(Entry, Collection, Rule.PropertyName, CurveLookup);
			if (!Lookup)
			{
				continue;
			}

			Column->Lookups[i] = Lookup;
			Column->EntryResolved[i] = true;
			++Column->ResolvedCount;
		}

		return Column;
	}

#pragma endregion

#pragma region Evaluators

	bool IsKnownBoundary(const EPCGExRangeBoundaryMode Boundary)
	{
		switch (Boundary)
		{
		case EPCGExRangeBoundaryMode::ClosedClosed:
		case EPCGExRangeBoundaryMode::ClosedOpen:
		case EPCGExRangeBoundaryMode::OpenClosed:
		case EPCGExRangeBoundaryMode::OpenOpen:
			return true;
		default:
			return false;
		}
	}

	class FRangeEvaluator : public FPCGExSelectorRuleEvaluator
	{
	public:
		TSharedPtr<PCGExDetails::TSettingValue<double>> Getter;
		TSharedPtr<FRangeColumn> Column;
		EPCGExRangeBoundaryMode Boundary = EPCGExRangeBoundaryMode::OpenOpen;

		virtual bool IsConstant() const override
		{
			return Getter->IsConstant();
		}

		virtual void Filter(const int32 PointIndex, FPCGExRuleBasedScratch& S) const override
		{
			const double V = Getter->Read(PointIndex);
			const double* Mins = Column->Mins.GetData();
			const double* Maxs = Column->Maxs.GetData();

			switch (Boundary)
			{
			case EPCGExRangeBoundaryMode::ClosedClosed:
				Compact(S.Candidates, [V, Mins, Maxs](const int32 E) { return V >= Mins[E] && V <= Maxs[E]; });
				break;
			case EPCGExRangeBoundaryMode::ClosedOpen:
				Compact(S.Candidates, [V, Mins, Maxs](const int32 E) { return V >= Mins[E] && V < Maxs[E]; });
				break;
			case EPCGExRangeBoundaryMode::OpenClosed:
				Compact(S.Candidates, [V, Mins, Maxs](const int32 E) { return V > Mins[E] && V <= Maxs[E]; });
				break;
			case EPCGExRangeBoundaryMode::OpenOpen:
				Compact(S.Candidates, [V, Mins, Maxs](const int32 E) { return V > Mins[E] && V < Maxs[E]; });
				break;
			default:
				// Unreachable: init refuses a boundary IsKnownBoundary rejects. Matching nothing beats matching everything.
				S.Candidates.Reset();
				break;
			}
		}
	};

	class FCurveEvaluator : public FPCGExSelectorRuleEvaluator
	{
	public:
		TSharedPtr<PCGExDetails::TSettingValue<double>> Getter;
		TSharedPtr<FCurveColumn> Column;

		// The first Curve rule assigns S.Scale, the ones after it multiply: no per-pick reset of the array.
		bool bFirstCurve = true;

		virtual bool IsConstant() const override
		{
			return Getter->IsConstant();
		}

		virtual void Filter(const int32 PointIndex, FPCGExRuleBasedScratch& S) const override
		{
			const double Time = Getter->Read(PointIndex);
			const PCGExFloatLUT* Lookups = Column->Lookups.GetData();
			double* Scale = S.Scale.GetData();
			const bool bAssign = bFirstCurve;

			Compact(
				S.Candidates, [Time, Lookups, Scale, bAssign](const int32 E)
				{
					const double Response = Lookups[E]->Eval(Time);
					if (!(Response > 0.0))
					{
						return false;
					}
					Scale[E] = bAssign ? Response : Scale[E] * Response;
					return true;
				});
		}
	};

	template <typename T>
	class TCompareEvaluator : public FPCGExSelectorRuleEvaluator
	{
	public:
		TSharedPtr<PCGExData::TBuffer<T>> Broadcaster;
		TSharedPtr<TValueColumn<T>> Column;
		EPCGExComparison Comparison = EPCGExComparison::StrictlyEqual;
		double Tolerance = DBL_COMPARE_TOLERANCE;

		virtual void Filter(const int32 PointIndex, FPCGExRuleBasedScratch& S) const override
		{
			// By reference: the buffer outlives the pick, and a string query would otherwise be copied per point.
			const T& Query = Broadcaster->Read(PointIndex);
			const T* Values = Column->Values.GetData();
			const EPCGExComparison Method = Comparison;
			const double Tol = Tolerance;

			Compact(S.Candidates, [&Query, Values, Method, Tol](const int32 E) { return PCGExCompare::Compare(Method, Query, Values[E], Tol); });
		}
	};

	template <typename T>
	class TNearestEvaluator : public FPCGExSelectorRuleEvaluator
	{
	public:
		double Weight = 1.0;
		TSharedPtr<PCGExData::TBuffer<T>> Broadcaster;
		TSharedPtr<TValueColumn<T>> Column; // keeps Values alive

		// Set for a normalized rule on a normalizable type with a usable range on both sides.
		bool bRemap = false;
		T PointMin{};
		T PointInvRange{};

		// Column->Values, or the copy remapped once at bind time when bRemap.
		TArray<T> RemappedValues;
		const T* Values = nullptr;

		// A value for the types that can be remapped, a reference into the buffer for the others (strings, names, paths).
		FORCEINLINE decltype(auto) ReadQuery(const int32 PointIndex) const
		{
			if constexpr (PCGExSelectorDistance::IsNormalizable<T>())
			{
				T Query = Broadcaster->Read(PointIndex);
				if (bRemap)
				{
					Query = PCGExTypeOps::FTypeOps<T>::ApplyRemap(Query, PointMin, PointInvRange);
				}
				return Query;
			}
			else
			{
				return (Broadcaster->Read(PointIndex));
			}
		}

		virtual void Accumulate(const int32 PointIndex, TConstArrayView<int32> Candidates, TArrayView<double> InOutDistances) const override
		{
			const T& Query = ReadQuery(PointIndex);
			const double W = Weight;
			const int32 Num = Candidates.Num();
			for (int32 j = 0; j < Num; ++j)
			{
				InOutDistances[j] += PCGExSelectorDistance::Distance<T>(Query, Values[Candidates[j]]) * W;
			}
		}

		// Narrowing: the candidates as close as the closest one stay. The rule's Weight is not read, it only matters to a sum.
		virtual void Filter(const int32 PointIndex, FPCGExRuleBasedScratch& S) const override
		{
			const T& Query = ReadQuery(PointIndex);
			const int32 Num = S.Candidates.Num();
			S.Distances.SetNumUninitialized(Num, EAllowShrinking::No);

			double Best = TNumericLimits<double>::Max();
			for (int32 j = 0; j < Num; ++j)
			{
				const double EntryDistance = PCGExSelectorDistance::Distance<T>(Query, Values[S.Candidates[j]]);
				S.Distances[j] = EntryDistance;
				if (EntryDistance < Best)
				{
					Best = EntryDistance;
				}
			}

			const double Cutoff = Best + PCGExCollections::Selectors::RelativeTieTolerance(Best);
			int32 Write = 0;
			for (int32 j = 0; j < Num; ++j)
			{
				if (S.Distances[j] <= Cutoff)
				{
					S.Candidates[Write++] = S.Candidates[j];
				}
			}
			S.Candidates.SetNum(Write, EAllowShrinking::No);
		}
	};

	template <typename T>
	TSharedPtr<FPCGExSelectorRuleEvaluator> BindCompareT(
		const TSharedRef<PCGExData::FFacade>& Facade,
		const FPCGExSelectorRule& Rule,
		const TSharedPtr<FPCGExSelectorRuleColumn>& Column)
	{
		TSharedPtr<PCGExData::TBuffer<T>> Broadcaster = Facade->GetBroadcaster<T>(Rule.Attribute, true, false, true);
		if (!Broadcaster.IsValid())
		{
			return nullptr;
		}

		TSharedPtr<TCompareEvaluator<T>> Eval = MakeShared<TCompareEvaluator<T>>();
		Eval->Broadcaster = Broadcaster;
		Eval->Column = StaticCastSharedPtr<TValueColumn<T>>(Column);
		Eval->Comparison = Rule.Comparison;
		// Clamp metadata doesn't guard values injected through overrides.
		Eval->Tolerance = FMath::Max(0.0, Rule.Tolerance);
		return Eval;
	}

	/** Null when the rule's attribute can't be read as the property's type. */
	TSharedPtr<FPCGExSelectorRuleEvaluator> BindCompare(
		const TSharedRef<PCGExData::FFacade>& Facade,
		const FPCGExSelectorRule& Rule,
		const TSharedPtr<FPCGExSelectorRuleColumn>& Column)
	{
		TSharedPtr<FPCGExSelectorRuleEvaluator> Eval;

#define PCGEX_RULE_BIND_COMPARE(_TYPE, _NAME) Eval = BindCompareT<_TYPE>(Facade, Rule, Column);
		PCGEX_EXECUTEWITHRIGHTTYPE(Column->ValueType, PCGEX_RULE_BIND_COMPARE)
#undef PCGEX_RULE_BIND_COMPARE

		return Eval;
	}

	template <typename T>
	TSharedPtr<FPCGExSelectorRuleEvaluator> BindNearestT(
		const TSharedRef<PCGExData::FFacade>& Facade,
		const FPCGExSelectorRule& Rule,
		const TSharedPtr<FPCGExSelectorRuleColumn>& Column)
	{
		const TSharedPtr<TValueColumn<T>> Typed = StaticCastSharedPtr<TValueColumn<T>>(Column);

		// The broadcaster's Min/Max are only read by the remap, and capturing them needs the full (unscoped) read.
		const bool bWantRemap = Rule.bNormalize && PCGExSelectorDistance::IsNormalizable<T>();
		TSharedPtr<PCGExData::TBuffer<T>> Broadcaster = Facade->GetBroadcaster<T>(Rule.Attribute, !bWantRemap, bWantRemap, true);
		if (!Broadcaster.IsValid())
		{
			return nullptr;
		}

		TSharedPtr<TNearestEvaluator<T>> Eval = MakeShared<TNearestEvaluator<T>>();
		Eval->Weight = Rule.Weight;
		Eval->Broadcaster = Broadcaster;
		Eval->Column = Typed;
		Eval->Values = Typed->Values.GetData();

		if constexpr (PCGExSelectorDistance::IsNormalizable<T>())
		{
			if (bWantRemap && Typed->bHasMinMax)
			{
				const double PointRangeMag = PCGExTypeOps::FTypeOps<T>::RangeMagnitude(Broadcaster->Min, Broadcaster->Max);
				const double EntryRangeMag = PCGExTypeOps::FTypeOps<T>::RangeMagnitude(Typed->Min, Typed->Max);

				// A side whose values all coincide can't be remapped: the rule falls back to raw distance.
				if (FMath::IsFinite(PointRangeMag) && PointRangeMag > UE_DOUBLE_SMALL_NUMBER &&
					FMath::IsFinite(EntryRangeMag) && EntryRangeMag > UE_DOUBLE_SMALL_NUMBER)
				{
					Eval->PointMin = Broadcaster->Min;
					Eval->PointInvRange = PCGExTypeOps::FTypeOps<T>::ComputeInvRange(Broadcaster->Min, Broadcaster->Max);
					Eval->bRemap = true;

					const T EntryMin = Typed->Min;
					const T EntryInvRange = PCGExTypeOps::FTypeOps<T>::ComputeInvRange(Typed->Min, Typed->Max);
					const int32 NumEntries = Typed->Values.Num();
					Eval->RemappedValues.SetNumUninitialized(NumEntries);
					for (int32 i = 0; i < NumEntries; ++i)
					{
						Eval->RemappedValues[i] = PCGExTypeOps::FTypeOps<T>::ApplyRemap(Typed->Values[i], EntryMin, EntryInvRange);
					}
					Eval->Values = Eval->RemappedValues.GetData();
				}
			}
		}

		return Eval;
	}

	/** Null when the rule's attribute can't be read as the property's type. */
	TSharedPtr<FPCGExSelectorRuleEvaluator> BindNearest(
		const TSharedRef<PCGExData::FFacade>& Facade,
		const FPCGExSelectorRule& Rule,
		const TSharedPtr<FPCGExSelectorRuleColumn>& Column)
	{
		TSharedPtr<FPCGExSelectorRuleEvaluator> Eval;

#define PCGEX_RULE_BIND_NEAREST(_TYPE, _NAME) \
		if constexpr (PCGExSelectorDistance::IsSupported<_TYPE>()) { Eval = BindNearestT<_TYPE>(Facade, Rule, Column); }

		PCGEX_EXECUTEWITHRIGHTTYPE(Column->ValueType, PCGEX_RULE_BIND_NEAREST)
#undef PCGEX_RULE_BIND_NEAREST

		return Eval;
	}

#pragma endregion
}

#pragma region FPCGExEntryRuleBasedPickerOpBase

void FPCGExEntryRuleBasedPickerOpBase::OnSharedDataMissing(FPCGExContext* InContext) const
{
	const FText Message = SharedDataMissingText.IsEmpty()
		                      ? FText::FromString(LogLabel + TEXT(" -- no entry resolved every rule (and the weight property, when the pick draws by one), or a Compare, Range or Curve rule resolved on none, or none of the Nearest pick's Nearest rules did. Check the property names and types against the collection."))
		                      : SharedDataMissingText;
	PCGEX_LOG_MISSING_INPUT(InContext, Message)
}

bool FPCGExEntryRuleBasedPickerOpBase::OnInitForData(FPCGExContext* InContext, const TSharedRef<PCGExData::FFacade>& InDataFacade)
{
	const int32 NumRules = Config.Rules.Num();
	if (NumRules != Shared->Columns.Num())
	{
		PCGEX_LOG_MISSING_INPUT(InContext, FText::FromString(LogLabel + TEXT(" -- rule configuration mismatch between op and shared data.")))
		return false;
	}

	// What a Nearest rule does depends on the pick: it scores, it narrows, or (First) it does nothing.
	bool bNearestNarrows = false;
	bool bNearestScores = false;
	switch (Config.Pick)
	{
	case EPCGExSelectorRulePick::First:
		break;
	case EPCGExSelectorRulePick::Random:
	case EPCGExSelectorRulePick::Narrowest:
		bNearestNarrows = true;
		break;
	case EPCGExSelectorRulePick::Nearest:
		bNearestScores = true;
		break;
	default:
		PCGE_LOG_C(Error, GraphAndLog, InContext, FText::FromString(LogLabel + TEXT(" -- unknown Pick value.")));
		return false;
	}

	Filters.Reset();
	Scorers.Reset();
	bHasCurves = false;
	int32 NumNearestRules = 0;

	for (int32 R = 0; R < NumRules; ++R)
	{
		const FPCGExSelectorRule& Rule = Config.Rules[R];
		const TSharedPtr<FPCGExSelectorRuleColumn>& Column = Shared->Columns[R];

		// BuildSharedData only ever leaves a Nearest rule without a column.
		if (!Column.IsValid() && Rule.Type != EPCGExSelectorRuleType::Nearest)
		{
			PCGE_LOG_C(Error, GraphAndLog, InContext, FText::Format(FText::FromString(LogLabel + TEXT(" -- rule {0} has no resolved property data.")), FText::AsNumber(R)));
			return false;
		}

		switch (Rule.Type)
		{
		case EPCGExSelectorRuleType::Compare:
		{
			const TSharedPtr<FPCGExSelectorRuleEvaluator> Eval = PCGExSelectorRuleBased::BindCompare(InDataFacade, Rule, Column);
			if (!Eval.IsValid())
			{
				PCGE_LOG_C(Error, GraphAndLog, InContext,
				           FText::Format(FText::FromString(LogLabel + TEXT(" -- rule {0} could not read attribute '{1}' as the type of property '{2}'.")),
					           FText::AsNumber(R), FText::FromString(PCGExMetaHelpers::GetSelectorDisplayName(Rule.Attribute)), FText::FromName(Rule.PropertyName)));
				return false;
			}
			Filters.Add(Eval);
			break;
		}
		case EPCGExSelectorRuleType::Range:
		{
			if (!PCGExSelectorRuleBased::IsKnownBoundary(Rule.Boundary))
			{
				PCGE_LOG_C(Error, GraphAndLog, InContext, FText::Format(FText::FromString(LogLabel + TEXT(" -- rule {0} has an unknown Boundary value.")), FText::AsNumber(R)));
				return false;
			}
			const TSharedPtr<PCGExSelectorRuleBased::FRangeEvaluator> Eval = MakeShared<PCGExSelectorRuleBased::FRangeEvaluator>();
			if (!InitSettingValue(Eval->Getter, Rule.Value.GetValueSetting(), InDataFacade))
			{
				return false;
			}
			Eval->Column = StaticCastSharedPtr<PCGExSelectorRuleBased::FRangeColumn>(Column);
			Eval->Boundary = Rule.Boundary;
			Filters.Add(Eval);
			break;
		}
		case EPCGExSelectorRuleType::Curve:
		{
			const TSharedPtr<PCGExSelectorRuleBased::FCurveEvaluator> Eval = MakeShared<PCGExSelectorRuleBased::FCurveEvaluator>();
			if (!InitSettingValue(Eval->Getter, Rule.Value.GetValueSetting(), InDataFacade))
			{
				return false;
			}
			Eval->Column = StaticCastSharedPtr<PCGExSelectorRuleBased::FCurveColumn>(Column);
			Eval->bFirstCurve = !bHasCurves;
			bHasCurves = true;
			Filters.Add(Eval);
			break;
		}
		case EPCGExSelectorRuleType::Nearest:
		{
			if (!bNearestNarrows && !bNearestScores)
			{
				break;
			}
			++NumNearestRules;
			if (!Column.IsValid())
			{
				PCGE_LOG_C(Warning, GraphAndLog, InContext,
				           FText::Format(FText::FromString(LogLabel + TEXT(" -- rule {0}: no entry holds a property '{1}' a distance can be measured on; this rule will be skipped.")),
					           FText::AsNumber(R), FText::FromName(Rule.PropertyName)));
				break;
			}
			const TSharedPtr<FPCGExSelectorRuleEvaluator> Eval = PCGExSelectorRuleBased::BindNearest(InDataFacade, Rule, Column);
			if (!Eval.IsValid())
			{
				PCGE_LOG_C(Warning, GraphAndLog, InContext,
				           FText::Format(FText::FromString(LogLabel + TEXT(" -- rule {0} could not read attribute '{1}' as the type of property '{2}'; this rule will be skipped.")),
					           FText::AsNumber(R), FText::FromString(PCGExMetaHelpers::GetSelectorDisplayName(Rule.Attribute)), FText::FromName(Rule.PropertyName)));
				break;
			}
			(bNearestScores ? Scorers : Filters).Add(Eval);
			break;
		}
		default:
			PCGE_LOG_C(Error, GraphAndLog, InContext, FText::Format(FText::FromString(LogLabel + TEXT(" -- rule {0} has an unknown Type value.")), FText::AsNumber(R)));
			return false;
		}
	}

	// Every Nearest rule was skipped: nothing left to measure, and "the first entry" is not what was asked for.
	if (bNearestScores && NumNearestRules > 0 && Scorers.IsEmpty())
	{
		PCGE_LOG_C(Error, GraphAndLog, InContext, FText::FromString(LogLabel + TEXT(" -- none of the Nearest rules could be resolved; the Nearest pick has nothing to measure.")));
		return false;
	}

	bInvariantFilters = true;
	for (const TSharedPtr<FPCGExSelectorRuleEvaluator>& Eval : Filters)
	{
		if (!Eval->IsConstant())
		{
			bInvariantFilters = false;
			break;
		}
	}

	InvariantCandidates.Reset();
	InvariantScale.Reset();
	if (bInvariantFilters)
	{
		FPCGExRuleBasedScratch S;
		S.Candidates.Append(Shared->ValidEntryIndices);
		if (bHasCurves)
		{
			S.Scale.SetNumZeroed(Shared->EntryWeights.Num());
		}
		for (const TSharedPtr<FPCGExSelectorRuleEvaluator>& Eval : Filters)
		{
			if (S.Candidates.IsEmpty())
			{
				break;
			}
			// A constant query reads the same at any index.
			Eval->Filter(0, S);
		}
		InvariantCandidates.Append(S.Candidates);
		InvariantScale.Append(S.Scale);
	}

	return true;
}

TSharedPtr<FPCGExPickerScratchBase> FPCGExEntryRuleBasedPickerOpBase::CreateScratchForScope(int32 MaxPointsInScope) const
{
	// Only the quota path would touch it then, and Resolve hands that one a stack scratch.
	if (bInvariantFilters && !PickUsesScratchWhenInvariant())
	{
		return nullptr;
	}
	return MakeShared<FPCGExRuleBasedScratch>();
}

void FPCGExEntryRuleBasedPickerOpBase::SeedCandidates(TConstArrayView<int32> Entries, const FPCGExPickAvailability* Availability, FPCGExRuleBasedScratch& S)
{
	S.Candidates.Reset();
	if (!Availability)
	{
		S.Candidates.Append(Entries.GetData(), Entries.Num());
		return;
	}
	for (const int32 EntryIndex : Entries)
	{
		if (Availability->IsAvailable(EntryIndex))
		{
			S.Candidates.Add(EntryIndex);
		}
	}
}

bool FPCGExEntryRuleBasedPickerOpBase::Gather(const int32 PointIndex, const FPCGExPickAvailability* Availability, FPCGExRuleBasedScratch& S, FCandidates& Out) const
{
	if (bInvariantFilters)
	{
		Out.Scale = bHasCurves ? InvariantScale.GetData() : nullptr;
		if (!Availability)
		{
			Out.Indices = InvariantCandidates;
			Out.bInvariant = true;
			return !InvariantCandidates.IsEmpty();
		}

		SeedCandidates(InvariantCandidates, Availability, S);
		Out.Indices = S.Candidates;
		return !S.Candidates.IsEmpty();
	}

	SeedCandidates(Shared->ValidEntryIndices, Availability, S);

	if (bHasCurves)
	{
		S.Scale.SetNumUninitialized(Shared->EntryWeights.Num(), EAllowShrinking::No);
	}

	for (const TSharedPtr<FPCGExSelectorRuleEvaluator>& Eval : Filters)
	{
		if (S.Candidates.IsEmpty())
		{
			return false;
		}
		Eval->Filter(PointIndex, S);
	}

	Out.Indices = S.Candidates;
	Out.Scale = bHasCurves ? S.Scale.GetData() : nullptr;
	return !S.Candidates.IsEmpty();
}

int32 FPCGExEntryRuleBasedPickerOpBase::Resolve(const int32 PointIndex, const int32 Seed, const FPCGExPickAvailability* Availability, FPCGExPickerScratchBase* Scratch) const
{
	checkSlow(Target && !Target->IsEmpty());

	if (Scratch)
	{
		return ResolveWith(PointIndex, Seed, Availability, *static_cast<FPCGExRuleBasedScratch*>(Scratch));
	}

	FPCGExRuleBasedScratch LocalScratch;
	return ResolveWith(PointIndex, Seed, Availability, LocalScratch);
}

int32 FPCGExEntryRuleBasedPickerOpBase::ResolveWith(const int32 PointIndex, const int32 Seed, const FPCGExPickAvailability* Availability, FPCGExRuleBasedScratch& S) const
{
	FCandidates C;
	if (!Gather(PointIndex, Availability, S, C))
	{
		return -1;
	}

	const int32 EntryIndex = PickAmong(PointIndex, Seed, C, S);
	return EntryIndex == INDEX_NONE ? -1 : Target->Indices[EntryIndex];
}

int32 FPCGExEntryRuleBasedPickerOpBase::Pick(int32 PointIndex, int32 Seed, FPCGExPickerScratchBase* Scratch) const
{
	return Resolve(PointIndex, Seed, nullptr, Scratch);
}

int32 FPCGExEntryRuleBasedPickerOpBase::PickFiltered(int32 PointIndex, int32 Seed, const FPCGExPickAvailability& InAvailability, FPCGExPickerScratchBase* Scratch) const
{
	return Resolve(PointIndex, Seed, &InAvailability, Scratch);
}

int32 FPCGExEntryRuleBasedPickerOpBase::DrawAmong(TConstArrayView<int32> Entries, const FCandidates& C, const int32 Seed, FPCGExRuleBasedScratch& S) const
{
	const double TotalWeight = AccumulateWeights(Entries, C, S.Cumulative);
	const int32 k = PCGExRandomHelpers::RollCumulativeWeighted(MakeArrayView(S.Cumulative), TotalWeight, Seed);
	return k == INDEX_NONE ? INDEX_NONE : Entries[k];
}

#pragma endregion

#pragma region FPCGExEntryRuleFirstPickerOp

int32 FPCGExEntryRuleFirstPickerOp::PickAmong(int32 PointIndex, int32 Seed, const FCandidates& C, FPCGExRuleBasedScratch& S) const
{
	// ValidEntryIndices ascends and every filter keeps the order, so the first candidate is the first in category order.
	return C.Indices[0];
}

#pragma endregion

#pragma region FPCGExEntryRuleRandomPickerOp

bool FPCGExEntryRuleRandomPickerOp::OnInitForData(FPCGExContext* InContext, const TSharedRef<PCGExData::FFacade>& InDataFacade)
{
	if (!FPCGExEntryRuleBasedPickerOpBase::OnInitForData(InContext, InDataFacade))
	{
		return false;
	}

	InvariantCumulative.Reset();
	InvariantTotalWeight = 0.0;
	if (bInvariantFilters)
	{
		FCandidates C;
		C.Scale = bHasCurves ? InvariantScale.GetData() : nullptr;

		InvariantTotalWeight = AccumulateWeights(InvariantCandidates, C, InvariantCumulative);
	}

	return true;
}

int32 FPCGExEntryRuleRandomPickerOp::PickAmong(int32 PointIndex, int32 Seed, const FCandidates& C, FPCGExRuleBasedScratch& S) const
{
	if (C.bInvariant)
	{
		const int32 k = PCGExRandomHelpers::RollCumulativeWeighted(MakeArrayView(InvariantCumulative), InvariantTotalWeight, Seed);
		return k == INDEX_NONE ? INDEX_NONE : C.Indices[k];
	}

	return DrawAmong(C.Indices, C, Seed, S);
}

#pragma endregion

#pragma region FPCGExEntryRuleNarrowestPickerOp

bool FPCGExEntryRuleNarrowestPickerOp::OnInitForData(FPCGExContext* InContext, const TSharedRef<PCGExData::FFacade>& InDataFacade)
{
	if (!FPCGExEntryRuleBasedPickerOpBase::OnInitForData(InContext, InDataFacade))
	{
		return false;
	}

	InvariantBucket.Reset();
	InvariantBucketWeight = 0.0;
	if (bInvariantFilters && !InvariantCandidates.IsEmpty())
	{
		FCandidates C;
		C.Scale = bHasCurves ? InvariantScale.GetData() : nullptr;

		GatherNarrowest(InvariantCandidates, InvariantBucket);
		InvariantBucketWeight = BucketWeight(InvariantBucket, C);
	}

	return true;
}

void FPCGExEntryRuleNarrowestPickerOp::GatherNarrowest(TConstArrayView<int32> Candidates, FPCGExRuleBasedScratch::FPoolArray& OutBucket) const
{
	const TArray<double>& EntryVolumes = Shared->EntryVolumes;

	// Streaming minimum, in category order: a volume narrower than the smallest seen by more than the tolerance
	// restarts the bucket, one within it joins. The first candidate always starts one, however wide it is.
	OutBucket.Reset();
	double MinVolume = TNumericLimits<double>::Max();
	double Tolerance = 0.0;

	for (const int32 EntryIndex : Candidates)
	{
		const double Volume = EntryVolumes[EntryIndex];
		if (OutBucket.IsEmpty() || Volume < MinVolume - Tolerance)
		{
			MinVolume = Volume;
			Tolerance = PCGExCollections::Selectors::RelativeTieTolerance(MinVolume);
			OutBucket.Reset();
			OutBucket.Add(EntryIndex);
		}
		else if (FMath::Abs(Volume - MinVolume) <= Tolerance)
		{
			OutBucket.Add(EntryIndex);
		}
	}
}

double FPCGExEntryRuleNarrowestPickerOp::BucketWeight(TConstArrayView<int32> Bucket, const FCandidates& C) const
{
	double TotalWeight = 0.0;
	for (const int32 EntryIndex : Bucket)
	{
		TotalWeight += DrawWeight(C, EntryIndex);
	}
	return TotalWeight;
}

int32 FPCGExEntryRuleNarrowestPickerOp::DrawFromBucket(TConstArrayView<int32> Bucket, const double TotalWeight, const FCandidates& C, const int32 Seed) const
{
	if (Bucket.Num() == 1 || TotalWeight <= 0.0)
	{
		return Bucket[0];
	}

	const int32 k = PCGExRandomHelpers::RollWeightedStreaming(
		Bucket.Num(),
		[this, &C, &Bucket](const int32 LocalIdx)
		{
			return DrawWeight(C, Bucket[LocalIdx]);
		},
		TotalWeight, Seed);
	return Bucket[k];
}

int32 FPCGExEntryRuleNarrowestPickerOp::PickAmong(int32 PointIndex, int32 Seed, const FCandidates& C, FPCGExRuleBasedScratch& S) const
{
	if (C.bInvariant)
	{
		return DrawFromBucket(InvariantBucket, InvariantBucketWeight, C, Seed);
	}

	GatherNarrowest(C.Indices, S.Pool);
	return DrawFromBucket(S.Pool, BucketWeight(S.Pool, C), C, Seed);
}

#pragma endregion

#pragma region FPCGExEntryRuleNearestPickerOp

bool FPCGExEntryRuleNearestPickerOp::InitPoolSize(const FPCGExInputShorthandSelectorDouble& PoolSize, const TSharedRef<PCGExData::FFacade>& InDataFacade)
{
	return InitSettingValue(PoolSizeGetter, PoolSize.GetValueSetting(), InDataFacade);
}

int32 FPCGExEntryRuleNearestPickerOp::DrawWithin(const double Cutoff, const FCandidates& C, const int32 Seed, FPCGExRuleBasedScratch& S) const
{
	S.Pool.Reset();
	for (int32 j = 0; j < S.Distances.Num(); ++j)
	{
		if (S.Distances[j] <= Cutoff)
		{
			S.Pool.Add(C.Indices[j]);
		}
	}

	return DrawAmong(S.Pool, C, Seed, S);
}

void FPCGExEntryRuleNearestPickerOp::Score(const int32 PointIndex, const FCandidates& C, FPCGExRuleBasedScratch& S) const
{
	S.Distances.Reset();
	S.Distances.SetNumZeroed(C.Indices.Num());

	// One virtual call per rule, not per rule per entry; each rule reads its query once per pick.
	for (const TSharedPtr<FPCGExSelectorRuleEvaluator>& Eval : Scorers)
	{
		Eval->Accumulate(PointIndex, C.Indices, S.Distances);
	}
}

int32 FPCGExEntryRuleNearestPickerOp::PickAmong(int32 PointIndex, int32 Seed, const FCandidates& C, FPCGExRuleBasedScratch& S) const
{
	Score(PointIndex, C, S);

	double BestDistance = TNumericLimits<double>::Max();
	int32 BestLocal = INDEX_NONE;
	for (int32 j = 0; j < S.Distances.Num(); ++j)
	{
		if (S.Distances[j] < BestDistance)
		{
			BestDistance = S.Distances[j];
			BestLocal = j;
		}
	}

	return BestLocal == INDEX_NONE ? INDEX_NONE : C.Indices[BestLocal];
}

#pragma endregion

#pragma region FPCGExEntryRuleNearestTopKPickerOp

bool FPCGExEntryRuleNearestTopKPickerOp::OnInitForData(FPCGExContext* InContext, const TSharedRef<PCGExData::FFacade>& InDataFacade)
{
	return FPCGExEntryRuleBasedPickerOpBase::OnInitForData(InContext, InDataFacade) && InitPoolSize(Config.TopK, InDataFacade);
}

int32 FPCGExEntryRuleNearestTopKPickerOp::PickAmong(int32 PointIndex, int32 Seed, const FCandidates& C, FPCGExRuleBasedScratch& S) const
{
	const int32 N = C.Indices.Num();
	const int32 K = FMath::Clamp(FMath::RoundToInt(PoolSizeGetter->Read(PointIndex)), 1, N);

	// A pool as large as the candidates is the candidates: no distance decides anything.
	if (K >= N)
	{
		return DrawAmong(C.Indices, C, Seed, S);
	}

	Score(PointIndex, C, S);

	// Bounded max-heap of the K smallest distances: its root is the K-th smallest, in O(N log K).
	S.KHeap.Reset();
	for (int32 j = 0; j < N; ++j)
	{
		const double EntryDistance = S.Distances[j];
		if (S.KHeap.Num() < K)
		{
			S.KHeap.HeapPush(EntryDistance, TGreater<double>());
		}
		else if (EntryDistance < S.KHeap.HeapTop())
		{
			S.KHeap.HeapPopDiscard(TGreater<double>(), EAllowShrinking::No);
			S.KHeap.HeapPush(EntryDistance, TGreater<double>());
		}
	}

	// Ties at the K-th distance are kept: which of them made the cut would otherwise be arbitrary.
	const double KthDistance = S.KHeap.HeapTop();
	return DrawWithin(KthDistance + PCGExCollections::Selectors::RelativeTieTolerance(KthDistance), C, Seed, S);
}

#pragma endregion

#pragma region FPCGExEntryRuleNearestTolerancePickerOp

bool FPCGExEntryRuleNearestTolerancePickerOp::OnInitForData(FPCGExContext* InContext, const TSharedRef<PCGExData::FFacade>& InDataFacade)
{
	return FPCGExEntryRuleBasedPickerOpBase::OnInitForData(InContext, InDataFacade) && InitPoolSize(Config.Tolerance, InDataFacade);
}

int32 FPCGExEntryRuleNearestTolerancePickerOp::PickAmong(int32 PointIndex, int32 Seed, const FCandidates& C, FPCGExRuleBasedScratch& S) const
{
	Score(PointIndex, C, S);

	const double Tolerance = FMath::Max(0.0, PoolSizeGetter->Read(PointIndex));

	// A plain comparison rather than FMath::Min, which lets a NaN distance become the minimum.
	double BestDistance = TNumericLimits<double>::Max();
	for (const double EntryDistance : S.Distances)
	{
		if (EntryDistance < BestDistance)
		{
			BestDistance = EntryDistance;
		}
	}

	// A perfect match (0) reaches nothing but its exact ties, whatever the tolerance; the guard keeps 0 * inf out.
	const double Reach = BestDistance > 0.0 ? BestDistance * (1.0 + Tolerance) : 0.0;
	return DrawWithin(Reach + PCGExCollections::Selectors::RelativeTieTolerance(BestDistance), C, Seed, S);
}

#pragma endregion

#pragma region PCGExSelectorRuleBased

TSharedPtr<FPCGExEntryRuleBasedPickerOpBase> PCGExSelectorRuleBased::CreateOperation(const FPCGExSelectorRuleBasedConfig& Config, FPCGExContext* InContext)
{
	TSharedPtr<FPCGExEntryRuleBasedPickerOpBase> NewOp;

	switch (Config.Pick)
	{
	case EPCGExSelectorRulePick::First:
		NewOp = MakeShared<FPCGExEntryRuleFirstPickerOp>();
		break;
	case EPCGExSelectorRulePick::Random:
		NewOp = MakeShared<FPCGExEntryRuleRandomPickerOp>();
		break;
	case EPCGExSelectorRulePick::Narrowest:
		NewOp = MakeShared<FPCGExEntryRuleNarrowestPickerOp>();
		break;
	case EPCGExSelectorRulePick::Nearest:
		switch (Config.Pool)
		{
		case EPCGExSelectorRulePool::Best:
			NewOp = MakeShared<FPCGExEntryRuleNearestPickerOp>();
			break;
		case EPCGExSelectorRulePool::TopK:
			NewOp = MakeShared<FPCGExEntryRuleNearestTopKPickerOp>();
			break;
		case EPCGExSelectorRulePool::Tolerance:
			NewOp = MakeShared<FPCGExEntryRuleNearestTolerancePickerOp>();
			break;
		default:
			break;
		}
		break;
	default:
		break;
	}

	if (!NewOp.IsValid())
	{
		if (InContext)
		{
			PCGE_LOG_C(Error, GraphAndLog, InContext, FTEXT("Selector : Rule-Based -- unknown Pick or Pool value."));
		}
		return nullptr;
	}

	NewOp->Config = Config;
	return NewOp;
}

TSharedPtr<PCGExCollections::FSelectorSharedData> PCGExSelectorRuleBased::BuildSharedData(
	const FPCGExSelectorRuleBasedConfig& Config,
	const UPCGExAssetCollection* Collection,
	const PCGExAssetCollection::FCategory* Target)
{
	if (!Collection || !Target)
	{
		return nullptr;
	}

	const int32 N = Target->Entries.Num();
	if (N == 0)
	{
		return nullptr;
	}

	const int32 NumRules = Config.Rules.Num();
	TSharedPtr<FPCGExRuleBasedSharedData> NewShared = MakeShared<FPCGExRuleBasedSharedData>();
	NewShared->Columns.SetNum(NumRules);

	TArray<const PCGExSelectorRuleBased::FRangeColumn*, TInlineAllocator<8>> RangeColumns;
	int32 NumNearestRules = 0;
	int32 NumNearestColumns = 0;

	for (int32 R = 0; R < NumRules; ++R)
	{
		const FPCGExSelectorRule& Rule = Config.Rules[R];
		TSharedPtr<FPCGExSelectorRuleColumn> Column;

		switch (Rule.Type)
		{
		case EPCGExSelectorRuleType::Compare:
			Column = PCGExSelectorRuleBased::BuildValueColumn(Collection, Target, Rule);
			break;
		case EPCGExSelectorRuleType::Nearest:
			// Does nothing under First, so it must not cost an entry its place there either.
			if (Config.Pick == EPCGExSelectorRulePick::First)
			{
				continue;
			}
			++NumNearestRules;
			Column = PCGExSelectorRuleBased::BuildValueColumn(Collection, Target, Rule);
			break;
		case EPCGExSelectorRuleType::Range:
			Column = PCGExSelectorRuleBased::BuildRangeColumn(Collection, Target, Rule);
			break;
		case EPCGExSelectorRuleType::Curve:
			Column = PCGExSelectorRuleBased::BuildCurveColumn(Collection, Target, Rule, Config.CurveLookup);
			break;
		default:
			return nullptr;
		}

		if (!Column.IsValid() || Column->ResolvedCount == 0)
		{
			// Only a Nearest rule can be skipped: dropping a rule that filters would let through what it rejects.
			if (Rule.Type != EPCGExSelectorRuleType::Nearest)
			{
				return nullptr;
			}
			continue;
		}

		if (Rule.Type == EPCGExSelectorRuleType::Range)
		{
			RangeColumns.Add(static_cast<const PCGExSelectorRuleBased::FRangeColumn*>(Column.Get()));
		}
		else if (Rule.Type == EPCGExSelectorRuleType::Nearest)
		{
			++NumNearestColumns;
		}
		NewShared->Columns[R] = Column;
	}

	// The Nearest pick asked to measure and no rule can: "the first entry" is not an answer to that.
	if (Config.Pick == EPCGExSelectorRulePick::Nearest && NumNearestRules > 0 && NumNearestColumns == 0)
	{
		return nullptr;
	}

	NewShared->EntryWeights.SetNumZeroed(N);
	NewShared->EntryVolumes.SetNumZeroed(N);
	NewShared->ValidEntryIndices.Reserve(N);

	const double MaxVolume = TNumericLimits<double>::Max();
	const bool bReadsWeights = PCGExSelectorRuleBased::PickReadsWeights(Config);

	for (int32 i = 0; i < N; ++i)
	{
		const FPCGExAssetCollectionEntry* Entry = Target->Entries[i];
		if (!Entry)
		{
			continue;
		}

		bool bResolved = true;
		for (const TSharedPtr<FPCGExSelectorRuleColumn>& Column : NewShared->Columns)
		{
			if (Column.IsValid() && !Column->EntryResolved[i])
			{
				bResolved = false;
				break;
			}
		}

		double Weight = 1.0;
		if (bResolved && bReadsWeights)
		{
			switch (Config.WeightSource)
			{
			case EPCGExSelectorRuleWeightSource::EntryWeight:
				Weight = PCGExCollections::Selectors::EntryEffectiveWeight(Entry);
				break;
			case EPCGExSelectorRuleWeightSource::Property:
				// As with the authored Weight, an entry that weighs nothing is not in the pool.
				bResolved = Entry->TryGetPropertyValue<double>(Collection, Config.WeightPropertyName, Weight) && Weight > 0.0;
				break;
			case EPCGExSelectorRuleWeightSource::Uniform:
				Weight = 1.0;
				break;
			default:
				return nullptr;
			}
		}
		if (!bResolved)
		{
			continue;
		}

		// A range meant as "any value" overflows a double; held to the largest finite one it still ties with its
		// peers, and a zero width still makes the product 0.
		double Volume = 1.0;
		for (const PCGExSelectorRuleBased::FRangeColumn* RangeColumn : RangeColumns)
		{
			const double Width = FMath::Min(RangeColumn->Maxs[i] - RangeColumn->Mins[i], MaxVolume);
			Volume = FMath::Min(Volume * Width, MaxVolume);
		}

		NewShared->EntryWeights[i] = Weight;
		NewShared->EntryVolumes[i] = Volume;
		NewShared->ValidEntryIndices.Add(i);
	}

	// Caller (op's PrepareForData -> OnSharedDataMissing) reports the error when Shared is null.
	if (NewShared->ValidEntryIndices.IsEmpty())
	{
		return nullptr;
	}

	return NewShared;
}

#pragma endregion

#pragma region UPCGExSelectorRuleBasedFactoryData

TSharedPtr<FPCGExEntryPickerOperation> UPCGExSelectorRuleBasedFactoryData::CreateEntryOperation(FPCGExContext* InContext) const
{
	return PCGExSelectorRuleBased::CreateOperation(Config, InContext);
}

TSharedPtr<PCGExCollections::FSelectorSharedData> UPCGExSelectorRuleBasedFactoryData::BuildSharedData(
	const UPCGExAssetCollection* Collection,
	const PCGExAssetCollection::FCategory* Target) const
{
	return PCGExSelectorRuleBased::BuildSharedData(Config, Collection, Target);
}

#pragma endregion

#pragma region UPCGExSelectorRuleBasedFactoryProviderSettings

UPCGExFactoryData* UPCGExSelectorRuleBasedFactoryProviderSettings::CreateFactory(FPCGExContext* InContext, UPCGExFactoryData* InFactory) const
{
	// The pairings that run but do nothing useful; each said once per execution, not once per input.
	const bool bHasNearestRule = Config.Rules.ContainsByPredicate([](const FPCGExSelectorRule& Rule) { return Rule.Type == EPCGExSelectorRuleType::Nearest; });
	if (Config.Pick == EPCGExSelectorRulePick::First && bHasNearestRule)
	{
		PCGEX_LOG_INVALID_INPUT(InContext, FTEXT("Selector : Rule-Based -- Nearest rules do nothing under the First pick."))
	}
	else if (Config.Pick == EPCGExSelectorRulePick::Nearest && !bHasNearestRule)
	{
		PCGEX_LOG_INVALID_INPUT(InContext, FTEXT("Selector : Rule-Based -- the Nearest pick has no Nearest rule: every entry is at the same distance."))
	}
	else if (Config.Pick == EPCGExSelectorRulePick::Narrowest && !Config.Rules.ContainsByPredicate([](const FPCGExSelectorRule& Rule) { return Rule.Type == EPCGExSelectorRuleType::Range; }))
	{
		PCGEX_LOG_INVALID_INPUT(InContext, FTEXT("Selector : Rule-Based -- the Narrowest pick has no Range rule: every entry is as narrow as the others, and the pick is a plain draw."))
	}

	UPCGExSelectorRuleBasedFactoryData* NewFactory = InContext->ManagedObjects->New<UPCGExSelectorRuleBasedFactoryData>();
	NewFactory->BaseConfig = BaseConfig;
	NewFactory->Config = Config;
	return Super::CreateFactory(InContext, NewFactory);
}

#if WITH_EDITOR
FString UPCGExSelectorRuleBasedFactoryProviderSettings::GetDisplayName() const
{
	switch (Config.Pick)
	{
	case EPCGExSelectorRulePick::First:
		return TEXT("Select : First by Rules");
	case EPCGExSelectorRulePick::Random:
		return TEXT("Select : Random by Rules");
	case EPCGExSelectorRulePick::Narrowest:
		return TEXT("Select : Narrowest by Rules");
	case EPCGExSelectorRulePick::Nearest:
		return TEXT("Select : Nearest by Rules");
	default:
		return TEXT("Select : Rule-Based");
	}
}
#endif

#pragma endregion
