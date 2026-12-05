// Copyright 2026 Timothé Lapetite and contributors
// Released under the MIT license https://opensource.org/license/MIT/

#pragma once

#include "CoreMinimal.h"

#include "PCGExCoreMacros.h"
#include "Core/PCGExContext.h"
#include "Core/PCGExElement.h"
#include "Core/PCGExSettings.h"

#include "PCGExMutateExecutingComponent.generated.h"

UENUM()
enum class EPCGExComponentGenerationTrigger : uint8
{
	GenerateOnLoad   = 0 UMETA(DisplayName = "Generate On Load", ToolTip="Generates when the component is loaded into the level, unless it was saved already generated."),
	GenerateOnDemand = 1 UMETA(DisplayName = "Generate On Demand", ToolTip="Generates only when requested, never on load."),
};

/**
 * Mutate Executing Component.
 * Writes settings onto the PCG component running the graph (its original, when partitioned) and tags onto its
 * owner, so a graph carries its own setup. Editor only: does nothing in a game world (PIE included) or in a build.
 * Values are compared first, so a generation that changes nothing dirties nothing. No data pins: ordered through
 * its execution dependency, with a dependency-only output for what must run after it.
 */
UCLASS(MinimalAPI, BlueprintType, ClassGroup = (Procedural), Category = "PCGEx|Misc", meta = (Keywords = "pcgex component owner actor tags editor only cook generation trigger on demand setup tracking landscape", PCGExNodeLibraryDoc = "utilities/mutate-executing-component"))
class UPCGExMutateExecutingComponentSettings : public UPCGExSettings
{
	GENERATED_BODY()

public:
	UPCGExMutateExecutingComponentSettings();

	//~Begin UObject interface
	virtual void PostLoad() override;
#if WITH_EDITOR
	virtual void PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent) override;
#endif
	//~End UObject interface

	//~Begin UPCGSettings
#if WITH_EDITOR
	PCGEX_NODE_INFOS(MutateExecutingComponent, "Mutate Executing Component", "Writes settings onto the PCG component running this graph, and tags onto its owner. Editor only: does nothing in PIE or in a build.");

	virtual EPCGSettingsType GetType() const override { return EPCGSettingsType::Generic; }
	virtual FLinearColor GetNodeTitleColor() const override;
#endif

protected:
#if WITH_EDITOR
	/** Always Execute decides whether the execution dependency pin is required. */
	virtual EPCGChangeType GetChangeTypeForProperty(FPropertyChangedEvent& PropertyChangedEvent) const override;
#endif

	virtual TArray<FPCGPinProperties> InputPinProperties() const override;
	virtual TArray<FPCGPinProperties> OutputPinProperties() const override;
	virtual FPCGElementPtr CreateElement() const override;
	//~End UPCGSettings

public:
	/** Run on every generation, wired or not. Off: only runs once its Execution Dependency pin is wired.
	 *  Always the opposite of Execution Dependency Required. */
	UPROPERTY(EditAnywhere, Category = Settings, meta = (PCG_NotOverridable))
	bool bAlwaysExecute = false;

	/** Removing `Key` also removes every `Key:Value` tag. Off: a removed tag must match exactly. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta = (PCG_Overridable))
	bool bRemoveValueTagsByKey = true;

	/** InlineEditConditionToggle shows no tooltip of its own: Generation Trigger carries it. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Settings|Component", meta = (PCG_Overridable, InlineEditConditionToggle))
	bool bSetGenerationTrigger = false;

	/** When enabled, sets the Generation Trigger. A component that generates at runtime is left alone. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Settings|Component", meta = (PCG_Overridable, EditCondition = "bSetGenerationTrigger"))
	EPCGExComponentGenerationTrigger GenerationTrigger = EPCGExComponentGenerationTrigger::GenerateOnDemand;

	/** InlineEditConditionToggle shows no tooltip of its own: Generate On Drop When On Demand carries it. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Settings|Component", meta = (PCG_Overridable, InlineEditConditionToggle))
	bool bSetGenerateOnDrop = false;

	/** When enabled, sets whether a Generate On Demand component still generates when dropped in the level. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Settings|Component", meta = (PCG_Overridable, EditCondition = "bSetGenerateOnDrop"))
	bool bGenerateOnDropWhenOnDemand = true;

	/** InlineEditConditionToggle shows no tooltip of its own: Editor Only carries it. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Settings|Component", meta = (PCG_Overridable, InlineEditConditionToggle))
	bool bSetEditorOnly = false;

	/** When enabled, sets the Is Editor Only flag: an editor-only component is excluded from non-editor builds.
	 *  On a partitioned component, each local component also gets it as it executes. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Settings|Component", meta = (PCG_Overridable, EditCondition = "bSetEditorOnly"))
	bool bEditorOnly = true;

	/** InlineEditConditionToggle shows no tooltip of its own: Only Track Itself carries it. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Settings|Component", meta = (PCG_Overridable, InlineEditConditionToggle))
	bool bSetOnlyTrackItself = false;

	/** When enabled, sets Only Track Itself: the component only refreshes on changes to its own owner. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Settings|Component", meta = (PCG_Overridable, EditCondition = "bSetOnlyTrackItself"))
	bool bOnlyTrackItself = true;

	/** InlineEditConditionToggle shows no tooltip of its own: Ignore Landscape Tracking carries it. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Settings|Component", meta = (PCG_Overridable, InlineEditConditionToggle))
	bool bSetIgnoreLandscapeTracking = false;

	/** When enabled, sets Ignore Landscape Tracking: landscape changes no longer refresh the component.
	 *  Off cannot restore tracking that the graph's own Ignore Landscape Tracking disables. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Settings|Component", meta = (PCG_Overridable, EditCondition = "bSetIgnoreLandscapeTracking"))
	bool bIgnoreLandscapeTracking = true;

	/** Comma separated tags added to the component's tags. `Key:Value` replaces the tags sharing its key. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Settings|Component", meta = (PCG_Overridable))
	FString AddComponentTags = TEXT("");

	/** Comma separated tags removed from the component's tags. A tag also in Add Component Tags is kept. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Settings|Component", meta = (PCG_Overridable))
	FString RemoveComponentTags = TEXT("");

	/** Comma separated tags added to the owning actor's Tags. `Key:Value` replaces the tags sharing its key. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Settings|Owner", meta = (PCG_Overridable))
	FString AddOwnerTags = TEXT("");

	/** Comma separated tags removed from the owning actor's Tags. A tag also in Add Owner Tags is kept. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Settings|Owner", meta = (PCG_Overridable))
	FString RemoveOwnerTags = TEXT("");

	/** When a tag changed, notify PCG components tracking the owner so they refresh; never this component.
	 *  Two components on one actor that undo each other's tags refresh each other on every generation. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta = (PCG_NotOverridable), AdvancedDisplay)
	bool bNotifyTagChanges = true;
};

struct FPCGExMutateExecutingComponentContext final : FPCGExContext
{
};

class FPCGExMutateExecutingComponentElement final : public IPCGExElement
{
protected:
	PCGEX_ELEMENT_CREATE_CONTEXT(MutateExecutingComponent)
	// Modify and the tracking broadcast are game-thread only; outside the editor the element does nothing.
	PCGEX_ELEMENT_MAIN_THREAD_ONLY(WITH_EDITOR)

	/** The component changes with no dependency-CRC change; a cached result would skip the write. */
	virtual bool IsCacheable(const UPCGSettings* InSettings) const override { return false; }

	virtual bool AdvanceWork(FPCGExContext* InContext, const UPCGExSettings* InSettings) const override;
};
