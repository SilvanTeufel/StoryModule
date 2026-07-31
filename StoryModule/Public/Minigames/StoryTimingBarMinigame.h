// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Minigames/StoryMinigameWidgetBase.h"
#include "StoryTimingBarMinigame.generated.h"

class UImage;

/**
 * A needle sweeps back and forth over a bar. Click (or press the confirm key) while it is
 * inside the sweet spot. Each hit clears a beat and moves the sweet spot; each miss counts
 * against AllowedMistakes. The classic fishing/lockpick QTE.
 *
 * Reads from FStoryMinigameConfig: Rounds (beats to land), Difficulty, SpeedScale,
 * AllowedMistakes, DurationSeconds, RandomSeed, Accent/Success/FailColor.
 */
UCLASS(BlueprintType, Blueprintable)
class STORYMODULE_API UStoryTimingBarMinigame : public UStoryMinigameWidgetBase
{
	GENERATED_BODY()

public:
	virtual EStoryMinigameKind GetMinigameKind() const override { return EStoryMinigameKind::TimingBar; }

	virtual FReply NativeOnMouseButtonDown(const FGeometry& InGeometry, const FPointerEvent& InMouseEvent) override;
	virtual FReply NativeOnKeyDown(const FGeometry& InGeometry, const FKeyEvent& InKeyEvent) override;

	/** Full sweeps per second at Difficulty 0 / 1, before SpeedScale. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Timing Bar", meta = (ClampMin = "0.05", ClampMax = "5.0"))
	float EasySweepsPerSecond = 0.42f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Timing Bar", meta = (ClampMin = "0.05", ClampMax = "5.0"))
	float HardSweepsPerSecond = 1.25f;

	/** Sweet spot half-width as a fraction of the bar, at Difficulty 0 / 1. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Timing Bar", meta = (ClampMin = "0.005", ClampMax = "0.5"))
	float EasyHalfWidth = 0.15f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Timing Bar", meta = (ClampMin = "0.005", ClampMax = "0.5"))
	float HardHalfWidth = 0.045f;

	/** Landing inside this fraction of the sweet spot's centre counts as perfect. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Timing Bar", meta = (ClampMin = "0.0", ClampMax = "1.0"))
	float PerfectFraction = 0.3f;

	/** Move the sweet spot after every hit instead of keeping it put. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Timing Bar")
	bool bRelocateSweetSpot = true;

	/** Key that also registers a hit. Mouse always works. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Timing Bar")
	FKey ConfirmKey;

protected:
	virtual void NativeStartMinigame() override;
	virtual void NativeTickMinigame(float DeltaSeconds) override;
	virtual void NativeStopMinigame() override;
	virtual FText GetDefaultPrompt() const override;

	UFUNCTION(BlueprintImplementableEvent, Category = "Timing Bar")
	void OnBeatResolved(bool bHit, bool bPerfect, int32 BeatsCleared);

private:
	/** Register an attempt at the needle's current position. */
	void TryStrike();

	void PlaceSweetSpot();
	void LayoutBar();

	UPROPERTY(Transient)
	TObjectPtr<UImage> BarBackground = nullptr;

	UPROPERTY(Transient)
	TObjectPtr<UImage> SweetSpot = nullptr;

	UPROPERTY(Transient)
	TObjectPtr<UImage> PerfectCore = nullptr;

	UPROPERTY(Transient)
	TObjectPtr<UImage> Needle = nullptr;

	/** Needle position along the bar, 0..1. */
	float NeedleAlpha = 0.f;

	/** +1 or -1. */
	float SweepDirection = 1.f;

	float SweetSpotCenter = 0.5f;
	float SweetSpotHalfWidth = 0.12f;

	/** Seconds of colour feedback left after a strike. */
	float FeedbackTimer = 0.f;
	bool bLastStrikeWasHit = false;

	/** Accumulated quality of the hits, used for the final score. */
	float QualitySum = 0.f;

	FVector2D BarOrigin = FVector2D::ZeroVector;
	float BarWidth = 480.f;
	float BarHeight = 46.f;
};
