// Copyright 2026 Timothé Lapetite and contributors
// Released under the MIT license https://opensource.org/license/MIT/

#pragma once

#include "CoreMinimal.h"
#include "Containers/ArrayView.h"
#include "Containers/BitArray.h"
#include "Details/PCGExInputShorthandsDetails.h"
#include "Details/PCGExSettingsDetails.h"
#include "Metadata/PCGAttributePropertySelector.h"
#include "Metadata/PCGMetadataAttribute.h"
#include "Selectors/PCGExEntryPickerOperation.h"
#include "Selectors/PCGExSelectorFactoryProvider.h"
#include "Selectors/PCGExSelectorHelpers.h"
#include "Selectors/PCGExSelectorRangeTypes.h"
#include "Selectors/PCGExSelectorSharedData.h"
#include "Utils/PCGExCompare.h"
#include "Utils/PCGExCurveLookup.h"

#include "PCGExSelectorRuleBased.generated.h"

#pragma region Config

/** What a rule does with the entry property it reads. */
UENUM()
enum class EPCGExSelectorRuleType : uint8
{
	Compare = 0 UMETA(DisplayName = "Compare", ToolTip="Keeps the entries whose property satisfies a comparison with a per-point attribute."),
	Range   = 1 UMETA(DisplayName = "Range", ToolTip="Keeps the entries whose range holds a per-point value."),
	Nearest = 2 UMETA(DisplayName = "Nearest", ToolTip="Measures how far the property is from a per-point attribute. Scores under the Nearest pick, keeps the closest entries under Random and Narrowest, does nothing under First."),
	Curve   = 3 UMETA(DisplayName = "Curve", ToolTip="Samples the entry's Float Curve at a per-point value. The response scales the entry's draw weight; an entry at or below 0 is dropped."),
};

/** How one entry is chosen among those that pass every rule. */
UENUM()
enum class EPCGExSelectorRulePick : uint8
{
	First     = 0 UMETA(DisplayName = "First", ToolTip="The first entry, in category order."),
	Random    = 1 UMETA(DisplayName = "Random", ToolTip="A draw in proportion to the entries' weight."),
	Narrowest = 2 UMETA(DisplayName = "Narrowest", ToolTip="The entry whose Range rules span the least (product of their widths). Ties are drawn by weight."),
	Nearest   = 3 UMETA(DisplayName = "Nearest", ToolTip="The entry at the smallest summed distance over the Nearest rules."),
};

/** Which entries the Nearest pick chooses among. */
UENUM()
enum class EPCGExSelectorRulePool : uint8
{
	Best      = 0 UMETA(DisplayName = "Best", ToolTip="The nearest entry; the first one in category order on a tie."),
	TopK      = 1 UMETA(DisplayName = "Top K", ToolTip="A draw by weight among the K nearest entries."),
	Tolerance = 2 UMETA(DisplayName = "Tolerance", ToolTip="A draw by weight among the entries within a ratio of the nearest distance."),
};

/** Where an entry's draw weight comes from. */
UENUM()
enum class EPCGExSelectorRuleWeightSource : uint8
{
	EntryWeight = 0 UMETA(DisplayName = "Entry Weight", ToolTip="The entry's authored Weight, plus one, as every selector counts it."),
	Property    = 1 UMETA(DisplayName = "Property", ToolTip="A numeric collection property. An entry at or below 0 is left out, like an entry without the property."),
	Uniform     = 2 UMETA(DisplayName = "Uniform", ToolTip="Every entry weighs the same."),
};

/**
 * One rule: a per-point query tested against a collection property of each entry.
 * An entry that lacks the property (no override and no collection default) is never picked.
 */
USTRUCT(BlueprintType)
struct PCGEXCOLLECTIONS_API FPCGExSelectorRule
{
	GENERATED_BODY()

	/** What the rule does with the entry property. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta=(PCG_Overridable))
	EPCGExSelectorRuleType Type = EPCGExSelectorRuleType::Range;

	/** How each entry's range is read: two numeric properties, or one vector / Range property (X start, Y end). */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta=(PCG_Overridable, EditCondition="Type == EPCGExSelectorRuleType::Range", EditConditionHides))
	EPCGExRangeSourceMode RangeSource = EPCGExRangeSourceMode::Vector2;

	/** Collection property read on each entry. An XX range reads its start here. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta=(PCG_Overridable))
	FName PropertyName = NAME_None;

	/** Collection property holding the end of an XX range. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta=(PCG_Overridable, DisplayName=" └─ End Property", EditCondition="Type == EPCGExSelectorRuleType::Range && RangeSource == EPCGExRangeSourceMode::TwoNumerics", EditConditionHides))
	FName MaxPropertyName = NAME_None;

	/** Which ends of the range match. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta=(PCG_Overridable, EditCondition="Type == EPCGExSelectorRuleType::Range", EditConditionHides))
	EPCGExRangeBoundaryMode Boundary = EPCGExRangeBoundaryMode::OpenOpen;

	/** Per-point number: the value a Range rule looks for, or the time a Curve rule samples at. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta=(PCG_Overridable, EditCondition="Type == EPCGExSelectorRuleType::Range || Type == EPCGExSelectorRuleType::Curve", EditConditionHides))
	FPCGExInputShorthandSelectorDouble Value = FPCGExInputShorthandSelectorDouble(FName("$Density"), 1.0, true);

	/** Per-point attribute tested against the property, read as the property's own type. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta=(PCG_Overridable, EditCondition="Type == EPCGExSelectorRuleType::Compare || Type == EPCGExSelectorRuleType::Nearest", EditConditionHides))
	FPCGAttributePropertyInputSelector Attribute;

	/** Reads as: attribute, comparison, property. Ordered comparisons on vectors compare lengths; ~= on names and
	 *  strings compares lengths. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta=(PCG_Overridable, EditCondition="Type == EPCGExSelectorRuleType::Compare", EditConditionHides))
	EPCGExComparison Comparison = EPCGExComparison::StrictlyEqual;

	/** Tolerance of the nearly-equal comparisons. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta=(PCG_Overridable, ClampMin=0, EditCondition="Type == EPCGExSelectorRuleType::Compare && (Comparison == EPCGExComparison::NearlyEqual || Comparison == EPCGExComparison::NearlyNotEqual)", EditConditionHides))
	double Tolerance = DBL_COMPARE_TOLERANCE;

	/** Multiplier on this rule's distance when the Nearest pick sums them. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta=(PCG_Overridable, ClampMin=0, UIMin=0, EditCondition="Type == EPCGExSelectorRuleType::Nearest", EditConditionHides))
	double Weight = 1.0;

	/** Remap both sides to 0..1 over their own observed range before measuring. Float, vector and rotator only. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta=(PCG_Overridable, EditCondition="Type == EPCGExSelectorRuleType::Nearest", EditConditionHides))
	bool bNormalize = false;
};

/** Selector-specific configuration, shared verbatim between the palette node and the factory data. */
USTRUCT(BlueprintType)
struct PCGEXCOLLECTIONS_API FPCGExSelectorRuleBasedConfig
{
	GENERATED_BODY()

	FPCGExSelectorRuleBasedConfig()
		: Rules({FPCGExSelectorRule()})
	{
	}

	/** An entry must pass every rule. Order matters to a Nearest rule under Random and Narrowest: it only sees what
	 *  the rules above it left. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta=(PCG_Overridable))
	TArray<FPCGExSelectorRule> Rules;

	/** How one entry is chosen among those that pass every rule. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta=(PCG_Overridable))
	EPCGExSelectorRulePick Pick = EPCGExSelectorRulePick::Random;

	/** Which entries the Nearest pick chooses among. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta=(PCG_Overridable, DisplayName=" └─ Pool", EditCondition="Pick == EPCGExSelectorRulePick::Nearest", EditConditionHides))
	EPCGExSelectorRulePool Pool = EPCGExSelectorRulePool::Best;

	/** Size of the pool (rounded, clamped to 1..N). Entries tied with the K-th are kept too. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta=(PCG_Overridable, EditCondition="Pick == EPCGExSelectorRulePick::Nearest && Pool == EPCGExSelectorRulePool::TopK", EditConditionHides))
	FPCGExInputShorthandSelectorDouble TopK = FPCGExInputShorthandSelectorDouble(NAME_None, 3.0, false);

	/** Pool = entries whose distance is at most nearest * (1 + Tolerance). 0 keeps exact ties only. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta=(PCG_Overridable, EditCondition="Pick == EPCGExSelectorRulePick::Nearest && Pool == EPCGExSelectorRulePool::Tolerance", EditConditionHides))
	FPCGExInputShorthandSelectorDouble Tolerance = FPCGExInputShorthandSelectorDouble(NAME_None, 0.1, false);

	/** Where an entry's draw weight comes from. Only shown for the picks that draw; the others never read it. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta=(PCG_Overridable, EditCondition="Pick == EPCGExSelectorRulePick::Random || Pick == EPCGExSelectorRulePick::Narrowest || (Pick == EPCGExSelectorRulePick::Nearest && Pool != EPCGExSelectorRulePool::Best)", EditConditionHides))
	EPCGExSelectorRuleWeightSource WeightSource = EPCGExSelectorRuleWeightSource::EntryWeight;

	/** Numeric collection property supplying each entry's draw weight. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta=(PCG_Overridable, DisplayName=" └─ Weight Property", EditCondition="WeightSource == EPCGExSelectorRuleWeightSource::Property && (Pick == EPCGExSelectorRulePick::Random || Pick == EPCGExSelectorRulePick::Narrowest || (Pick == EPCGExSelectorRulePick::Nearest && Pool != EPCGExSelectorRulePool::Best))", EditConditionHides))
	FName WeightPropertyName = NAME_None;

	/** How Curve rules evaluate their curves (direct rich-curve eval vs baked lookup table). */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta=(PCG_NotOverridable, ShowOnlyInnerProperties))
	FPCGExCurveLookupDetails CurveLookup = FPCGExCurveLookupDetails(EPCGExCurveLUTMode::Lookup, 64);
};

#pragma endregion

#pragma region Shared data

/** Per-entry values of one rule's property, parallel to Target->Entries. Concrete layouts live with the builders. */
class FPCGExSelectorRuleColumn : public TSharedFromThis<FPCGExSelectorRuleColumn>
{
public:
	EPCGMetadataTypes ValueType = EPCGMetadataTypes::Unknown;
	int32 ResolvedCount = 0;
	TBitArray<> EntryResolved;

	virtual ~FPCGExSelectorRuleColumn() = default;
};

/** Collection-derived state for Rule-Based selection, built once per (Factory, Category). */
class FPCGExRuleBasedSharedData : public PCGExCollections::FSelectorSharedData
{
public:
	// Parallel to Config.Rules. Null only for a Nearest rule that resolved on no entry (the rule is skipped).
	TArray<TSharedPtr<FPCGExSelectorRuleColumn>> Columns;

	// Entries that resolved every live rule and the weight source, in ascending order.
	TArray<int32> ValidEntryIndices;

	// Draw weight per entry; 0 for entries left out of ValidEntryIndices.
	TArray<double> EntryWeights;

	// Product of the Range rules' widths per entry (1 without a Range rule), held to the largest finite double.
	TArray<double> EntryVolumes;
};

#pragma endregion

#pragma region Op

/** Per-scope scratch for Rule-Based picks. Ops fall back to a per-pick local instance when none is provided. */
class FPCGExRuleBasedScratch : public FPCGExPickerScratchBase
{
public:
	using FCandidateArray = TArray<int32, TInlineAllocator<64>>;
	using FPoolArray = TArray<int32, TInlineAllocator<32>>;

	FCandidateArray Candidates;
	TArray<double, TInlineAllocator<64>> Scale;     // Curve response per entry, indexed like Target->Entries
	TArray<double, TInlineAllocator<64>> Distances; // parallel to the candidates being measured
	TArray<double, TInlineAllocator<64>> Cumulative;
	FPoolArray Pool;
	TArray<double, TInlineAllocator<32>> KHeap;
};

/** One live rule bound to a facade. Immutable after init: everything a pick mutates lives in the scratch. */
class FPCGExSelectorRuleEvaluator
{
public:
	virtual ~FPCGExSelectorRuleEvaluator() = default;

	/** True when the rule reads the same query for every point. */
	virtual bool IsConstant() const
	{
		return false;
	}

	/** Drop from S.Candidates the entries this rule rejects, keeping their order. Candidates are never empty on entry. */
	virtual void Filter(int32 PointIndex, FPCGExRuleBasedScratch& S) const = 0;

	/** Nearest rules: add this rule's weighted distance for every candidate. InOutDistances is parallel to Candidates. */
	virtual void Accumulate(int32 PointIndex, TConstArrayView<int32> Candidates, TArrayView<double> InOutDistances) const
	{
	}
};

/**
 * Shared base of the Rule-Based picker operations. Narrows the valid entries through the rules
 * (availability first on the quota path), then hands what is left to the subclass's pick policy.
 */
class FPCGExEntryRuleBasedPickerOpBase : public PCGExCollections::Selectors::TTypedSharedPickerOpBase<FPCGExRuleBasedSharedData>
{
public:
	// Copied from the factory before PrepareForData.
	FPCGExSelectorRuleBasedConfig Config;

	// What the log calls this selector. The selectors that delegate here set their own name.
	FString LogLabel = TEXT("Selector : Rule-Based");

	// Whole error logged when no shared data could be built; empty for the Rule-Based wording.
	FText SharedDataMissingText;

	virtual TSharedPtr<FPCGExPickerScratchBase> CreateScratchForScope(int32 MaxPointsInScope) const override;

	virtual int32 Pick(int32 PointIndex, int32 Seed, FPCGExPickerScratchBase* Scratch = nullptr) const override;
	virtual int32 PickFiltered(int32 PointIndex, int32 Seed, const FPCGExPickAvailability& InAvailability, FPCGExPickerScratchBase* Scratch = nullptr) const override;

protected:
	/** What the rules left for one pick. Indices are category-local (Target->Entries space). */
	struct FCandidates
	{
		TConstArrayView<int32> Indices;
		const double* Scale = nullptr; // Curve response per entry; null without a Curve rule
		bool bInvariant = false;       // the point-invariant list as built at init, untouched by availability
	};

	// Rules that narrow, in rule order: Compare, Range and Curve always, Nearest under Random and Narrowest.
	TArray<TSharedPtr<FPCGExSelectorRuleEvaluator>> Filters;

	// Nearest rules under the Nearest pick.
	TArray<TSharedPtr<FPCGExSelectorRuleEvaluator>> Scorers;

	bool bHasCurves = false;

	// Every filter reads a constant query: the candidates are the same for every point and built once at init.
	bool bInvariantFilters = false;
	TArray<int32> InvariantCandidates;
	TArray<double> InvariantScale;

	virtual void OnSharedDataMissing(FPCGExContext* InContext) const override;
	virtual bool OnInitForData(FPCGExContext* InContext, const TSharedRef<PCGExData::FFacade>& InDataFacade) override;

	/** Category-local index of the entry picked among C (never empty), or INDEX_NONE. */
	virtual int32 PickAmong(int32 PointIndex, int32 Seed, const FCandidates& C, FPCGExRuleBasedScratch& S) const = 0;

	/** Whether PickAmong reads the scratch when handed the point-invariant candidates. False lets a scope skip allocating one. */
	virtual bool PickUsesScratchWhenInvariant() const
	{
		return true;
	}

	/** S.Candidates = Entries, minus the unavailable ones on the quota path. */
	static void SeedCandidates(TConstArrayView<int32> Entries, const FPCGExPickAvailability* Availability, FPCGExRuleBasedScratch& S);

	bool Gather(int32 PointIndex, const FPCGExPickAvailability* Availability, FPCGExRuleBasedScratch& S, FCandidates& Out) const;
	int32 Resolve(int32 PointIndex, int32 Seed, const FPCGExPickAvailability* Availability, FPCGExPickerScratchBase* Scratch) const;
	int32 ResolveWith(int32 PointIndex, int32 Seed, const FPCGExPickAvailability* Availability, FPCGExRuleBasedScratch& S) const;

	FORCEINLINE double DrawWeight(const FCandidates& C, const int32 EntryIndex) const
	{
		const double W = Shared->EntryWeights[EntryIndex];
		return C.Scale ? W * C.Scale[EntryIndex] : W;
	}

	/** Running totals of the entries' draw weights into OutCumulative (parallel to Entries); returns the total. */
	template <typename ArrayType>
	double AccumulateWeights(TConstArrayView<int32> Entries, const FCandidates& C, ArrayType& OutCumulative) const
	{
		OutCumulative.Reset();
		double TotalWeight = 0.0;
		for (const int32 EntryIndex : Entries)
		{
			TotalWeight += DrawWeight(C, EntryIndex);
			OutCumulative.Add(TotalWeight);
		}
		return TotalWeight;
	}

	/** Weighted draw over an ordered list of entries. Returns a category-local index, or INDEX_NONE when nothing weighs. */
	int32 DrawAmong(TConstArrayView<int32> Entries, const FCandidates& C, int32 Seed, FPCGExRuleBasedScratch& S) const;
};

/** First candidate in category order. */
class FPCGExEntryRuleFirstPickerOp : public FPCGExEntryRuleBasedPickerOpBase
{
protected:
	virtual bool PickUsesScratchWhenInvariant() const override
	{
		return false;
	}

	virtual int32 PickAmong(int32 PointIndex, int32 Seed, const FCandidates& C, FPCGExRuleBasedScratch& S) const override;
};

/** Weighted draw among the candidates. */
class FPCGExEntryRuleRandomPickerOp : public FPCGExEntryRuleBasedPickerOpBase
{
protected:
	// Cumulative weights over InvariantCandidates: an invariant pick is a single roll.
	TArray<double> InvariantCumulative;
	double InvariantTotalWeight = 0.0;

	virtual bool PickUsesScratchWhenInvariant() const override
	{
		return false;
	}

	virtual bool OnInitForData(FPCGExContext* InContext, const TSharedRef<PCGExData::FFacade>& InDataFacade) override;
	virtual int32 PickAmong(int32 PointIndex, int32 Seed, const FCandidates& C, FPCGExRuleBasedScratch& S) const override;
};

/** Candidate whose Range rules span the least; weighted draw on ties. */
class FPCGExEntryRuleNarrowestPickerOp : public FPCGExEntryRuleBasedPickerOpBase
{
protected:
	// The narrowest bucket of InvariantCandidates and its total weight: an invariant pick is a single roll.
	FPCGExRuleBasedScratch::FPoolArray InvariantBucket;
	double InvariantBucketWeight = 0.0;

	virtual bool PickUsesScratchWhenInvariant() const override
	{
		return false;
	}

	virtual bool OnInitForData(FPCGExContext* InContext, const TSharedRef<PCGExData::FFacade>& InDataFacade) override;
	virtual int32 PickAmong(int32 PointIndex, int32 Seed, const FCandidates& C, FPCGExRuleBasedScratch& S) const override;

	/** The candidates whose volume ties with the smallest one, in category order. Never empty for a non-empty input. */
	void GatherNarrowest(TConstArrayView<int32> Candidates, FPCGExRuleBasedScratch::FPoolArray& OutBucket) const;

	double BucketWeight(TConstArrayView<int32> Bucket, const FCandidates& C) const;

	/** Weighted draw in a bucket; its first entry when it holds a single one or weighs nothing. */
	int32 DrawFromBucket(TConstArrayView<int32> Bucket, double TotalWeight, const FCandidates& C, int32 Seed) const;
};

/** Candidate at the smallest summed distance; the first one on a tie. Base of the pooled variants. */
class FPCGExEntryRuleNearestPickerOp : public FPCGExEntryRuleBasedPickerOpBase
{
protected:
	// Per-point size of the pool; only the pooled variants init and read it.
	TSharedPtr<PCGExDetails::TSettingValue<double>> PoolSizeGetter;

	bool InitPoolSize(const FPCGExInputShorthandSelectorDouble& PoolSize, const TSharedRef<PCGExData::FFacade>& InDataFacade);

	/** Fill S.Distances (parallel to C.Indices) with every candidate's summed distance. */
	void Score(int32 PointIndex, const FCandidates& C, FPCGExRuleBasedScratch& S) const;

	/** Weighted draw among the candidates whose scored distance is at most Cutoff. */
	int32 DrawWithin(double Cutoff, const FCandidates& C, int32 Seed, FPCGExRuleBasedScratch& S) const;

	virtual int32 PickAmong(int32 PointIndex, int32 Seed, const FCandidates& C, FPCGExRuleBasedScratch& S) const override;
};

/** Weighted draw among the K nearest candidates (plus ties at the K-th distance). */
class FPCGExEntryRuleNearestTopKPickerOp : public FPCGExEntryRuleNearestPickerOp
{
protected:
	virtual bool OnInitForData(FPCGExContext* InContext, const TSharedRef<PCGExData::FFacade>& InDataFacade) override;
	virtual int32 PickAmong(int32 PointIndex, int32 Seed, const FCandidates& C, FPCGExRuleBasedScratch& S) const override;
};

/** Weighted draw among the candidates within a ratio of the nearest distance. */
class FPCGExEntryRuleNearestTolerancePickerOp : public FPCGExEntryRuleNearestPickerOp
{
protected:
	virtual bool OnInitForData(FPCGExContext* InContext, const TSharedRef<PCGExData::FFacade>& InDataFacade) override;
	virtual int32 PickAmong(int32 PointIndex, int32 Seed, const FCandidates& C, FPCGExRuleBasedScratch& S) const override;
};

namespace PCGExSelectorRuleBased
{
	/**
	 * The picker operation a config asks for, Config already copied in. Null (and an error, when InContext is set)
	 * when Pick or Pool holds a value this build doesn't know.
	 */
	TSharedPtr<FPCGExEntryRuleBasedPickerOpBase> CreateOperation(const FPCGExSelectorRuleBasedConfig& Config, FPCGExContext* InContext);

	/** Collection-derived state of a config for one category. Null when the config leaves nothing to pick there. */
	TSharedPtr<PCGExCollections::FSelectorSharedData> BuildSharedData(
		const FPCGExSelectorRuleBasedConfig& Config,
		const UPCGExAssetCollection* Collection,
		const PCGExAssetCollection::FCategory* Target);
}

#pragma endregion

#pragma region Factory + provider

/**
 * Factory data for Rule-Based selection: a list of rules matching per-point queries against collection
 * properties, then one pick among the entries that pass them all.
 */
UCLASS(BlueprintType, ClassGroup = (Procedural), Category="PCGEx|Data")
class PCGEXCOLLECTIONS_API UPCGExSelectorRuleBasedFactoryData : public UPCGExSelectorFactoryData
{
	GENERATED_BODY()

public:
	UPROPERTY()
	FPCGExSelectorRuleBasedConfig Config;

	virtual TSharedPtr<FPCGExEntryPickerOperation> CreateEntryOperation(FPCGExContext* InContext) const override;

	virtual TSharedPtr<PCGExCollections::FSelectorSharedData> BuildSharedData(
		const UPCGExAssetCollection* Collection,
		const PCGExAssetCollection::FCategory* Target) const override;
};

/**
 * Palette node: "Selector : Rule-Based".
 */
UCLASS(BlueprintType, ClassGroup = (Procedural), Category="PCGEx|Collections|Distribution", meta=(PCGExNodeLibraryDoc="staging/selectors/selector-rule-based"))
class PCGEXCOLLECTIONS_API UPCGExSelectorRuleBasedFactoryProviderSettings : public UPCGExSelectorFactoryProviderSettings
{
	GENERATED_BODY()

public:
	//~Begin UPCGSettings
#if WITH_EDITOR
	PCGEX_NODE_INFOS_CUSTOM_SUBTITLE(
		SelectorRuleBased, "Selector : Rule-Based",
		"Pick among the entries whose properties pass a list of rules: comparisons, ranges, nearest values and weight curves, each against a per-point value.",
		FName(GetDisplayName()))
#endif
	//~End UPCGSettings

	/** Selector-specific configuration. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta=(PCG_Overridable, ShowOnlyInnerProperties))
	FPCGExSelectorRuleBasedConfig Config;

	/** Shared distribution configuration (seed, entry distribution, categories). */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta=(PCG_Overridable, ShowOnlyInnerProperties))
	FPCGExSelectorFactoryBaseConfig BaseConfig;

	virtual UPCGExFactoryData* CreateFactory(FPCGExContext* InContext, UPCGExFactoryData* InFactory) const override;

#if WITH_EDITOR
	virtual FString GetDisplayName() const override;
#endif
};

#pragma endregion
