// Copyright 2026 Timothé Lapetite and contributors
// Released under the MIT license https://opensource.org/license/MIT/

#pragma once

#include "CoreMinimal.h"
#include "PCGPin.h"
#include "UObject/SoftObjectPath.h"

#include "PCGExCoreMacros.h"
#include "Core/PCGExContext.h"
#include "Core/PCGExElement.h"
#include "Details/PCGExPartitionDetails.h"
#include "Helpers/PCGExDataCacheHelpers.h"

#include "PCGExGetCachedData.generated.h"

namespace PCGExMT
{
	class FMainThreadPoll;
}

/**
 * Get Cached Data.
 * Reads data stored on the target actor's PCGEx Data Cache component by Set Cached Data. The cache is empty on
 * the first generation, so branch on the Status pin. Data pins with nothing to output are deactivated.
 * Cached data is handed out by pointer, so the cache is a hidden second consumer: a downstream node with
 * Steal Data enabled would mutate the persisted objects in place. The target is resolved and read on the
 * game thread, staging happens off-thread. With Wait Timeout enabled the node pauses until the entries are
 * readable or the timeout elapses, so the graph that writes them can run in between.
 */
UCLASS(MinimalAPI, BlueprintType, ClassGroup = (Procedural), Category = "PCGEx|Misc", meta = (Keywords = "pcgex cache read restore previous generation data", PCGExNodeLibraryDoc = "utilities/data-cache/get-cached-data"))
class UPCGExGetCachedDataSettings : public UPCGExDataCacheSettingsBase
{
	GENERATED_BODY()

	friend class FPCGExGetCachedDataElement;

public:
	/** A reader defaults to Input: it names its hosts through the Target Actor pin. */
	UPCGExGetCachedDataSettings();

	//~Begin UPCGSettings
#if WITH_EDITOR
	PCGEX_NODE_INFOS(GetCachedData, "Get Cached Data", "Reads data stored on the target actor's PCGEx Data Cache component by Set Cached Data. Empty on the first generation; branch on the Status pin.");

	virtual EPCGSettingsType GetType() const override { return EPCGSettingsType::Generic; }
	virtual FLinearColor GetNodeTitleColor() const override;
#endif

	virtual FString GetAdditionalTitleInformation() const override;

	/** Data pins with nothing on them gray out instead of vanishing, so downstream wires survive a cache miss. */
	virtual bool OutputPinsCanBeDeactivated() const override { return true; }

protected:
#if WITH_EDITOR
	/** Custom Output Pins shifts the pin indices that data pin culling is compiled against. */
	virtual EPCGChangeType GetChangeTypeForProperty(FPropertyChangedEvent& PropertyChangedEvent) const override;
#endif

	virtual TArray<FPCGPinProperties> InputPinProperties() const override;
	virtual TArray<FPCGPinProperties> OutputPinProperties() const override;
	virtual FPCGElementPtr CreateElement() const override;
	//~End UPCGSettings

public:
	/** ID to read. Must match the ID used on Set Cached Data. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta = (PCG_Overridable, EditCondition = "!bReadAllEntries"))
	FName CacheID = FName("Default");

	/** Read every entry on the cache instead of a single ID. Enable Tag With Cache ID to tell them apart. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta = (PCG_Overridable))
	bool bReadAllEntries = false;

	/** Read '<PartitionId>_<CacheID>' for every entry of Partitions instead of the bare ID. Only the keys change;
	 *  the host is still the Target, and data still routes by the pin label it was stored with. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta = (PCG_Overridable, EditCondition = "!bReadAllEntries"))
	bool bPrefixWithPartitionId = false;

	/** Partitions to read, relative to the executing component's own cell; one key each, all read at once. 2D and 3D
	 *  ids differ ('size_x_y' vs 'size_x_y_z'): force one here when the Set ran with another 2D setting. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta = (EditCondition = "IsPartitionEditable()", EditConditionHides))
	TArray<FPCGExPartitionQuery> Partitions = {FPCGExPartitionQuery{}};

	/** Wait for the cache. InlineEditConditionToggle shows no tooltip of its own: Wait Timeout carries it. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta = (PCG_NotOverridable, InlineEditConditionToggle))
	bool bWaitForCache = false;

	/** When enabled, pause until every requested entry is readable on every target (any entry, under Read All
	 *  Entries), or until this many seconds of real time have passed; whatever is readable is then output. In a game
	 *  world, a reference that does not resolve yet is waited for too. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta = (PCG_Overridable, EditCondition = "bWaitForCache", ClampMin = 0.001, UIMax = 30))
	double WaitTimeout = 1;

	/** Extra output pins: cached data whose stored pin label matches one exactly is routed there, the rest goes to
	 *  Out. Copy-paste the Set node's Custom Input Pins here. Out and Status are reserved. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta = (TitleProperty = "{Label}"))
	TArray<FPCGPinProperties> CustomOutputPins;

	/** Tag every output with 'CacheID:<id>' so entries can be told apart, mostly useful with Read All Entries. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Settings|Output")
	bool bTagWithCacheID = false;

	/** Emit a Status attribute set with Found, DataCount, ActorReference and CacheID: one row per target actor, and
	 *  per partition key when Prefix With Partition Id is on. A reference that does not resolve reads as not found. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Settings|Output")
	bool bOutputStatus = true;

	/** Hash every point of the outputs so cached nodes downstream survive a rewrite of identical data, and read-back
	 *  loops (Get, process, Set) can settle. Costs a pass over every point at each rewrite, and at every read in the
	 *  editor from hosts outside the persistent level. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Performance, meta = (PCG_NotOverridable, DisplayName = "Compute Full Data CRC"))
	bool bComputeFullDataCrc = false;

	/** Suppress the warning when a target holds some of the partition keys but not all of them. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Warnings and Errors")
	bool bQuietMissingPartitionWarning = false;

	/** Suppress the warning raised when Wait Timeout elapses. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Warnings and Errors")
	bool bQuietTimeoutWarning = false;

	/** Read All Entries reads every key, so the prefix has nothing to apply to. */
	bool IsPartitionPrefixed() const { return bPrefixWithPartitionId && !bReadAllEntries; }

	/** Partitions stays editable while the prefix is driven through its override pin, whatever the checkbox says. */
	UFUNCTION()
	bool IsPartitionEditable() const;

	/** Custom output pins minus None labels, reserved labels and duplicates; the pins actually declared. */
	TArray<FPCGPinProperties> GetSanitizedCustomOutputPins() const;
};

struct FPCGExGetCachedDataContext final : FPCGExContext
{
	struct FStatusRow
	{
		FSoftObjectPath Actor;
		/** The key that was looked up, partition prefix included. None under Read All Entries. */
		FName CacheID = NAME_None;
		bool bFound = false;
		int32 DataCount = 0;
	};

	/** Keys to read, in order. Empty under Read All Entries, and when the partition prefix could not be resolved. */
	TArray<FName> Keys;

	/** Under Input, what the Target Actor pin references; read once, resolved on every availability check. */
	TArray<PCGExDataCache::FTargetReference> TargetReferences;

	/** Game world: a reference that does not resolve yet may still do so, and the wait holds for it. */
	bool bReferencesMayLoad = false;

	/** Cached data copied out on the game thread, pin = the label it was stored with. Doubles as the GC root:
	 *  StageOutput(None) does not root, and the cache may drop its own reference before we flush. */
	FPCGDataCollection Reads;

	/** One per target actor and key, then one per key for each reference that did not resolve; never empty, so
	 *  Status always has something to branch on. */
	TArray<FStatusRow> StatusRows;

	/** The wait is enabled and Boot found something missing: the read runs once, when the wait ends. */
	bool bDeferredRead = false;

	TSharedPtr<PCGExMT::FMainThreadPoll> Wait;

protected:
	virtual void AddExtraStructReferencedObjects(FReferenceCollector& Collector) override;
};

class FPCGExGetCachedDataElement final : public IPCGExElement
{
protected:
	PCGEX_ELEMENT_CREATE_CONTEXT(GetCachedData)
	// Target resolution touches actors; the read itself is a pointer copy. A deferred read runs from the poll's tick.
	PCGEX_ELEMENT_MAIN_THREAD_ONLY_IN_PREPARE()

	/** The cache changes with no dependency-CRC change; a cached result would be stale. */
	virtual bool IsCacheable(const UPCGSettings* InSettings) const override { return false; }

	/** Only with Compute Full Data CRC: a rewritten entry holds fresh objects, which only a content CRC tells from changed ones. */
	virtual bool ShouldComputeFullOutputDataCrc(FPCGContext* Context) const override;

	virtual bool Boot(FPCGExContext* InContext) const override;
	virtual bool AdvanceWork(FPCGExContext* InContext, const UPCGExSettings* InSettings) const override;
};
