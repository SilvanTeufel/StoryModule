// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Minigames/StoryMinigameWidgetBase.h"
#include "StoryPathTraceMinigame.generated.h"

class UImage;

/**
 * Thread the needle. A winding corridor runs across the play area; hold the mouse inside it and
 * walk from the green end to the blue one without touching a wall. Leaving the corridor costs a
 * mistake and sends you back to the last checkpoint rather than the start, so a long run stays
 * recoverable.
 *
 * Where CursorChase is about a laggy marker, this is about precision under no lag at all -
 * different hands, different tension.
 *
 * Reads: Rounds (corridors to clear), Difficulty (corridor width and waviness),
 * AllowedMistakes, DurationSeconds, SpeedScale (drift of the corridor), RandomSeed, colours.
 */
UCLASS(BlueprintType, Blueprintable)
class STORYMODULE_API UStoryPathTraceMinigame : public UStoryMinigameWidgetBase
{
	GENERATED_BODY()

public:
	virtual EStoryMinigameKind GetMinigameKind() const override { return EStoryMinigameKind::PathTrace; }

	/** Corridor half-width in pixels at Difficulty 0 / 1. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Path Trace", meta = (ClampMin = "6.0", ClampMax = "200.0"))
	float EasyHalfWidth = 44.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Path Trace", meta = (ClampMin = "6.0", ClampMax = "200.0"))
	float HardHalfWidth = 17.f;

	/** How many segments the corridor is built from. More segments, more turns. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Path Trace", meta = (ClampMin = "2", ClampMax = "24"))
	int32 EasySegments = 4;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Path Trace", meta = (ClampMin = "2", ClampMax = "24"))
	int32 HardSegments = 9;

	/** Vertical swing of the corridor as a fraction of the play area height. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Path Trace", meta = (ClampMin = "0.0", ClampMax = "0.9"))
	float Waviness = 0.55f;

	/** Seconds of grace after leaving the corridor before it counts as a mistake. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Path Trace", meta = (ClampMin = "0.0", ClampMax = "2.0"))
	float StrayGraceSeconds = 0.12f;

protected:
	virtual void NativeStartMinigame() override;
	virtual void NativeTickMinigame(float DeltaSeconds) override;
	virtual void NativeStopMinigame() override;
	virtual FText GetDefaultPrompt() const override;

	UFUNCTION(BlueprintImplementableEvent, Category = "Path Trace")
	void OnCheckpointReached(int32 CheckpointIndex, int32 TotalCheckpoints);

	UFUNCTION(BlueprintImplementableEvent, Category = "Path Trace")
	void OnStrayedOffPath(int32 MistakesNow);

private:
	void BuildCorridor();

	/** Distance from P to the corridor centre line, and which segment it belongs to. */
	float DistanceToPath(const FVector2D& P, int32& OutSegment) const;

	/** Points of the centre line, left to right across the play area. */
	TArray<FVector2D> PathPoints;

	UPROPERTY(Transient)
	TArray<TObjectPtr<UImage>> PathSegments;

	UPROPERTY(Transient)
	TObjectPtr<UImage> StartMarker = nullptr;

	UPROPERTY(Transient)
	TObjectPtr<UImage> EndMarker = nullptr;

	/** Not named Cursor: UWidget already declares a UPROPERTY under that name and UHT refuses the
	 *  shadowing outright, deprecated on the engine side or not. */
	UPROPERTY(Transient)
	TObjectPtr<UImage> CursorMarker = nullptr;

	float HalfWidth = 40.f;

	/** Furthest segment the player has legitimately reached; the respawn point after a stray. */
	int32 Checkpoint = 0;

	/** True once the mouse has entered the start marker; the run does not begin before that. */
	bool bEngaged = false;

	float StrayTimer = 0.f;
	float FeedbackTimer = 0.f;
};
