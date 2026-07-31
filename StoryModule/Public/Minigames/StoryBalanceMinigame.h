// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Minigames/StoryMinigameWidgetBase.h"
#include "StoryBalanceMinigame.generated.h"

class UImage;

/**
 * Hold it steady. A needle drifts under a noise force that keeps pushing it off centre; the mouse
 * position sets how hard you push back. Keep the needle inside the band and a charge fills up;
 * let it out and the charge bleeds away. Fill the charge Rounds times.
 *
 * Unlike every other game here this one is never won by a single well-timed input - it is
 * sustained pressure, which makes it read as effort rather than reflex. Good for holding a
 * reactor, a rope, or a lie together.
 *
 * Reads: Rounds (charges), HoldSeconds (seconds per charge), Difficulty (drift strength and band
 * width), SpeedScale, DurationSeconds, AllowedMistakes (dropped charges), RandomSeed, colours.
 */
UCLASS(BlueprintType, Blueprintable)
class STORYMODULE_API UStoryBalanceMinigame : public UStoryMinigameWidgetBase
{
	GENERATED_BODY()

public:
	virtual EStoryMinigameKind GetMinigameKind() const override { return EStoryMinigameKind::Balance; }

	/** Band half-width as a fraction of the track, at Difficulty 0 / 1. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Balance", meta = (ClampMin = "0.02", ClampMax = "0.5"))
	float EasyBandHalfWidth = 0.20f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Balance", meta = (ClampMin = "0.02", ClampMax = "0.5"))
	float HardBandHalfWidth = 0.075f;

	/** Strength of the wander that keeps knocking the needle off, at Difficulty 0 / 1. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Balance", meta = (ClampMin = "0.0", ClampMax = "4.0"))
	float EasyDrift = 0.42f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Balance", meta = (ClampMin = "0.0", ClampMax = "4.0"))
	float HardDrift = 1.35f;

	/** How quickly the needle answers the mouse. Lower feels heavier. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Balance", meta = (ClampMin = "0.5", ClampMax = "20.0"))
	float ControlAuthority = 3.4f;

	/** Charge lost per second while the needle is outside the band, relative to charge gained. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Balance", meta = (ClampMin = "0.0", ClampMax = "6.0"))
	float ChargeDecayRate = 1.5f;

	/** Losing the whole charge counts as a mistake instead of just costing time. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Balance")
	bool bDroppedChargeCountsAsMistake = true;

	/** The band wanders too, so the answer is never "park at the middle". */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Balance", meta = (ClampMin = "0.0", ClampMax = "1.0"))
	float BandWander = 0.3f;

protected:
	virtual void NativeStartMinigame() override;
	virtual void NativeTickMinigame(float DeltaSeconds) override;
	virtual void NativeStopMinigame() override;
	virtual FText GetDefaultPrompt() const override;

	UFUNCTION(BlueprintImplementableEvent, Category = "Balance")
	void OnChargeCompleted(int32 ChargesDone);

	UFUNCTION(BlueprintImplementableEvent, Category = "Balance")
	void OnChargeDropped(int32 MistakesNow);

private:
	void LayoutTrack();

	UPROPERTY(Transient)
	TObjectPtr<UImage> Track = nullptr;

	UPROPERTY(Transient)
	TObjectPtr<UImage> Band = nullptr;

	UPROPERTY(Transient)
	TObjectPtr<UImage> Needle = nullptr;

	UPROPERTY(Transient)
	TObjectPtr<UImage> ChargeBar = nullptr;

	/** Needle and band positions along the track, 0..1. */
	float NeedleAlpha = 0.5f;
	float NeedleVelocity = 0.f;
	float BandCenter = 0.5f;
	float BandHalfWidth = 0.15f;

	/** Two detuned sines make a wander that never repeats on a beat the player can learn. */
	float DriftPhaseA = 0.f;
	float DriftPhaseB = 0.f;
	float DriftStrength = 0.6f;

	float Charge = 0.f;

	FVector2D TrackOrigin = FVector2D::ZeroVector;
	float TrackWidth = 520.f;
	float TrackHeight = 54.f;
};
