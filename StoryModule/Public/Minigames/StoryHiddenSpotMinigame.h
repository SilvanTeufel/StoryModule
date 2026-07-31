// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Minigames/StoryMinigameWidgetBase.h"
#include "StoryHiddenSpotMinigame.generated.h"

class UImage;

/**
 * One of these is not like the others. A grid of tiles fills the panel; exactly one differs in
 * hue and breathes very slightly out of step with the rest. Click it. Each cleared round adds
 * tiles and shrinks the difference, so it gets genuinely harder rather than just bigger.
 *
 * The search beat: reading a room, spotting the tail, finding the forged seal.
 *
 * Reads: Rounds, Difficulty (grid size and how subtle the odd tile is), AllowedMistakes,
 * DurationSeconds, RandomSeed, Accent/Success/FailColor.
 */
UCLASS(BlueprintType, Blueprintable)
class STORYMODULE_API UStoryHiddenSpotMinigame : public UStoryMinigameWidgetBase
{
	GENERATED_BODY()

public:
	virtual EStoryMinigameKind GetMinigameKind() const override { return EStoryMinigameKind::HiddenSpot; }

	virtual FReply NativeOnMouseButtonDown(const FGeometry& InGeometry, const FPointerEvent& InMouseEvent) override;

	/** Grid edge length at Difficulty 0 / 1, before the per-round ramp. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Hidden Spot", meta = (ClampMin = "2", ClampMax = "12"))
	int32 EasyGridSize = 3;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Hidden Spot", meta = (ClampMin = "2", ClampMax = "12"))
	int32 HardGridSize = 7;

	/** How far the odd tile's hue departs from the field, at Difficulty 0 / 1. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Hidden Spot", meta = (ClampMin = "0.01", ClampMax = "1.0"))
	float EasyContrast = 0.42f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Hidden Spot", meta = (ClampMin = "0.01", ClampMax = "1.0"))
	float HardContrast = 0.11f;

	/** Contrast is multiplied by this each time a round is cleared. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Hidden Spot", meta = (ClampMin = "0.3", ClampMax = "1.0"))
	float ContrastDecayPerRound = 0.84f;

	/** Tiles breathe so the odd one cannot be found by staring at a frozen image. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Hidden Spot", meta = (ClampMin = "0.0", ClampMax = "8.0"))
	float BreatheHz = 0.7f;

protected:
	virtual void NativeStartMinigame() override;
	virtual void NativeTickMinigame(float DeltaSeconds) override;
	virtual void NativeStopMinigame() override;
	virtual FText GetDefaultPrompt() const override;

	UFUNCTION(BlueprintImplementableEvent, Category = "Hidden Spot")
	void OnTileClicked(int32 TileIndex, bool bWasTheOddOne);

private:
	void BuildGrid();
	int32 TileUnderPosition(const FVector2D& LocalPosition) const;

	UPROPERTY(Transient)
	TArray<TObjectPtr<UImage>> Tiles;

	TArray<FVector2D> TileCenters;
	TArray<FVector2D> TileSizes;

	/** Per-tile phase offset so the field shimmers instead of pulsing as one block. */
	TArray<float> TilePhases;

	FLinearColor FieldColor = FLinearColor::White;
	FLinearColor OddColor = FLinearColor::White;

	int32 OddIndex = INDEX_NONE;
	float Contrast = 0.3f;

	float WrongFlashTimer = 0.f;
	int32 WrongTile = INDEX_NONE;

	/** Short pause after a correct find before the next grid appears. */
	float SettleTimer = 0.f;
};
