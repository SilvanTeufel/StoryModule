// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Blueprint/UserWidget.h"
#include "StoryChoiceEntryWidget.generated.h"

class UButton;
class UTextBlock;

DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(FOnStoryChoiceEntryClicked, int32, ChoiceIndex);

/**
 * One clickable branch in the dialogue widget.
 *
 * Exists because UButton::OnClicked carries no payload - each entry owns its own index and
 * re-broadcasts it. Subclass in BP to restyle; with an empty widget tree a plain
 * button + label is built at construction.
 *
 * Optional bindings:
 *   UButton    ChoiceButton
 *   UTextBlock ChoiceText
 */
UCLASS(BlueprintType, Blueprintable)
class STORYMODULE_API UStoryChoiceEntryWidget : public UUserWidget
{
	GENERATED_BODY()

public:
	/**
	 * Built here rather than in NativeConstruct: the choices panel realises this entry as soon as
	 * it is added, and UUserWidget::RebuildWidget() substitutes an SSpacer for a still-null root.
	 */
	virtual bool Initialize() override;

	virtual void NativeConstruct() override;

	/** Fill in the label and the index this entry reports when clicked. */
	UFUNCTION(BlueprintCallable, Category = "Story|Choice")
	void SetupChoice(int32 InChoiceIndex, const FText& InText);

	UPROPERTY(BlueprintAssignable, Category = "Story|Choice")
	FOnStoryChoiceEntryClicked OnChoiceClicked;

	UFUNCTION(BlueprintPure, Category = "Story|Choice")
	int32 GetChoiceIndex() const { return ChoiceIndex; }

	UFUNCTION(BlueprintImplementableEvent, Category = "Story|Choice")
	void OnChoiceSetup(int32 InChoiceIndex, const FText& InText);

protected:
	UPROPERTY(meta = (BindWidgetOptional))
	TObjectPtr<UButton> ChoiceButton;

	UPROPERTY(meta = (BindWidgetOptional))
	TObjectPtr<UTextBlock> ChoiceText;

private:
	UPROPERTY(Transient)
	int32 ChoiceIndex = INDEX_NONE;

	UFUNCTION()
	void HandleButtonClicked();

	void BuildFallbackLayout();
};
