// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#include "Minigames/StoryMemoryPairsMinigame.h"

#include "Components/CanvasPanel.h"
#include "Components/Image.h"
#include "Components/SlateWrapperTypes.h"
#include "Input/Events.h"
#include "Input/Reply.h"
#include "Layout/Geometry.h"
#include "StoryLog.h"

#define LOCTEXT_NAMESPACE "StoryMemoryPairs"

namespace
{
	/** Gap between two tiles. */
	constexpr float GTileGutter = 10.f;

	/** Kept clear around the board so no tile ends up flush against the panel edge. */
	constexpr float GBoardInset = 24.f;

	/** Smallest tile that is still comfortably clickable on a cramped field. */
	constexpr float GMinTileSide = 30.f;

	/** Ceiling, so a two-pair board does not turn into four slabs the size of the dialogue box. */
	constexpr float GMaxTileSide = 96.f;

	/** Pause between a cleared board and the next one. */
	constexpr float GBoardSettleSeconds = 0.7f;

	/**
	 * How long a matched pair is held before it is booked - a beat, so the resolve feedback does not
	 * land in the same frame as the reveal. Unlike a mismatch there is nothing left to read off the
	 * board: matched tiles keep their faces. Charging a match the full MismatchHoldSeconds costs a
	 * board more of the shared duration than it can spare - see the pair count below.
	 */
	constexpr float GMatchHoldSeconds = 0.15f;

	/** Matches the header's ClampMin/ClampMax on the pair counts. */
	constexpr int32 GMinPairs = 2;
	constexpr int32 GMaxPairs = 12;

	/** Everything the layout needs; derived purely from (tile count, play area). */
	struct FBoardGrid
	{
		int32 Columns = 1;
		int32 Rows = 1;
		float TileSide = GMinTileSide;
		float GridTop = 0.f;
		float AreaWidth = 0.f;
	};

	FBoardGrid MakeBoardGrid(int32 TileCount, const FVector2D& Area)
	{
		FBoardGrid Grid;
		if (TileCount <= 0)
		{
			return Grid;
		}

		// ceil(sqrt) lays a board out roughly square; the loop then widens it until it is never
		// taller than it is wide, because the play area is a letterbox strip - height is the axis
		// that runs out first and a tall board would shrink the tiles for nothing.
		Grid.Columns = FMath::Max(1, FMath::CeilToInt(FMath::Sqrt(static_cast<float>(TileCount))));
		Grid.Rows = FMath::DivideAndRoundUp(TileCount, Grid.Columns);
		while (Grid.Rows > Grid.Columns && Grid.Columns < TileCount)
		{
			++Grid.Columns;
			Grid.Rows = FMath::DivideAndRoundUp(TileCount, Grid.Columns);
		}

		Grid.AreaWidth = static_cast<float>(Area.X);
		const float AreaHeight = static_cast<float>(Area.Y);

		// Columns and Rows are both >= 1 by construction, so neither division can be by zero.
		const float WidthBudget = (Grid.AreaWidth - GBoardInset - GTileGutter * (Grid.Columns - 1)) / Grid.Columns;
		const float HeightBudget = (AreaHeight - GBoardInset - GTileGutter * (Grid.Rows - 1)) / Grid.Rows;

		// Square tiles, sized by whichever axis runs out first. The lower clamp also covers a
		// pre-first-paint geometry, which would otherwise produce zero-sized, unclickable tiles.
		Grid.TileSide = FMath::Clamp(FMath::Min(WidthBudget, HeightBudget), GMinTileSide, GMaxTileSide);

		const float BoardHeight = Grid.Rows * Grid.TileSide + (Grid.Rows - 1) * GTileGutter;
		Grid.GridTop = (AreaHeight - BoardHeight) * 0.5f;

		return Grid;
	}

	FVector2D TileCenterFor(int32 Index, int32 TileCount, const FBoardGrid& Grid)
	{
		const int32 RowIndex = Index / Grid.Columns;
		const int32 ColumnIndex = Index % Grid.Columns;

		// Rows are centred individually so a partial last row (10 tiles over 4 columns) sits
		// centred instead of hugging the left edge.
		const int32 TilesInRow = FMath::Clamp(TileCount - RowIndex * Grid.Columns, 1, Grid.Columns);
		const float RowWidth = TilesInRow * Grid.TileSide + (TilesInRow - 1) * GTileGutter;
		const float RowLeft = (Grid.AreaWidth - RowWidth) * 0.5f;

		return FVector2D(
			RowLeft + ColumnIndex * (Grid.TileSide + GTileGutter) + Grid.TileSide * 0.5f,
			Grid.GridTop + RowIndex * (Grid.TileSide + GTileGutter) + Grid.TileSide * 0.5f);
	}
}

void UStoryMemoryPairsMinigame::NativeStartMinigame()
{
	// A widget only receives mouse events while it actually hit-tests.
	SetVisibility(ESlateVisibility::Visible);

	if (FaceColors.Num() == 0)
	{
		// Eight hues far enough apart to be told apart at a glance and - the part that actually
		// matters here - from memory several seconds later. Two similar blues make the game feel
		// unfair rather than hard, so nothing muddy or near-neighbouring belongs in this list.
		FaceColors.Add(FLinearColor(1.f, 0.68f, 0.12f, 1.f));	// amber
		FaceColors.Add(FLinearColor(0.14f, 0.85f, 1.f, 1.f));	// cyan
		FaceColors.Add(FLinearColor(1.f, 0.22f, 0.78f, 1.f));	// magenta
		FaceColors.Add(FLinearColor(0.42f, 1.f, 0.22f, 1.f));	// lime
		FaceColors.Add(FLinearColor(1.f, 0.31f, 0.20f, 1.f));	// scarlet
		FaceColors.Add(FLinearColor(0.56f, 0.38f, 1.f, 1.f));	// violet
		FaceColors.Add(FLinearColor(0.10f, 0.78f, 0.60f, 1.f));	// teal
		FaceColors.Add(FLinearColor(0.95f, 0.92f, 0.60f, 1.f));	// sand
	}

	BuildBoard();

	// A board that could not be built is unplayable and, on an untimed config, would park the
	// dialogue in its minigame state with no exit. Report the loss now and let the row's
	// MinigameLoseRow take over.
	if (Tiles.Num() < 2)
	{
		FinishMinigame(false, 0.f);
		return;
	}

	UE_LOG(LogStory, Verbose, TEXT("Memory pairs started: %d tiles, %d boards, %d mistakes allowed"),
		Tiles.Num(), Config.Rounds, Config.AllowedMistakes);
}

void UStoryMemoryPairsMinigame::BuildBoard()
{
	// Called again for every new board, so the previous tiles have to go first. This game puts
	// nothing else on the canvas, which makes clearing the whole play area the right hammer - it
	// also keeps the base's SpawnedElements list from collecting a dead entry per round.
	ClearPlayArea();

	Tiles.Reset();
	TileCenters.Reset();
	TileSizes.Reset();
	FaceIds.Reset();
	bMatched.Reset();

	FirstPick = INDEX_NONE;
	SecondPick = INDEX_NONE;

	// Board size comes from Difficulty alone. Config.Rounds counts whole boards here, not single
	// beats as in every other game, so the rounds already multiply the work billed against the one
	// DurationSeconds - a board that also grew per cleared round put the default config (3 boards,
	// Difficulty 0.4, 20s) past its own timeout in forced waiting alone, before the first click.
	const int32 Pairs = FMath::Clamp(
		FMath::RoundToInt(ByDifficulty(static_cast<float>(EasyPairCount), static_cast<float>(HardPairCount))),
		GMinPairs, GMaxPairs);
	const int32 TileCount = Pairs * 2;

	FaceIds.Reserve(TileCount);
	for (int32 FaceId = 0; FaceId < Pairs; ++FaceId)
	{
		FaceIds.Add(FaceId);
		FaceIds.Add(FaceId);
	}

	// Fisher-Yates through the shared stream rather than FMath::Rand, so a seeded config deals the
	// exact same board every time it is replayed.
	for (int32 Index = FaceIds.Num() - 1; Index > 0; --Index)
	{
		FaceIds.Swap(Index, Rand.RandRange(0, Index));
	}

	bMatched.Init(false, TileCount);
	PairsRemaining = Pairs;

	// Set before the tiles are built: ApplyTileColour reads the phase to decide face or back, and
	// Peeking is what makes the whole board open with its faces up.
	Phase = EPhase::Peeking;
	PhaseTimer = FMath::Max(0.f, ByDifficulty(EasyPeekSeconds, HardPeekSeconds));

	const FBoardGrid Grid = MakeBoardGrid(TileCount, GetPlayAreaSize());

	for (int32 Index = 0; Index < TileCount; ++Index)
	{
		const FVector2D Center = TileCenterFor(Index, TileCount, Grid);
		const FVector2D TileSize(Grid.TileSide, Grid.TileSide);

		UImage* Tile = AddMarker(FName(*FString::Printf(TEXT("MemoryTile_%d"), Index)), TileSize, BackColor, 0);
		if (!Tile)
		{
			// Only happens when the widget tree is gone. A half-built board hides one half of a
			// pair behind nothing and can never be cleared, so drop it whole - both callers check
			// Tiles.Num() and end the run rather than letting it hang on the timeout.
			UE_LOG(LogStory, Error, TEXT("%s: memory board could not build tile %d of %d; abandoning the board."),
				*GetName(), Index, TileCount);

			Tiles.Reset();
			TileCenters.Reset();
			TileSizes.Reset();
			FaceIds.Reset();
			bMatched.Reset();
			PairsRemaining = 0;
			return;
		}

		SetCanvasPosition(Tile, Center);

		Tiles.Add(Tile);
		TileCenters.Add(Center);
		TileSizes.Add(TileSize);
	}

	for (int32 Index = 0; Index < Tiles.Num(); ++Index)
	{
		ApplyTileColour(Index);
	}

	UE_LOG(LogStory, Verbose, TEXT("Memory pairs board %d/%d: %d pairs, peek %.2fs"),
		RoundsCleared + 1, Config.Rounds, Pairs, PhaseTimer);
}

void UStoryMemoryPairsMinigame::NativeTickMinigame(float DeltaSeconds)
{
	// The opening board is laid out inside NativeStartMinigame, before the canvas has ever been
	// painted, so it sits in the fallback play area and not the real one. Re-fit it on the first
	// frame with usable geometry (and on any later resize).
	if (Tiles.Num() > 0 && TileCenters.Num() == Tiles.Num() && TileSizes.Num() == Tiles.Num())
	{
		const FBoardGrid Grid = MakeBoardGrid(Tiles.Num(), GetPlayAreaSize());
		const FVector2D FirstCenter = TileCenterFor(0, Tiles.Num(), Grid);

		// The layout is a pure function of (tile count, area size), so one tile disagreeing means
		// all of them do. Comparing first keeps SetPosition/SetSize - which invalidate the canvas
		// layout, not just its paint - out of the steady-state frame.
		if (!FirstCenter.Equals(TileCenters[0], 0.5) ||
			!FMath::IsNearlyEqual(static_cast<float>(TileSizes[0].X), Grid.TileSide, 0.5f))
		{
			for (int32 Index = 0; Index < Tiles.Num(); ++Index)
			{
				TileCenters[Index] = TileCenterFor(Index, Tiles.Num(), Grid);
				TileSizes[Index] = FVector2D(Grid.TileSide, Grid.TileSide);

				SetCanvasPosition(Tiles[Index], TileCenters[Index]);
				SetCanvasSize(Tiles[Index], TileSizes[Index]);
			}
		}
	}

	if (Phase == EPhase::Playing)
	{
		// Purely input driven; the base's timeout is the only clock that matters here.
		return;
	}

	PhaseTimer -= DeltaSeconds;
	if (PhaseTimer > 0.f)
	{
		return;
	}

	switch (Phase)
	{
	case EPhase::Peeking:
		// Phase first, then the refresh - that pass is what flips every unmatched tile face down.
		Phase = EPhase::Playing;
		for (int32 Index = 0; Index < Tiles.Num(); ++Index)
		{
			ApplyTileColour(Index);
		}
		break;

	case EPhase::Judging:
	{
		// The bMatched checks ride along so the writes below need no second guard.
		const bool bPairMatched =
			FaceIds.IsValidIndex(FirstPick) && FaceIds.IsValidIndex(SecondPick) &&
			bMatched.IsValidIndex(FirstPick) && bMatched.IsValidIndex(SecondPick) &&
			FaceIds[FirstPick] == FaceIds[SecondPick];

		if (bPairMatched)
		{
			bMatched[FirstPick] = true;
			bMatched[SecondPick] = true;
			--PairsRemaining;
			OnPairResolved(true, PairsRemaining);
		}
		else
		{
			ScoreRound(false);
			OnPairResolved(false, PairsRemaining);

			UE_LOG(LogStory, Verbose, TEXT("Memory pairs mismatch on tiles %d/%d; %d mistakes of %d allowed"),
				FirstPick, SecondPick, Mistakes, Config.AllowedMistakes);

			if (Mistakes > Config.AllowedMistakes)
			{
				// Everything this function touches is emptied by NativeStopMinigame in here.
				FinishMinigame(false, GetProgress());
				return;
			}
		}

		FirstPick = INDEX_NONE;
		SecondPick = INDEX_NONE;
		Phase = EPhase::Playing;

		for (int32 Index = 0; Index < Tiles.Num(); ++Index)
		{
			ApplyTileColour(Index);
		}

		if (PairsRemaining <= 0)
		{
			ScoreRound(true);

			UE_LOG(LogStory, Verbose, TEXT("Memory pairs board cleared: %d/%d"), RoundsCleared, Config.Rounds);

			if (RoundsCleared >= Config.Rounds)
			{
				// A board is either cleared or it is not, so a win is always a full score.
				FinishMinigame(true, 1.f);
				return;
			}

			Phase = EPhase::Settling;
			PhaseTimer = GBoardSettleSeconds;
		}
		break;
	}

	case EPhase::Settling:
		BuildBoard();
		if (Tiles.Num() < 2)
		{
			// Same reasoning as the opening board, except the player has already earned progress.
			FinishMinigame(false, GetProgress());
			return;
		}
		break;

	default:
		break;
	}
}

int32 UStoryMemoryPairsMinigame::TileUnderPosition(const FVector2D& LocalPosition) const
{
	const int32 Count = FMath::Min(TileCenters.Num(), TileSizes.Num());
	for (int32 Index = 0; Index < Count; ++Index)
	{
		const FVector2D Half = TileSizes[Index] * 0.5f;
		const FVector2D Delta = LocalPosition - TileCenters[Index];
		if (FMath::Abs(Delta.X) <= Half.X && FMath::Abs(Delta.Y) <= Half.Y)
		{
			return Index;
		}
	}

	return INDEX_NONE;
}

void UStoryMemoryPairsMinigame::ApplyTileColour(int32 Index)
{
	if (!Tiles.IsValidIndex(Index) || !Tiles[Index] || !FaceIds.IsValidIndex(Index))
	{
		return;
	}

	// The single place that decides whether a tile shows its face. Spreading this over the click
	// handler, the peek and the judgement is how these games end up with tiles stuck face up.
	const bool bShowFace =
		(bMatched.IsValidIndex(Index) && bMatched[Index]) ||
		Index == FirstPick ||
		Index == SecondPick ||
		Phase == EPhase::Peeking;

	FLinearColor Tint = BackColor;
	if (bShowFace)
	{
		// Cycled: a twelve-pair board asks for more faces than the default palette holds.
		Tint = (FaceColors.Num() > 0)
			? FaceColors[FMath::Abs(FaceIds[Index]) % FaceColors.Num()]
			: Config.AccentColor;
	}

	SetMarkerColor(Tiles[Index], Tint);
}

FReply UStoryMemoryPairsMinigame::NativeOnMouseButtonDown(const FGeometry& InGeometry, const FPointerEvent& InMouseEvent)
{
	if (bRunning && !bResultReported && Phase == EPhase::Playing)
	{
		FVector2D Local = FVector2D::ZeroVector;
		bool bHavePosition = GetPlayAreaMousePosition(Local);
		if (!bHavePosition && PlayArea)
		{
			// Touch and gamepad-driven pointers have no OS cursor for the helper to read, so fall
			// back to the event's own absolute position.
			Local = PlayArea->GetCachedGeometry().AbsoluteToLocal(InMouseEvent.GetScreenSpacePosition());
			bHavePosition = true;
		}

		const int32 TileIndex = bHavePosition ? TileUnderPosition(Local) : INDEX_NONE;
		const bool bAlreadyMatched = bMatched.IsValidIndex(TileIndex) && bMatched[TileIndex];

		// A cleared tile is scenery, and clicking the tile that is already face up must not become
		// the second pick - it would happily match itself.
		if (TileIndex != INDEX_NONE && !bAlreadyMatched && TileIndex != FirstPick && FaceIds.IsValidIndex(TileIndex))
		{
			if (FirstPick == INDEX_NONE)
			{
				FirstPick = TileIndex;
				OnTileRevealed(TileIndex, FaceIds[TileIndex]);
				ApplyTileColour(TileIndex);
			}
			else
			{
				SecondPick = TileIndex;
				OnTileRevealed(TileIndex, FaceIds[TileIndex]);
				ApplyTileColour(TileIndex);

				// A mismatch is held so the player gets to read both faces before they flip back. A
				// match is not: its tiles stay face up once they are booked, so nothing is lost by
				// resolving it on the next beat - and paying the mismatch hold per pair is what
				// makes a full board cost more seconds than the config gives it. Min() keeps the
				// match from outlasting a mismatch on a config that holds one very briefly.
				const float MismatchHold = FMath::Max(0.05f, MismatchHoldSeconds);
				const bool bFacesMatch = FaceIds.IsValidIndex(FirstPick) && FaceIds[FirstPick] == FaceIds[SecondPick];

				// Only the wait is decided here; the Judging case re-reads both faces and owns the
				// verdict, so a disagreement could cost a beat but never a wrong result.
				Phase = EPhase::Judging;
				PhaseTimer = bFacesMatch ? FMath::Min(GMatchHoldSeconds, MismatchHold) : MismatchHold;
			}
		}
	}

	// Always handled, even on a miss: the dialogue widget below advances the line on any click.
	return FReply::Handled();
}

FText UStoryMemoryPairsMinigame::GetDefaultPrompt() const
{
	return LOCTEXT("MemoryPairsPrompt", "Turn over two tiles at a time and clear the matching pairs.");
}

void UStoryMemoryPairsMinigame::NativeStopMinigame()
{
	// The base removes the tile widgets; these arrays only hold views onto them.
	Tiles.Empty();
	TileCenters.Empty();
	TileSizes.Empty();
	FaceIds.Empty();
	bMatched.Empty();

	Phase = EPhase::Peeking;
	PhaseTimer = 0.f;
	FirstPick = INDEX_NONE;
	SecondPick = INDEX_NONE;
	PairsRemaining = 0;
}

#undef LOCTEXT_NAMESPACE
