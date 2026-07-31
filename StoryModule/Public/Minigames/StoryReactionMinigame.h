// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Minigames/StoryMinigameWidgetBase.h"
#include "StoryReactionMinigame.generated.h"

class UImage;
class UTextBlock;

/**
 * Hold, hold... now. The panel sits dark for an unpredictable while, then flashes; click as fast
 * as you can after it does. Clicking before it flashes is a mistake, which is what stops the game
 * from being solved by mashing.
 *
 * The score is how quickly you answered, not just whether you did - a character can react to a
 * fast draw differently than to a slow one.
 *
 * Reads: Rounds (signals), Difficulty (reaction window), AllowedMistakes, DurationSeconds,
 * RandomSeed, Accent/Success/FailColor.
 */
UCLASS(BlueprintType, Blueprintable)
class STORYMODULE_API UStoryReactionMinigame : public UStoryMinigameWidgetBase
{
	GENERATED_BODY()

public:
	virtual EStoryMinigameKind GetMinigameKind() const override { return EStoryMinigameKind::Reaction; }

	virtual FReply NativeOnMouseButtonDown(const FGeometry& InGeometry, const FPointerEvent& InMouseEvent) override;
	virtual FReply NativeOnKeyDown(const FGeometry& InGeometry, const FKeyEvent& InKeyEvent) override;

	/** Shortest / longest wait before a signal, in seconds. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Reaction", meta = (ClampMin = "0.2", ClampMax = "10.0"))
	float MinWaitSeconds = 0.9f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Reaction", meta = (ClampMin = "0.2", ClampMax = "10.0"))
	float MaxWaitSeconds = 3.2f;

	/** How long the window stays open after the signal, at Difficulty 0 / 1. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Reaction", meta = (ClampMin = "0.08", ClampMax = "5.0"))
	float EasyWindowSeconds = 1.1f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Reaction", meta = (ClampMin = "0.08", ClampMax = "5.0"))
	float HardWindowSeconds = 0.38f;

	/** Answering within this many seconds scores full marks for the round. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Reaction", meta = (ClampMin = "0.05", ClampMax = "2.0"))
	float PerfectSeconds = 0.22f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Reaction")
	FKey ConfirmKey;

protected:
	virtual void NativeStartMinigame() override;
	virtual void NativeTickMinigame(float DeltaSeconds) override;
	virtual void NativeStopMinigame() override;
	virtual FText GetDefaultPrompt() const override;

	UFUNCTION(BlueprintImplementableEvent, Category = "Reaction")
	void OnSignalShown();

	/** Latency < 0 means the player jumped the gun or let the window close. */
	UFUNCTION(BlueprintImplementableEvent, Category = "Reaction")
	void OnReactionScored(bool bHit, float LatencySeconds);

private:
	enum class EPhase : uint8 { Waiting, Signalled, Settling };

	void ArmNextSignal();
	void Strike();

	UPROPERTY(Transient)
	TObjectPtr<UImage> Panel = nullptr;

	UPROPERTY(Transient)
	TObjectPtr<UTextBlock> PanelLabel = nullptr;

	EPhase Phase = EPhase::Waiting;

	/** Counts down the wait, then the open window, then the pause between rounds. */
	float PhaseTimer = 0.f;

	float WindowSeconds = 0.8f;

	/** Sum of per-round quality, for the final score. */
	float QualitySum = 0.f;
};
