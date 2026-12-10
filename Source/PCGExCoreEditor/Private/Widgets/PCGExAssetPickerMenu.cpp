// Copyright 2026 Timothé Lapetite and contributors
// Released under the MIT license https://opensource.org/license/MIT/

#include "Widgets/PCGExAssetPickerMenu.h"

#include "AssetRegistry/AssetData.h"
#include "AssetToolsModule.h"
#include "ContentBrowserModule.h"
#include "Factories/Factory.h"
#include "Framework/Application/SlateApplication.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "IAssetTools.h"
#include "IContentBrowserSingleton.h"
#include "Modules/ModuleManager.h"
#include "Styling/AppStyle.h"
#include "UObject/Package.h"
#include "Widgets/Layout/SBox.h"

#define LOCTEXT_NAMESPACE "PCGExAssetPickerMenu"

namespace PCGExAssetPickerMenu
{
	/** One exit for every row, so no path can leave a menu up. */
	void Choose(UObject* InAsset, const FOnChosen& InOnChosen)
	{
		// DismissAllMenus, not one anchor: the picker is a WIDGET row rather than a menu entry, so it dismisses
		// nothing on its own, and a picker inside a submenu leaves the whole stack standing otherwise.
		if (FSlateApplication::IsInitialized())
		{
			FSlateApplication::Get().DismissAllMenus();
		}
		if (InAsset && InOnChosen)
		{
			InOnChosen(InAsset);
		}
	}

	TSharedRef<SWidget> MakePicker(FAssetPickerConfig&& InConfig, const UClass* InAllowedClass)
	{
		InConfig.SelectionMode = ESelectionMode::Single;
		InConfig.InitialAssetViewType = EAssetViewType::List;
		InConfig.bAllowNullSelection = false;

		if (InAllowedClass)
		{
			InConfig.Filter.bRecursiveClasses = true;
			InConfig.Filter.ClassPaths.Add(InAllowedClass->GetClassPathName());
		}

		FContentBrowserModule& ContentBrowserModule = FModuleManager::LoadModuleChecked<FContentBrowserModule>("ContentBrowser");

		return SNew(SBox)
			.WidthOverride(380.0f)
			.HeightOverride(420.0f)
			[
				ContentBrowserModule.Get().CreateAssetPicker(InConfig)
			];
	}

	void AddTo(FMenuBuilder& InMenuBuilder, const FEntry& InEntry, FOnChosen InOnChosen)
	{
		if (!InEntry.AssetClass)
		{
			return;
		}

		// Shared: the rows fire after this returns, from a menu the caller's anchor owns.
		const TSharedRef<FOnChosen> Chosen = MakeShared<FOnChosen>(MoveTemp(InOnChosen));

		InMenuBuilder.BeginSection(NAME_None, InEntry.Label);
		if (InEntry.FactoryClass)
		{
			const TWeakObjectPtr<const UClass> AssetClass = InEntry.AssetClass;
			const TSubclassOf<UFactory> FactoryClass = InEntry.FactoryClass;
			InMenuBuilder.AddMenuEntry(
				FText::Format(LOCTEXT("NewAssetRowFmt", "New {0}..."), InEntry.Label),
				InEntry.NewAssetTooltip,
				FSlateIcon(FAppStyle::GetAppStyleSetName(), "Icons.Plus"),
				FUIAction(FExecuteAction::CreateLambda([Chosen, AssetClass, FactoryClass]()
				{
					const UClass* Class = AssetClass.Get();
					if (!Class || !FactoryClass)
					{
						return;
					}
					// The asset is resolved BEFORE the caller acts on it: cancelling the dialog leaves nothing behind.
					UFactory* Factory = NewObject<UFactory>(GetTransientPackage(), FactoryClass);
					IAssetTools& AssetTools = FModuleManager::LoadModuleChecked<FAssetToolsModule>("AssetTools").Get();
					Choose(AssetTools.CreateAssetWithDialog(const_cast<UClass*>(Class), Factory), *Chosen);
				})));
		}
		InMenuBuilder.EndSection();

		FAssetPickerConfig PickerConfig;
		PickerConfig.OnAssetSelected = FOnAssetSelected::CreateLambda([Chosen](const FAssetData& AssetData)
		{
			// Loads it: callers record a live object, not a path.
			Choose(AssetData.GetAsset(), *Chosen);
		});

		InMenuBuilder.AddWidget(MakePicker(MoveTemp(PickerConfig), InEntry.AssetClass), FText::GetEmpty(), /*bInNoIndent*/ true);
	}

	TSharedRef<SWidget> Make(const FEntry& InEntry, FOnChosen InOnChosen)
	{
		FMenuBuilder MenuBuilder(/*bInShouldCloseWindowAfterMenuSelection*/ true, nullptr);
		AddTo(MenuBuilder, InEntry, MoveTemp(InOnChosen));
		return MenuBuilder.MakeWidget();
	}
}

#undef LOCTEXT_NAMESPACE
