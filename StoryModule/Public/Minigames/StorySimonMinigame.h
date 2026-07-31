// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Minigames/StoryMinigameWidgetBase.h"
#include "StorySimonMinigame.generated.h"

class UImage;

/**
 * Memory pads. A sequence lights up, then the player clicks it back. Each cleared round adds
 * a step and speeds the playback up. Good for "remember what the oracle showed you" beats.
 *
 * Reads from FStoryMinigameConfig: Rounds, Difficulty, SpeedScale, AllowedMistakes,
 * DurationSeconds, RandomSeed, Accent/Success/FailColor.
 */
UCLASS(BlueprintType, Blueprintable)
class STORYMODULE_API UStorySimonMinigame : public UStoryMinigameWidgetBase
{
	GENERATED_BODY()

public:
	virtual EStoryMinigameKind GetMinigameKind() const override { return EStoryMinigameKind::Simon; }

	virtual FReply NativeOnMouseButtonDown(const FGeometry& InGeometry, const FPointerEvent& InMouseEvent) override;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Simon", meta = (ClampMin = "2", ClampMax = "8"))
	int32 PadCount = 4;

	/** Sequence length for the first round. Each cleared round adds one. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Simon", meta = (ClampMin = "1", ClampMax = "12"))
	int32 StartingSequenceLength = 3;

	/** Seconds a pad stays lit during playback, at Difficulty 0 / 1. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Simon", meta = (ClampMin = "0.05", ClampMax = "2.0"))
	float EasyFlashSeconds = 0.55f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Simon", meta = (ClampMin = "0.05", ClampMax = "2.0"))
	float HardFlashSeconds = 0.26f;

	/** Dark gap between two flashes, as a fraction of the flash length. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Simon", meta = (ClampMin = "0.05", ClampMax = "2.0"))
	float GapFraction = 0.35f;

	/** Distinct pad colours, cycled when there are more pads than entries. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Simon")
	TArray<FLinearColor> PadColors;

protected:
	virtual void NativeStartMinigame() override;
	virtual void NativeTickMinigame(float DeltaSeconds) override;
	virtual void NativeStopMinigame() override;
	virtual FText GetDefaultPrompt() const override;

	UFUNCTION(BlueprintImplementableEvent, Category = "Simon")
	void OnPadFlashed(int32 PadIndex);

	UFUNCTION(BlueprintImplementableEvent, Category = "Simon")
	void OnPadPressed(int32 PadIndex, bool bCorrect);

private:
	/** Playback of the sequence, then input, then a short pause before the next round. */
	enum class EPhase : uint8 { Showing, Awaiting, Settling };

	void BuildPads();
	void BeginRound();
	void TickShowing(float DeltaSeconds);
	void PressPad(int32 PadIndex);
	int32 PadUnderPosition(const FVector2D& LocalPosition) const;
	void SetPadLit(int32 PadIndex, bool bLit);
	FLinearColor PadColor(int32 PadIndex) const;

	UPROPERTY(Transient)
	TArray<TObjectPtr<UImage>> Pads;

	TArray<FVector2D> PadCenters;
	TArray<FVector2D> PadSizes;

	TArray<int32> Sequence;

	EPhase Phase = EPhase::Showing;

	/** Index into Sequence during playback, and during player input. */
	int32 ShowIndex = 0;
	int32 InputIndex = 0;

	float PhaseTimer = 0.f;
	float FlashSeconds = 0.5f;

	/** Which pad is currently drawn lit; INDEX_NONE for none. */
	int32 LitPad = INDEX_NONE;

	/** Seconds of colour feedback left on a pressed pad. */
	float PressFeedbackTimer = 0.f;
	int32 PressedPad = INDEX_NONE;
	bool bPressedCorrect = false;
};
