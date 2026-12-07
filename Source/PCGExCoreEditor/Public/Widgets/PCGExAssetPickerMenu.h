// Copyright 2026 Timothé Lapetite and contributors
// Released under the MIT license https://opensource.org/license/MIT/

#pragma once

#include "CoreMinimal.h"
#include "Templates/Function.h"
#include "Templates/SubclassOf.h"

class FMenuBuilder;
class SWidget;
class UFactory;
struct FAssetPickerConfig;

/** Asset choice inside a menu: the content browser's picker, sized, behind an optional "New ..." row. */
namespace PCGExAssetPickerMenu
{
	/** One asset choice a menu offers. */
	struct FEntry
	{
		/** Assets of this class and its children. */
		const UClass* AssetClass = nullptr;

		/** Section heading, and the noun of the "New <Label>..." row. */
		FText Label;

		/** Factory behind the "New <Label>..." row; unset leaves the row out. */
		TSubclassOf<UFactory> FactoryClass;

		FText NewAssetTooltip;
	};

	using FOnChosen = TFunction<void(UObject*)>;

	/** The content browser's asset picker in a fixed box: an unsized picker has nothing to size against in a
	 *  menu and collapses. Single selection, list view, no null row; InAllowedClass narrows the filter. */
	PCGEXCOREEDITOR_API TSharedRef<SWidget> MakePicker(FAssetPickerConfig&& InConfig, const UClass* InAllowedClass = nullptr);

	/** Append the choice to a menu: the "New <Label>..." row (a modal factory dialog; cancelling creates
	 *  nothing), then the picker. InOnChosen fires once with a LOADED asset, after every open menu was dismissed. */
	PCGEXCOREEDITOR_API void AddTo(FMenuBuilder& InMenuBuilder, const FEntry& InEntry, FOnChosen InOnChosen);

	/** A menu holding just that choice. */
	PCGEXCOREEDITOR_API TSharedRef<SWidget> Make(const FEntry& InEntry, FOnChosen InOnChosen);
}
