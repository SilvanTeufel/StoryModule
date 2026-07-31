// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Minigames/StoryMinigameWidgetBase.h"
#include "StoryMemoryPairsMinigame.generated.h"

class UImage;

/**
 * Concentration. A grid of face-down tiles hides matching pairs; turn two over, keep them if they
 * match, and clear the board. A brief peek at the start shows everything, which turns it from
 * pure luck into an actual memory test.
 *
 * Simon asks you to remember an order; this asks you to remember a place. Different muscle, and
 * it suits a calmer beat - sorting an archive, recognising faces, matching sigils.
 *
 * Reads: Rounds (boards to clear), Difficulty (pairs and peek length), AllowedMistakes (failed
 * turns), DurationSeconds, RandomSeed, Accent/Success/FailColor.
 */
UCLASS(BlueprintType, Blueprintable)
class STORYMODULE_API UStoryMemoryPairsMinigame : public UStoryMinigameWidgetBase
{
	GENERATED_BODY()

public:
	virtual EStoryMinigameKind GetMinigameKind() const override { return EStoryMinigameKind::MemoryPairs; }

	virtual FReply NativeOnMouseButtonDown(const FGeometry& InGeometry, const FPointerEvent& InMouseEvent) override;

	/** Pairs on the board at Difficulty 0 / 1. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Memory Pairs", meta = (ClampMin = "2", ClampMax = "12"))
	int32 EasyPairCount = 3;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Memory Pairs", meta = (ClampMin = "2", ClampMax = "12"))
	int32 HardPairCount = 8;

	/** How long the whole board is shown before it flips down, at Difficulty 0 / 1. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Memory Pairs", meta = (ClampMin = "0.0", ClampMax = "10.0"))
	float EasyPeekSeconds = 2.6f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Memory Pairs", meta = (ClampMin = "0.0", ClampMax = "10.0"))
	float HardPeekSeconds = 1.0f;

	/** How long a mismatched pair stays visible before flipping back. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Memory Pairs", meta = (ClampMin = "0.1", ClampMax = "4.0"))
	float MismatchHoldSeconds = 0.75f;

	/** Face colours, cycled when a board needs more pairs than there are entries. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Memory Pairs")
	TArray<FLinearColor> FaceColors;

	/** Colour of a face-down tile. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Memory Pairs")
	FLinearColor BackColor = FLinearColor(0.12f, 0.13f, 0.17f, 1.f);

protected:
	virtual void NativeStartMinigame() override;
	virtual void NativeTickMinigame(float DeltaSeconds) override;
	virtual void NativeStopMinigame() override;
	virtual FText GetDefaultPrompt() const override;

	UFUNCTION(BlueprintImplementableEvent, Category = "Memory Pairs")
	void OnTileRevealed(int32 TileIndex, int32 FaceId);

	UFUNCTION(BlueprintImplementableEvent, Category = "Memory Pairs")
	void OnPairResolved(bool bPairMatched, int32 PairsLeft);

private:
	/** Peeking shows every face; Playing accepts clicks; Judging holds a mismatch on screen. */
	enum class EPhase : uint8 { Peeking, Playing, Judging, Settling };

	void BuildBoard();
	int32 TileUnderPosition(const FVector2D& LocalPosition) const;
	void ApplyTileColour(int32 Index);

	UPROPERTY(Transient)
	TArray<TObjectPtr<UImage>> Tiles;

	TArray<FVector2D> TileCenters;
	TArray<FVector2D> TileSizes;

	/** Which face each tile hides. Two tiles share every id. */
	TArray<int32> FaceIds;

	TArray<bool> bMatched;

	EPhase Phase = EPhase::Peeking;
	float PhaseTimer = 0.f;

	int32 FirstPick = INDEX_NONE;
	int32 SecondPick = INDEX_NONE;

	int32 PairsRemaining = 0;
};
