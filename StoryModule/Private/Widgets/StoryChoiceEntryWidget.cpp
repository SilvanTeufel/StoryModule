// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#include "Widgets/StoryChoiceEntryWidget.h"

#include "Blueprint/WidgetTree.h"
#include "Components/Button.h"
#include "Components/ButtonSlot.h"
#include "Components/TextBlock.h"
#include "Layout/Margin.h"
#include "Types/SlateEnums.h"
#include "StoryLog.h"

bool UStoryChoiceEntryWidget::Initialize()
{
	const bool bFirstInit = Super::Initialize();

	// The choices panel is live by the time an entry is added to it, so the button has to exist
	// before RebuildWidget() runs - see the header.
	if (!ChoiceButton)
	{
		BuildFallbackLayout();
	}

	return bFirstInit;
}

void UStoryChoiceEntryWidget::NativeConstruct()
{
	Super::NativeConstruct();

	if (ChoiceButton)
	{
		// Entries are pooled and re-shown by the dialogue widget, so NativeConstruct can run more
		// than once on the same object; a second AddDynamic would fire the choice twice.
		if (!ChoiceButton->OnClicked.IsAlreadyBound(this, &UStoryChoiceEntryWidget::HandleButtonClicked))
		{
			ChoiceButton->OnClicked.AddDynamic(this, &UStoryChoiceEntryWidget::HandleButtonClicked);
		}
	}
	else
	{
		UE_LOG(LogStory, Warning, TEXT("Story choice entry has no button - this branch cannot be picked."));
	}
}

void UStoryChoiceEntryWidget::SetupChoice(int32 InChoiceIndex, const FText& InText)
{
	ChoiceIndex = InChoiceIndex;

	// The dialogue widget fills entries in right after CreateWidget, before they are added to the
	// choices panel - which is also before NativeConstruct. Build the tree now so the label
	// actually exists to receive the text; BuildFallbackLayout is a no-op once a root is present.
	if (!ChoiceText)
	{
		BuildFallbackLayout();
	}

	if (ChoiceText)
	{
		ChoiceText->SetText(InText);
	}

	OnChoiceSetup(InChoiceIndex, InText);
}

void UStoryChoiceEntryWidget::HandleButtonClicked()
{
	// UButton::OnClicked carries no payload; re-broadcasting with the index is this class's
	// entire reason to exist.
	OnChoiceClicked.Broadcast(ChoiceIndex);
}

void UStoryChoiceEntryWidget::BuildFallbackLayout()
{
	if (!WidgetTree)
	{
		return;
	}

	// A BP subclass with its own tree keeps it; only an empty widget gets the plain button.
	if (WidgetTree->RootWidget)
	{
		return;
	}

	UButton* Button = WidgetTree->ConstructWidget<UButton>(UButton::StaticClass(), TEXT("ChoiceButton"));
	if (!Button)
	{
		UE_LOG(LogStory, Warning, TEXT("Story choice entry: failed to construct the fallback button."));
		return;
	}

	ChoiceButton = Button;
	WidgetTree->RootWidget = Button;

	UTextBlock* Label = WidgetTree->ConstructWidget<UTextBlock>(UTextBlock::StaticClass(), TEXT("ChoiceText"));
	if (!Label)
	{
		return;
	}

	// Choice lines are full sentences; without wrapping a long branch would push the whole
	// dialogue box off screen.
	Label->SetAutoWrapText(true);
	ChoiceText = Label;

	Button->SetContent(Label);

	if (UButtonSlot* LabelSlot = Cast<UButtonSlot>(Label->Slot))
	{
		LabelSlot->SetPadding(FMargin(10.f, 6.f));
		LabelSlot->SetHorizontalAlignment(HAlign_Fill);
		LabelSlot->SetVerticalAlignment(VAlign_Center);
	}
}
