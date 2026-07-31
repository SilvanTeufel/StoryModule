// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#include "Minigames/StoryHiddenSpotMinigame.h"

#include "Components/CanvasPanel.h"
#include "Components/Image.h"
#include "Components/SlateWrapperTypes.h"
#include "Input/Events.h"
#include "Input/Reply.h"
#include "Layout/Geometry.h"
#include "Math/Color.h"
#include "Math/UnrealMathUtility.h"
#include "Math/Vector2D.h"
#include "StoryLog.h"

#define LOCTEXT_NAMESPACE "StoryHiddenSpot"

namespace
{
	/** Gap between two tiles. Wide enough that neighbouring shades never bleed into each other. */
	constexpr float StoryHiddenSpotGutter = 10.f;

	/** Kept clear around the block so the prompt and timer above it never sit on a tile. */
	constexpr float StoryHiddenSpotInset = 72.f;

	/** Floor for a tile edge: below this a 12x12 field on a small panel is not reliably clickable. */
	constexpr float StoryHiddenSpotMinTileSide = 14.f;

	/** Pause between a correct find and the next grid, so the hit registers before it is replaced. */
	constexpr float StoryHiddenSpotSettleSeconds = 0.55f;

	/** How long a wrongly clicked tile stays tinted. */
	constexpr float StoryHiddenSpotWrongFlashSeconds = 0.35f;

	/** Contrast never decays past this, or the odd tile stops being findable at all. */
	constexpr float StoryHiddenSpotMinContrast = 0.03f;

	/** How far the field colour is pulled towards its own luminance. */
	constexpr float StoryHiddenSpotDesaturation = 0.35f;

	/** Metrics of a Size x Size block of square tiles, centred in the play area. */
	struct FStoryHiddenSpotGrid
	{
		float TileSide = StoryHiddenSpotMinTileSide;

		/** Top-left corner of the whole block, not of a tile. */
		FVector2D BlockOrigin = FVector2D::ZeroVector;
	};

	FStoryHiddenSpotGrid ComputeGrid(const FVector2D& Area, int32 Edge)
	{
		FStoryHiddenSpotGrid Grid;

		// Edge is a divisor below. The caller clamps it to 2..12, but a stale tile array could still
		// hand a zero in here.
		const int32 Columns = FMath::Max(1, Edge);
		const float Gutters = StoryHiddenSpotGutter * (Columns - 1);

		const float WidthBudget = (static_cast<float>(Area.X) - StoryHiddenSpotInset - Gutters) / Columns;
		const float HeightBudget = (static_cast<float>(Area.Y) - StoryHiddenSpotInset - Gutters) / Columns;

		// Square tiles, sized by whichever axis runs out first. The floor stops a pre-first-paint
		// geometry from producing zero-sized - and therefore unclickable - tiles.
		Grid.TileSide = FMath::Max(StoryHiddenSpotMinTileSide, FMath::Min(WidthBudget, HeightBudget));

		const float Extent = Columns * Grid.TileSide + Gutters;
		Grid.BlockOrigin = FVector2D(
			(static_cast<float>(Area.X) - Extent) * 0.5f,
			(static_cast<float>(Area.Y) - Extent) * 0.5f);

		return Grid;
	}

	FVector2D TileCenterFor(const FStoryHiddenSpotGrid& Grid, int32 Edge, int32 Index)
	{
		const int32 Columns = FMath::Max(1, Edge);
		const int32 RowIndex = Index / Columns;
		const int32 ColumnIndex = Index % Columns;

		return Grid.BlockOrigin + FVector2D(
			ColumnIndex * (Grid.TileSide + StoryHiddenSpotGutter) + Grid.TileSide * 0.5f,
			RowIndex * (Grid.TileSide + StoryHiddenSpotGutter) + Grid.TileSide * 0.5f);
	}
}

void UStoryHiddenSpotMinigame::NativeStartMinigame()
{
	// A widget only receives mouse events while it actually hit-tests.
	SetVisibility(ESlateVisibility::Visible);

	Contrast = FMath::Max(StoryHiddenSpotMinContrast, ByDifficulty(EasyContrast, HardContrast));

	BuildGrid();

	// No tiles means nothing the player could ever click. On an untimed config that would park the
	// dialogue in its minigame state forever, so report the loss now the way Simon does.
	if (Tiles.Num() == 0)
	{
		FinishMinigame(false, 0.f);
		return;
	}

	UE_LOG(LogStory, Verbose, TEXT("HiddenSpot started: %d tiles, contrast %.3f, %d rounds"),
		Tiles.Num(), Contrast, Config.Rounds);
}

void UStoryHiddenSpotMinigame::BuildGrid()
{
	// Called again for every round, so last round's tiles have to leave the canvas first. This game
	// puts nothing else in the play area, which makes clearing all of it the right hammer - it also
	// keeps the base's SpawnedElements from collecting a dead entry per round.
	ClearPlayArea();

	Tiles.Reset();
	TileCenters.Reset();
	TileSizes.Reset();
	TilePhases.Reset();

	OddIndex = INDEX_NONE;
	WrongTile = INDEX_NONE;
	WrongFlashTimer = 0.f;
	SettleTimer = 0.f;

	// Two cleared rounds add one row and one column: the field grows steadily without the tiles
	// collapsing onto the size floor after a long run.
	const int32 Edge = FMath::Clamp(
		FMath::RoundToInt(ByDifficulty(static_cast<float>(EasyGridSize), static_cast<float>(HardGridSize))) + RoundsCleared / 2,
		2, 12);

	// Desaturate() lerps towards a grey whose alpha is zero, so it fades the colour out as well as
	// draining it. The breathing owns brightness here, so the field is put back to fully opaque.
	FieldColor = Config.AccentColor.Desaturate(StoryHiddenSpotDesaturation);
	FieldColor.A = 1.f;

	// Nudging hue *and* brightness by a hair is what makes this a search: a tile that is simply a
	// different colour is found instantly, one that is a slightly different shade of the same colour
	// has to be looked for. Channels are clamped because the accent may already sit at an extreme.
	OddColor = FLinearColor(
		FMath::Clamp(FieldColor.R + Contrast * 0.6f, 0.f, 1.f),
		FMath::Clamp(FieldColor.G - Contrast * 0.35f, 0.f, 1.f),
		FMath::Clamp(FieldColor.B + Contrast * 0.25f, 0.f, 1.f),
		FieldColor.A);

	const FStoryHiddenSpotGrid Grid = ComputeGrid(GetPlayAreaSize(), Edge);
	const int32 TileCount = Edge * Edge;

	// Rolled before the widgets exist so the odd tile is decided once, whatever the loop below runs
	// into. OddIndex itself is only published after the whole grid stands.
	const int32 ChosenOdd = Rand.RandRange(0, TileCount - 1);

	for (int32 Index = 0; Index < TileCount; ++Index)
	{
		const FVector2D Center = TileCenterFor(Grid, Edge, Index);
		const FVector2D TileSize(Grid.TileSide, Grid.TileSide);

		UImage* Tile = AddMarker(FName(*FString::Printf(TEXT("HiddenSpotTile_%d"), Index)), TileSize,
			(Index == ChosenOdd) ? OddColor : FieldColor, 0);

		if (!Tile)
		{
			// Only reachable once the widget tree is gone. A partial grid would leave the hit-test
			// caches describing a field the player cannot see, and could drop the odd tile itself,
			// so the whole board is abandoned and the callers resolve the run.
			UE_LOG(LogStory, Warning, TEXT("%s: could not build tile %d of %d; abandoning the grid."),
				*GetName(), Index, TileCount);

			Tiles.Reset();
			TileCenters.Reset();
			TileSizes.Reset();
			TilePhases.Reset();
			return;
		}

		SetCanvasPosition(Tile, Center);

		Tiles.Add(Tile);
		TileCenters.Add(Center);
		TileSizes.Add(TileSize);

		// Per-tile phase: a field that pulses as one block would hand the odd tile over by its own
		// rhythm the moment it drifted out of step.
		TilePhases.Add(Rand.FRand() * 2.f * UE_PI);
	}

	OddIndex = ChosenOdd;
}

void UStoryHiddenSpotMinigame::NativeTickMinigame(float DeltaSeconds)
{
	const int32 Edge = FMath::RoundToInt(FMath::Sqrt(static_cast<float>(Tiles.Num())));

	// The canvas has no cached geometry on the frame the grid is built, so the first layout landed
	// on the fallback play area. Re-apply it as soon as real geometry exists - and again after any
	// resize - but never re-roll: the answer must not move out from under the player's cursor.
	if (Edge > 0 && Edge * Edge == Tiles.Num() && TileCenters.Num() == Tiles.Num() && TileSizes.Num() == Tiles.Num())
	{
		const FStoryHiddenSpotGrid Grid = ComputeGrid(GetPlayAreaSize(), Edge);
		const FVector2D FirstCenter = TileCenterFor(Grid, Edge, 0);

		if (!FMath::IsNearlyEqual(static_cast<float>(TileSizes[0].X), Grid.TileSide, 0.5f)
			|| !TileCenters[0].Equals(FirstCenter, 0.5))
		{
			for (int32 Index = 0; Index < Tiles.Num(); ++Index)
			{
				TileCenters[Index] = TileCenterFor(Grid, Edge, Index);
				TileSizes[Index] = FVector2D(Grid.TileSide, Grid.TileSide);

				// Caches and widgets move together, so hit testing never needs widget geometry.
				UImage* Tile = Tiles[Index];
				SetCanvasPosition(Tile, TileCenters[Index]);
				SetCanvasSize(Tile, TileSizes[Index]);
			}
		}
	}

	if (WrongFlashTimer > 0.f)
	{
		WrongFlashTimer = FMath::Max(0.f, WrongFlashTimer - DeltaSeconds);
		if (WrongFlashTimer <= 0.f)
		{
			WrongTile = INDEX_NONE;
		}
	}

	const float BreathePhase = ElapsedTime * BreatheHz * 2.f * UE_PI;

	for (int32 Index = 0; Index < Tiles.Num(); ++Index)
	{
		UImage* Tile = Tiles[Index];
		if (!Tile)
		{
			continue;
		}

		if (Index == WrongTile && WrongFlashTimer > 0.f)
		{
			SetMarkerColor(Tile, Config.FailColor);
			continue;
		}

		// A found tile holds its success tint for the whole settle pause; breathing it again would
		// read as "still searching" on the round the player just won.
		if (Index == OddIndex && SettleTimer > 0.f)
		{
			SetMarkerColor(Tile, Config.SuccessColor);
			continue;
		}

		const float Phase = TilePhases.IsValidIndex(Index) ? TilePhases[Index] : 0.f;
		const float Pulse = 0.85f + 0.15f * FMath::Sin(BreathePhase + Phase);

		// The odd tile breathes on exactly the same curve as the field - motion that singled it out
		// would give the answer away for free, whatever the contrast is doing.
		// Brightness rather than alpha: at low contrast the panel showing through a fading tile is a
		// far bigger cue than the few percent of colour the tile is supposed to be found by.
		const FLinearColor Base = (Index == OddIndex) ? OddColor : FieldColor;
		SetMarkerColor(Tile, FLinearColor(Base.R * Pulse, Base.G * Pulse, Base.B * Pulse, Base.A));
	}

	if (SettleTimer > 0.f)
	{
		SettleTimer -= DeltaSeconds;
		if (SettleTimer <= 0.f)
		{
			// BuildGrid resets the timer itself; this is only the "next round" edge.
			SettleTimer = 0.f;
			BuildGrid();

			// A grid that failed to build leaves nothing to click. Resolve the run instead of
			// leaving the player staring at an empty panel until the timeout.
			if (Tiles.Num() == 0)
			{
				FinishMinigame(false, GetProgress());
			}
		}
	}
}

int32 UStoryHiddenSpotMinigame::TileUnderPosition(const FVector2D& LocalPosition) const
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

FReply UStoryHiddenSpotMinigame::NativeOnMouseButtonDown(const FGeometry& InGeometry, const FPointerEvent& InMouseEvent)
{
	// During the settle pause the board on screen is already spent; a click would resolve against a
	// grid that is about to be replaced, so it is swallowed rather than scored.
	if (!bRunning || bResultReported || SettleTimer > 0.f)
	{
		return FReply::Handled();
	}

	FVector2D Local = FVector2D::ZeroVector;
	bool bHavePosition = GetPlayAreaMousePosition(Local);
	if (!bHavePosition && PlayArea)
	{
		// Touch and gamepad-driven pointers have no OS cursor for the helper to read, so fall back
		// to the event's own absolute position.
		Local = PlayArea->GetCachedGeometry().AbsoluteToLocal(InMouseEvent.GetScreenSpacePosition());
		bHavePosition = true;
	}

	if (!bHavePosition)
	{
		return FReply::Handled();
	}

	const int32 TileIndex = TileUnderPosition(Local);
	if (TileIndex == INDEX_NONE)
	{
		// Clicking the gutter is not a mistake - the tiles are small and the gaps are not targets.
		return FReply::Handled();
	}

	if (TileIndex == OddIndex)
	{
		if (Tiles.IsValidIndex(TileIndex))
		{
			SetMarkerColor(Tiles[TileIndex], Config.SuccessColor);
		}

		ScoreRound(true);
		OnTileClicked(TileIndex, true);

		// The next grid is both bigger and closer in colour, so the ramp bites twice.
		Contrast = FMath::Max(StoryHiddenSpotMinContrast, Contrast * ContrastDecayPerRound);

		UE_LOG(LogStory, Verbose, TEXT("HiddenSpot found tile %d: %d/%d cleared, next contrast %.3f"),
			TileIndex, RoundsCleared, Config.Rounds, Contrast);

		if (RoundsCleared >= Config.Rounds)
		{
			// Finding the odd tile has no partial quality, so a win is always a full score.
			FinishMinigame(true, 1.f);
			return FReply::Handled();
		}

		SettleTimer = StoryHiddenSpotSettleSeconds;
		return FReply::Handled();
	}

	ScoreRound(false);
	OnTileClicked(TileIndex, false);

	WrongTile = TileIndex;
	WrongFlashTimer = StoryHiddenSpotWrongFlashSeconds;

	UE_LOG(LogStory, Verbose, TEXT("HiddenSpot wrong tile %d (odd is %d); %d mistakes"),
		TileIndex, OddIndex, Mistakes);

	if (Mistakes > Config.AllowedMistakes)
	{
		FinishMinigame(false, GetProgress());
	}

	// Always handled, even on a miss: the dialogue widget below advances the line on any click.
	return FReply::Handled();
}

FText UStoryHiddenSpotMinigame::GetDefaultPrompt() const
{
	return LOCTEXT("HiddenSpotPrompt", "One tile does not match. Find it.");
}

void UStoryHiddenSpotMinigame::NativeStopMinigame()
{
	// The base detaches the tile widgets; these arrays only hold views onto them.
	Tiles.Empty();
	TileCenters.Empty();
	TileSizes.Empty();
	TilePhases.Empty();

	OddIndex = INDEX_NONE;
	WrongTile = INDEX_NONE;
	WrongFlashTimer = 0.f;
	SettleTimer = 0.f;
}

#undef LOCTEXT_NAMESPACE
