// Copyright 2026 Timothé Lapetite and contributors
// Released under the MIT license https://opensource.org/license/MIT/

#include "AssemblyRoot/SPCGExAssemblyRootBar.h"

#include "Widgets/SPCGExControlBar.h"

namespace PCGExAssemblyRootBar
{
	using EAction = PCGExAssemblyRootEditor::EAction;

	/** Display order. */
	constexpr EAction Actions[] = {EAction::PickAndAttach, EAction::AttachSelection, EAction::DetachSelection};
	constexpr int32 NumActions = UE_ARRAY_COUNT(Actions);
	static_assert(NumActions == 3, "Memo array in SPCGExAssemblyRootBar sized for three actions");
}

void SPCGExAssemblyRootBar::Construct(const FArguments& InArgs)
{
	PCGExControlBar::FGroup Group;
	for (const PCGExAssemblyRootEditor::EAction Action : PCGExAssemblyRootBar::Actions)
	{
		PCGExControlBar::FControl Control = PCGExControlBar::FControl::Action(
			PCGExAssemblyRootEditor::GetActionLabel(Action),
			PCGExAssemblyRootEditor::GetActionTooltip(Action),
			FSimpleDelegate::CreateLambda([Action]()
			{
				// Re-gathered on click: the memo only drives presentation.
				PCGExAssemblyRootEditor::ExecuteAction(Action, PCGExAssemblyRootEditor::GatherSelection());
			}));

		Control.WithIcon(PCGExAssemblyRootEditor::GetActionIcon(Action).GetIcon());
		Control.EnabledWhen(TAttribute<bool>::CreateSP(this, &SPCGExAssemblyRootBar::CanExecute, Action));
		if (PCGExAssemblyRootEditor::IsDestructiveAction(Action))
		{
			Control.AsDanger();
		}

		Group.Add(Control);
	}

	TArray<PCGExControlBar::FGroup> Groups;
	Groups.Add(Group);

	ChildSlot
	[
		PCGExControlBar::DockBottomCentre(
			SNew(SPCGExControlBar)
			.Groups(Groups))
	];
}

bool SPCGExAssemblyRootBar::CanExecute(const PCGExAssemblyRootEditor::EAction Action) const
{
	if (MemoFrame != GFrameCounter)
	{
		MemoFrame = GFrameCounter;
		const PCGExAssemblyRootEditor::FSelectionContext Context = PCGExAssemblyRootEditor::GatherSelection();
		for (int32 i = 0; i < PCGExAssemblyRootBar::NumActions; i++)
		{
			bMemoCanExecute[i] = PCGExAssemblyRootEditor::CanExecuteAction(PCGExAssemblyRootBar::Actions[i], Context);
		}
	}

	for (int32 i = 0; i < PCGExAssemblyRootBar::NumActions; i++)
	{
		if (PCGExAssemblyRootBar::Actions[i] == Action) { return bMemoCanExecute[i]; }
	}
	return false;
}
