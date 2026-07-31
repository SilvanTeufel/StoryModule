// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Minigames/StoryMinigameWidgetBase.h"
#include "StoryWordOrderMinigame.generated.h"

class UImage;
class UTextBlock;

/**
 * The line that was just spoken comes back shuffled into tiles; click the words back into
 * order. Ties the minigame to what the characters actually said, which is the point.
 *
 * Sentence source, in order: Config.Sentence, then ContextText (the spoken line).
 *
 * Reads from FStoryMinigameConfig: Sentence, AllowedMistakes, DurationSeconds, Difficulty
 * (how many words are kept), RandomSeed, Accent/Success/FailColor.
 */
UCLASS(BlueprintType, Blueprintable)
class STORYMODULE_API UStoryWordOrderMinigame : public UStoryMinigameWidgetBase
{
	GENERATED_BODY()

public:
	virtual EStoryMinigameKind GetMinigameKind() const override { return EStoryMinigameKind::WordOrder; }

	virtual FReply NativeOnMouseButtonDown(const FGeometry& InGeometry, const FPointerEvent& InMouseEvent) override;

	/** Words kept at Difficulty 0 / 1. The rest of the sentence is dropped. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Word Order", meta = (ClampMin = "2", ClampMax = "24"))
	int32 EasyWordCount = 4;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Word Order", meta = (ClampMin = "2", ClampMax = "24"))
	int32 HardWordCount = 9;

	/** Used when there is no sentence to work from at all. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Word Order")
	FText FallbackSentence;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Word Order", meta = (ClampMin = "8", ClampMax = "48"))
	int32 TileFontSize = 20;

protected:
	virtual void NativeStartMinigame() override;
	virtual void NativeTickMinigame(float DeltaSeconds) override;
	virtual void NativeStopMinigame() override;
	virtual FText GetDefaultPrompt() const override;

	UFUNCTION(BlueprintImplementableEvent, Category = "Word Order")
	void OnWordPlaced(int32 WordIndex, bool bCorrect);

private:
	struct FWordTile
	{
		/** Position of this word in the original sentence. */
		int32 CorrectIndex = 0;
		FString Word;
		FVector2D Center = FVector2D::ZeroVector;
		FVector2D Size = FVector2D::ZeroVector;
		bool bPlaced = false;

		TWeakObjectPtr<UImage> Background;
		TWeakObjectPtr<UTextBlock> Label;
	};

	void BuildTiles();
	void LayoutTiles();
	int32 TileUnderPosition(const FVector2D& LocalPosition) const;
	void UpdateSolutionLabel();

	/** Splits on whitespace and strips punctuation that would make ordering ambiguous. */
	static TArray<FString> SplitSentence(const FString& Sentence);

	TArray<FWordTile> Tiles;

	/** Correct index the player has to click next. */
	int32 NextExpectedIndex = 0;

	UPROPERTY(Transient)
	TObjectPtr<UTextBlock> SolutionLabel = nullptr;

	/** Seconds of red flash left on a wrongly clicked tile. */
	float WrongFlashTimer = 0.f;
	int32 WrongTile = INDEX_NONE;
};
