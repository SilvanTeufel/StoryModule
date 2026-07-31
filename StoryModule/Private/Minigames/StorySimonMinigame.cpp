// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#include "Minigames/StorySimonMinigame.h"

#include "Components/CanvasPanel.h"
#include "Components/Image.h"
#include "Input/Events.h"
#include "Input/Reply.h"
#include "Layout/Geometry.h"
#include "StoryLog.h"

#define LOCTEXT_NAMESPACE "StorySimon"

namespace
{
	/** Gap between pads and between the grid and the play-area edge. */
	constexpr float GPadGutter = 18.f;

	/** Padding kept clear around the grid so the prompt/timer above it never overlaps a pad. */
	constexpr float GGridInset = 80.f;

	/** How dark an unlit pad is drawn relative to its own colour. */
	constexpr float GDarkFactor = 0.28f;

	/** Lead-in before the first pad of a playback lights up. */
	constexpr float GPlaybackLeadIn = 0.45f;

	/** Lead-in before a failed round is shown again. Longer, so the mistake registers first. */
	constexpr float GReplayLeadIn = 0.6f;

	/** Pause between a completed round and the next playback. */
	constexpr float GSettleSeconds = 0.7f;

	/** Seconds a pressed pad shows its hit/miss tint. */
	constexpr float GPressFeedbackSeconds = 0.22f;
}

void UStorySimonMinigame::NativeStartMinigame()
{
	// A widget only receives mouse events while it actually hit-tests.
	SetVisibility(ESlateVisibility::Visible);

	if (PadColors.Num() == 0)
	{
		// Four saturated, well separated hues - the pads have to stay tellable apart at a glance
		// and after the 0.28 darkening, so nothing muddy or near-white belongs in here.
		PadColors.Add(FLinearColor(1.f, 0.68f, 0.12f, 1.f));	// amber
		PadColors.Add(FLinearColor(0.14f, 0.85f, 1.f, 1.f));	// cyan
		PadColors.Add(FLinearColor(1.f, 0.22f, 0.78f, 1.f));	// magenta
		PadColors.Add(FLinearColor(0.42f, 1.f, 0.22f, 1.f));	// lime
	}

	Sequence.Reset();
	PressedPad = INDEX_NONE;
	PressFeedbackTimer = 0.f;
	bPressedCorrect = false;

	BuildPads();

	// A field with fewer than two pads is unplayable and, on an untimed config, would park the
	// dialogue in its minigame state with no exit. Report the loss now and let the row's
	// MinigameLoseRow take over.
	if (Pads.Num() < 2)
	{
		FinishMinigame(false, 0.f);
		return;
	}

	// SpeedScale shortens the flash rather than the gap so the rhythm stays readable when fast.
	FlashSeconds = FMath::Max(0.05f, ByDifficulty(EasyFlashSeconds, HardFlashSeconds) / FMath::Max(0.1f, Config.SpeedScale));

	BeginRound();

	UE_LOG(LogStory, Verbose, TEXT("Simon started: %d pads, %d rounds, flash %.2fs"),
		Pads.Num(), Config.Rounds, FlashSeconds);
}

void UStorySimonMinigame::BuildPads()
{
	Pads.Reset();
	PadCenters.Reset();
	PadSizes.Reset();

	const int32 DesiredCount = FMath::Clamp(PadCount, 2, 8);
	const int32 Columns = (DesiredCount <= 4) ? 2 : 3;
	const int32 RowCount = FMath::DivideAndRoundUp(DesiredCount, Columns);

	const FVector2D Area = GetPlayAreaSize();

	// Square pads, sized by whichever axis runs out first, with a floor so a pre-first-paint
	// geometry cannot produce zero-sized (and therefore unclickable) pads.
	const float WidthBudget = (Area.X - GGridInset - GPadGutter * (Columns - 1)) / Columns;
	const float HeightBudget = (Area.Y - GGridInset - GPadGutter * (RowCount - 1)) / RowCount;
	const float PadSide = FMath::Max(36.f, FMath::Min(WidthBudget, HeightBudget));

	const float GridHeight = RowCount * PadSide + (RowCount - 1) * GPadGutter;
	const float GridTop = (Area.Y - GridHeight) * 0.5f;

	for (int32 Index = 0; Index < DesiredCount; ++Index)
	{
		const int32 RowIndex = Index / Columns;
		const int32 ColumnIndex = Index % Columns;

		// Rows are centred individually so a partial last row (5 pads over 3 columns) sits centred
		// instead of hugging the left edge.
		const int32 PadsInRow = FMath::Min(Columns, DesiredCount - RowIndex * Columns);
		const float RowWidth = PadsInRow * PadSide + (PadsInRow - 1) * GPadGutter;
		const float RowLeft = (Area.X - RowWidth) * 0.5f;

		const FVector2D Size(PadSide, PadSide);
		const FVector2D Center(
			RowLeft + ColumnIndex * (PadSide + GPadGutter) + PadSide * 0.5f,
			GridTop + RowIndex * (PadSide + GPadGutter) + PadSide * 0.5f);

		FLinearColor Dark = PadColor(Index) * GDarkFactor;
		Dark.A = 1.f;

		UImage* Pad = AddMarker(FName(*FString::Printf(TEXT("SimonPad_%d"), Index)), Size, Dark, 0);
		if (!Pad)
		{
			// Only happens when the widget tree is gone. Stop here rather than desyncing the three
			// parallel arrays - everything downstream sizes itself off Pads.Num().
			UE_LOG(LogStory, Warning, TEXT("Simon could not build pad %d; continuing with %d pads"), Index, Pads.Num());
			break;
		}

		SetCanvasPosition(Pad, Center);

		Pads.Add(Pad);
		PadCenters.Add(Center);
		PadSizes.Add(Size);
	}

	if (Pads.Num() < 2)
	{
		UE_LOG(LogStory, Error, TEXT("Simon has fewer than two pads (%d); the round cannot be played"), Pads.Num());
	}
}

void UStorySimonMinigame::BeginRound()
{
	// Real Simon is cumulative: the sequence shown last round is replayed verbatim with one more
	// step tacked on, so existing entries are never re-rolled.
	const int32 DesiredLength = FMath::Max(1, StartingSequenceLength + RoundsCleared);
	if (Pads.Num() > 0)
	{
		while (Sequence.Num() < DesiredLength)
		{
			Sequence.Add(Rand.RandRange(0, Pads.Num() - 1));
		}
	}

	for (int32 Index = 0; Index < Pads.Num(); ++Index)
	{
		SetPadLit(Index, false);
	}

	Phase = EPhase::Showing;
	ShowIndex = 0;
	InputIndex = 0;
	PhaseTimer = GPlaybackLeadIn;
	LitPad = INDEX_NONE;
}

void UStorySimonMinigame::TickShowing(float DeltaSeconds)
{
	PhaseTimer -= DeltaSeconds;
	if (PhaseTimer > 0.f)
	{
		return;
	}

	// Two-state clock: a lit pad means the flash just ended, no lit pad means a gap just ended.
	if (LitPad != INDEX_NONE)
	{
		SetPadLit(LitPad, false);
		LitPad = INDEX_NONE;
		++ShowIndex;
		PhaseTimer = FMath::Max(0.02f, FlashSeconds * GapFraction);
		return;
	}

	if (!Sequence.IsValidIndex(ShowIndex))
	{
		Phase = EPhase::Awaiting;
		InputIndex = 0;
		PhaseTimer = 0.f;
		return;
	}

	LitPad = Sequence[ShowIndex];
	SetPadLit(LitPad, true);
	PhaseTimer = FlashSeconds;
	OnPadFlashed(LitPad);
}

void UStorySimonMinigame::NativeTickMinigame(float DeltaSeconds)
{
	switch (Phase)
	{
	case EPhase::Showing:
		TickShowing(DeltaSeconds);
		break;

	case EPhase::Awaiting:
		// Purely input driven; the base's timeout is the only clock that matters here.
		break;

	case EPhase::Settling:
		PhaseTimer -= DeltaSeconds;
		if (PhaseTimer <= 0.f)
		{
			BeginRound();
		}
		break;

	default:
		break;
	}

	if (PressFeedbackTimer > 0.f)
	{
		PressFeedbackTimer -= DeltaSeconds;
		if (PressFeedbackTimer <= 0.f)
		{
			PressFeedbackTimer = 0.f;
			// Restore whatever the playback state says it should be - a replay may have lit this
			// very pad while the feedback tint was still up.
			if (PressedPad != INDEX_NONE)
			{
				SetPadLit(PressedPad, PressedPad == LitPad);
			}
			PressedPad = INDEX_NONE;
		}
	}
}

int32 UStorySimonMinigame::PadUnderPosition(const FVector2D& LocalPosition) const
{
	const int32 Count = FMath::Min(PadCenters.Num(), PadSizes.Num());
	for (int32 Index = 0; Index < Count; ++Index)
	{
		const FVector2D Half = PadSizes[Index] * 0.5f;
		const FVector2D Delta = LocalPosition - PadCenters[Index];
		if (FMath::Abs(Delta.X) <= Half.X && FMath::Abs(Delta.Y) <= Half.Y)
		{
			return Index;
		}
	}

	return INDEX_NONE;
}

FReply UStorySimonMinigame::NativeOnMouseButtonDown(const FGeometry& InGeometry, const FPointerEvent& InMouseEvent)
{
	if (bRunning && !bResultReported && Phase == EPhase::Awaiting)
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

		if (bHavePosition)
		{
			const int32 PadIndex = PadUnderPosition(Local);
			if (PadIndex != INDEX_NONE)
			{
				PressPad(PadIndex);
			}
		}
	}

	// Always handled, even on a miss: the dialogue widget below advances the line on any click.
	return FReply::Handled();
}

void UStorySimonMinigame::PressPad(int32 PadIndex)
{
	if (!Pads.IsValidIndex(PadIndex) || !Sequence.IsValidIndex(InputIndex))
	{
		return;
	}

	const bool bCorrect = (Sequence[InputIndex] == PadIndex);

	PressedPad = PadIndex;
	bPressedCorrect = bCorrect;
	PressFeedbackTimer = GPressFeedbackSeconds;
	SetMarkerColor(Pads[PadIndex], bCorrect ? Config.SuccessColor : Config.FailColor);

	if (!bCorrect)
	{
		ScoreRound(false);
		OnPadPressed(PadIndex, false);

		UE_LOG(LogStory, Verbose, TEXT("Simon wrong pad %d at step %d; %d mistakes"), PadIndex, InputIndex, Mistakes);

		if (Mistakes > Config.AllowedMistakes)
		{
			FinishMinigame(false, GetProgress());
			return;
		}

		// Same sequence, shown again - a mistake costs an attempt, not the memorised pattern.
		Phase = EPhase::Showing;
		ShowIndex = 0;
		InputIndex = 0;
		PhaseTimer = GReplayLeadIn;
		LitPad = INDEX_NONE;
		return;
	}

	++InputIndex;
	OnPadPressed(PadIndex, true);

	if (InputIndex == Sequence.Num())
	{
		ScoreRound(true);

		UE_LOG(LogStory, Verbose, TEXT("Simon round cleared: %d/%d, sequence length %d"),
			RoundsCleared, Config.Rounds, Sequence.Num());

		if (RoundsCleared >= Config.Rounds)
		{
			// Repeating a sequence back has no partial quality, so a win is always a full score.
			FinishMinigame(true, 1.f);
			return;
		}

		Phase = EPhase::Settling;
		PhaseTimer = GSettleSeconds;
	}
}

void UStorySimonMinigame::SetPadLit(int32 PadIndex, bool bLit)
{
	if (!Pads.IsValidIndex(PadIndex) || !Pads[PadIndex])
	{
		return;
	}

	FLinearColor Tint = PadColor(PadIndex);
	if (!bLit)
	{
		Tint = Tint * GDarkFactor;
		// The multiply also scales alpha, which would fade the pad out instead of dimming it.
		Tint.A = 1.f;
	}

	SetMarkerColor(Pads[PadIndex], Tint);
}

FLinearColor UStorySimonMinigame::PadColor(int32 PadIndex) const
{
	if (PadColors.Num() == 0)
	{
		return Config.AccentColor;
	}

	return PadColors[FMath::Abs(PadIndex) % PadColors.Num()];
}

FText UStorySimonMinigame::GetDefaultPrompt() const
{
	return LOCTEXT("SimonPrompt", "Watch the sequence, then repeat it.");
}

void UStorySimonMinigame::NativeStopMinigame()
{
	// The base removes the pad widgets; these arrays only hold views onto them.
	Pads.Empty();
	PadCenters.Empty();
	PadSizes.Empty();
	Sequence.Empty();

	Phase = EPhase::Showing;
	ShowIndex = 0;
	InputIndex = 0;
	PhaseTimer = 0.f;
	LitPad = INDEX_NONE;
	PressedPad = INDEX_NONE;
	PressFeedbackTimer = 0.f;
	bPressedCorrect = false;
}

#undef LOCTEXT_NAMESPACE
