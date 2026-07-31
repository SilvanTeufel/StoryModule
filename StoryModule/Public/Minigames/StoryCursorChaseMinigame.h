// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Minigames/StoryMinigameWidgetBase.h"
#include "StoryCursorChaseMinigame.generated.h"

class UImage;

/**
 * "Steady hand". A marker trails the mouse with deliberate lag; park it on the blinking
 * target and keep it there for HoldSeconds. Clearing a target moves it somewhere new and
 * shrinks it. Optional drift shoves the marker off course so it cannot just be parked.
 *
 * Reads from FStoryMinigameConfig: Rounds, HoldSeconds, Difficulty, SpeedScale,
 * DurationSeconds, bFailOnTimeout, RandomSeed, AccentColor/SuccessColor.
 */
UCLASS(BlueprintType, Blueprintable)
class STORYMODULE_API UStoryCursorChaseMinigame : public UStoryMinigameWidgetBase
{
	GENERATED_BODY()

public:
	virtual EStoryMinigameKind GetMinigameKind() const override { return EStoryMinigameKind::CursorChase; }

	/** How close the marker must be to count, as a fraction of the target's radius. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Cursor Chase", meta = (ClampMin = "0.2", ClampMax = "1.5"))
	float CaptureRadiusScale = 1.f;

	/** Marker chase stiffness at Difficulty 0. Higher tracks the mouse more tightly. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Cursor Chase", meta = (ClampMin = "0.5", ClampMax = "30.0"))
	float EasyFollowSpeed = 9.f;

	/** Marker chase stiffness at Difficulty 1. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Cursor Chase", meta = (ClampMin = "0.5", ClampMax = "30.0"))
	float HardFollowSpeed = 2.6f;

	/** Target radius in pixels at Difficulty 0 / 1. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Cursor Chase", meta = (ClampMin = "8.0", ClampMax = "400.0"))
	float EasyTargetRadius = 78.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Cursor Chase", meta = (ClampMin = "8.0", ClampMax = "400.0"))
	float HardTargetRadius = 30.f;

	/** Sideways push on the marker in pixels/second at Difficulty 1. 0 disables drift. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Cursor Chase", meta = (ClampMin = "0.0", ClampMax = "600.0"))
	float MaxDriftSpeed = 110.f;

	/** Hold progress lost per second while the marker is outside the target. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Cursor Chase", meta = (ClampMin = "0.0", ClampMax = "8.0"))
	float HoldDecayRate = 1.4f;

	/** Target pulse rate. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Cursor Chase", meta = (ClampMin = "0.2", ClampMax = "10.0"))
	float TargetBlinkHz = 2.2f;

protected:
	virtual void NativeStartMinigame() override;
	virtual void NativeTickMinigame(float DeltaSeconds) override;
	virtual void NativeStopMinigame() override;
	virtual FText GetDefaultPrompt() const override;

	/** Fired when a target is captured, for BP sparkle. */
	UFUNCTION(BlueprintImplementableEvent, Category = "Cursor Chase")
	void OnTargetCaptured(int32 TargetsCleared);

private:
	void PlaceNewTarget();

	UPROPERTY(Transient)
	TObjectPtr<UImage> FollowerMarker = nullptr;

	UPROPERTY(Transient)
	TObjectPtr<UImage> TargetMarker = nullptr;

	/** Ring around the target that fills up as the hold completes. */
	UPROPERTY(Transient)
	TObjectPtr<UImage> HoldIndicator = nullptr;

	FVector2D FollowerPosition = FVector2D::ZeroVector;
	FVector2D TargetPosition = FVector2D::ZeroVector;
	FVector2D DriftVelocity = FVector2D::ZeroVector;

	float TargetRadius = 60.f;
	float HoldProgress = 0.f;
	float DriftReseedTimer = 0.f;

	/** False until the first frame that produced a valid mouse position. */
	bool bFollowerInitialised = false;
};
