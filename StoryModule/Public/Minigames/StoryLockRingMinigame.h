// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Minigames/StoryMinigameWidgetBase.h"
#include "StoryLockRingMinigame.generated.h"

class UImage;

/**
 * A pointer sweeps around a dial. Click while it overlaps the notch to set one tumbler; each
 * cleared tumbler speeds the pointer up and can reverse it. Reads as lockpicking, rune
 * alignment or tuning a signal, depending on how it is dressed.
 *
 * Reads from FStoryMinigameConfig: Rounds (tumblers), Difficulty, SpeedScale,
 * AllowedMistakes, DurationSeconds, RandomSeed, Accent/Success/FailColor.
 */
UCLASS(BlueprintType, Blueprintable)
class STORYMODULE_API UStoryLockRingMinigame : public UStoryMinigameWidgetBase
{
	GENERATED_BODY()

public:
	virtual EStoryMinigameKind GetMinigameKind() const override { return EStoryMinigameKind::LockRing; }

	virtual FReply NativeOnMouseButtonDown(const FGeometry& InGeometry, const FPointerEvent& InMouseEvent) override;
	virtual FReply NativeOnKeyDown(const FGeometry& InGeometry, const FKeyEvent& InKeyEvent) override;

	/** Pointer speed in degrees/second at Difficulty 0 / 1, before SpeedScale. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Lock Ring", meta = (ClampMin = "10.0", ClampMax = "1440.0"))
	float EasyDegreesPerSecond = 110.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Lock Ring", meta = (ClampMin = "10.0", ClampMax = "1440.0"))
	float HardDegreesPerSecond = 320.f;

	/** Half-width of the notch in degrees at Difficulty 0 / 1. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Lock Ring", meta = (ClampMin = "1.0", ClampMax = "90.0"))
	float EasyNotchHalfAngle = 26.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Lock Ring", meta = (ClampMin = "1.0", ClampMax = "90.0"))
	float HardNotchHalfAngle = 8.5f;

	/** Each cleared tumbler multiplies the pointer speed by this. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Lock Ring", meta = (ClampMin = "1.0", ClampMax = "2.0"))
	float SpeedRampPerTumbler = 1.14f;

	/** Chance the pointer reverses direction after a cleared tumbler. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Lock Ring", meta = (ClampMin = "0.0", ClampMax = "1.0"))
	float ReverseChance = 0.35f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Lock Ring")
	FKey ConfirmKey;

protected:
	virtual void NativeStartMinigame() override;
	virtual void NativeTickMinigame(float DeltaSeconds) override;
	virtual void NativeStopMinigame() override;
	virtual FText GetDefaultPrompt() const override;

	UFUNCTION(BlueprintImplementableEvent, Category = "Lock Ring")
	void OnTumblerResolved(bool bSet, int32 TumblersSet);

private:
	void TryStrike();
	void PlaceNotch();
	void LayoutRing();

	/** Radial segment drawn at the given angle. Reused for the notch, pointer and pips. */
	UImage* AddRadialMark(FName MarkName, float AngleDegrees, float Radius, const FVector2D& Size,
		const FLinearColor& Color, int32 ZOrder);

	void PositionRadial(UImage* Mark, float AngleDegrees, float Radius);

	UPROPERTY(Transient)
	TObjectPtr<UImage> DialBackground = nullptr;

	UPROPERTY(Transient)
	TObjectPtr<UImage> NotchMark = nullptr;

	UPROPERTY(Transient)
	TObjectPtr<UImage> PointerMark = nullptr;

	/** One pip per tumbler already set. */
	UPROPERTY(Transient)
	TArray<TObjectPtr<UImage>> TumblerPips;

	FVector2D DialCenter = FVector2D::ZeroVector;
	float DialRadius = 150.f;

	float PointerAngle = 0.f;
	float NotchAngle = 90.f;
	float NotchHalfAngle = 20.f;
	float AngularSpeed = 140.f;
	float Direction = 1.f;

	float FeedbackTimer = 0.f;
	bool bLastStrikeWasHit = false;

	/** Sum of 1 - normalised angular error per hit, for the score. */
	float QualitySum = 0.f;
};
