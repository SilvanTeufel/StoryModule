// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#include "Minigames/StoryReactionMinigame.h"

#include "Components/CanvasPanelSlot.h"
#include "Components/Image.h"
#include "Components/SlateWrapperTypes.h"
#include "Components/TextBlock.h"
#include "InputCoreTypes.h"
#include "Input/Events.h"
#include "Input/Reply.h"
#include "Layout/Geometry.h"
#include "Math/Color.h"
#include "Math/UnrealMathUtility.h"
#include "Math/Vector2D.h"
#include "Styling/SlateColor.h"

#include "StoryLog.h"

#define LOCTEXT_NAMESPACE "StoryReaction"

namespace StoryReaction
{
	/** Gap between the panel and the edge of the play area. */
	static constexpr float PanelInset = 26.f;

	/** Floors for a play area too small to inset twice. */
	static constexpr float MinPanelWidth = 140.f;
	static constexpr float MinPanelHeight = 90.f;

	/** Pause after a missed signal - long enough to read the panel before the next wait starts. */
	static constexpr float MissSettleSeconds = 0.6f;

	/** Shorter after a hit: the player already knows they got it, the latency is just a receipt. */
	static constexpr float HitSettleSeconds = 0.5f;

	/** The window doubles as the scoring span, so it can never collapse to zero. */
	static constexpr float MinWindowSeconds = 0.05f;

	/** Divisor guard for the quality ramp when PerfectSeconds is authored above the window. */
	static constexpr float MinQualitySpan = 0.01f;

	/** Dark, but not black - a black panel reads as a broken widget rather than an armed one. */
	static const FLinearColor IdlePanelColor(0.03f, 0.04f, 0.06f, 0.92f);
	static const FLinearColor ArmedPanelColor(0.07f, 0.09f, 0.13f, 0.92f);

	static const FLinearColor LabelColor(0.95f, 0.95f, 1.f, 1.f);

	/** One place decides the panel geometry; the start and the re-fit in the tick must agree. */
	static FVector2D PanelSizeFor(const FVector2D& Area)
	{
		return FVector2D(
			FMath::Max(MinPanelWidth, static_cast<float>(Area.X) - 2.f * PanelInset),
			FMath::Max(MinPanelHeight, static_cast<float>(Area.Y) - 2.f * PanelInset));
	}
}

void UStoryReactionMinigame::NativeStartMinigame()
{
	// The header declares no constructor, so an unconfigured BP hands us an invalid FKey.
	if (!ConfirmKey.IsValid())
	{
		ConfirmKey = EKeys::SpaceBar;
	}

	// Clicks only reach a widget that hit-tests, and NativeOnKeyDown needs the focus.
	SetVisibility(ESlateVisibility::Visible);
	SetIsFocusable(true);

	const FVector2D Area = GetPlayAreaSize();
	const FVector2D PanelSize = StoryReaction::PanelSizeFor(Area);

	Panel = AddMarker(TEXT("ReactionPanel"), PanelSize, StoryReaction::IdlePanelColor, 0);
	SetCanvasPosition(Panel, Area * 0.5f);

	PanelLabel = AddLabel(TEXT("ReactionLabel"), FText::GetEmpty(), StoryReaction::LabelColor, 34, 1);
	SetCanvasPosition(PanelLabel, Area * 0.5f);

	QualitySum = 0.f;

	// Floored because it is the span the per-round quality is normalised against, and because a
	// window of zero would close in the same frame it opened - unhittable at any frame rate.
	WindowSeconds = FMath::Max(StoryReaction::MinWindowSeconds, ByDifficulty(EasyWindowSeconds, HardWindowSeconds));

	if (!Panel)
	{
		UE_LOG(LogStory, Warning, TEXT("%s: reaction game could not build its panel; only the label will show."), *GetName());
	}

	ArmNextSignal();

	// Without focus the confirm key never arrives and the game is mouse-only.
	SetKeyboardFocus();

	UE_LOG(LogStory, Verbose, TEXT("Reaction started: %d signals, window %.2fs, perfect under %.2fs"),
		Config.Rounds, WindowSeconds, PerfectSeconds);
}

void UStoryReactionMinigame::ArmNextSignal()
{
	Phase = EPhase::Waiting;

	// A BP is free to author Min above Max. FRandRange on an inverted range returns a constant,
	// and a predictable wait is the one thing this game cannot survive - so swap instead.
	const float ShortestWait = FMath::Min(MinWaitSeconds, MaxWaitSeconds);
	const float LongestWait = FMath::Max(MinWaitSeconds, MaxWaitSeconds);
	PhaseTimer = static_cast<float>(Rand.FRandRange(ShortestWait, LongestWait));

	SetMarkerColor(Panel, StoryReaction::IdlePanelColor);

	if (PanelLabel)
	{
		PanelLabel->SetText(LOCTEXT("ReactionWait", "Wait..."));
		PanelLabel->SetColorAndOpacity(FSlateColor(StoryReaction::LabelColor));
	}
}

void UStoryReactionMinigame::NativeTickMinigame(float DeltaSeconds)
{
	const FVector2D Area = GetPlayAreaSize();
	const FVector2D PanelSize = StoryReaction::PanelSizeFor(Area);

	// The panel was sized against the fallback play area, because the canvas had no geometry yet
	// when the game started (see GetPlayAreaSize). Comparing against the slot rather than keeping a
	// "laid out yet" flag re-fits it on the first painted frame and again after any resize.
	if (UCanvasPanelSlot* PanelSlot = Panel ? Cast<UCanvasPanelSlot>(Panel->Slot) : nullptr)
	{
		if (!PanelSlot->GetSize().Equals(PanelSize, 1.0))
		{
			SetCanvasSize(Panel, PanelSize);
			SetCanvasPosition(Panel, Area * 0.5f);
			SetCanvasPosition(PanelLabel, Area * 0.5f);
		}
	}

	PhaseTimer -= DeltaSeconds;

	if (PhaseTimer > 0.f)
	{
		if (Phase == EPhase::Waiting)
		{
			// A perfectly static dark panel is indistinguishable from a stalled game; the slow
			// breath says the wait is deliberate and the signal is still coming.
			SetMarkerColor(Panel, FMath::Lerp(StoryReaction::IdlePanelColor, StoryReaction::ArmedPanelColor, Blink(0.7f)));
		}

		return;
	}

	switch (Phase)
	{
	case EPhase::Waiting:
		Phase = EPhase::Signalled;
		PhaseTimer = WindowSeconds;

		SetMarkerColor(Panel, Config.SuccessColor);
		if (PanelLabel)
		{
			PanelLabel->SetText(LOCTEXT("ReactionNow", "NOW"));
		}

		OnSignalShown();
		break;

	case EPhase::Signalled:
		// The window closed untouched. Scored exactly like an early strike: the character on the
		// other side of the conversation cannot tell "too slow" from "not at all".
		ScoreRound(false);
		OnReactionScored(false, -1.f);

		SetMarkerColor(Panel, Config.FailColor);
		if (PanelLabel)
		{
			PanelLabel->SetText(LOCTEXT("ReactionTooSlow", "Too slow"));
		}

		Phase = EPhase::Settling;
		PhaseTimer = StoryReaction::MissSettleSeconds;

		if (Mistakes > Config.AllowedMistakes)
		{
			// Tears down everything above - nothing may run after it.
			FinishMinigame(false, GetProgress());
			return;
		}
		break;

	case EPhase::Settling:
		if (RoundsCleared >= Config.Rounds)
		{
			// Averaged over the authored round count, not over the rounds actually answered, so a
			// run that squeaked through on mistakes cannot score as high as a clean one.
			FinishMinigame(true, QualitySum / FMath::Max(1, Config.Rounds));
			return;
		}

		ArmNextSignal();
		break;
	}
}

void UStoryReactionMinigame::Strike()
{
	// A queued click can arrive in the same frame the run finished; never score twice.
	if (!bRunning || bResultReported)
	{
		return;
	}

	switch (Phase)
	{
	case EPhase::Waiting:
	{
		// Jumped the gun. This is the only reason mashing does not solve the game.
		ScoreRound(false);
		OnReactionScored(false, -1.f);

		SetMarkerColor(Panel, Config.FailColor);
		if (PanelLabel)
		{
			PanelLabel->SetText(LOCTEXT("ReactionTooEarly", "Too early"));
		}

		Phase = EPhase::Settling;
		PhaseTimer = StoryReaction::MissSettleSeconds;

		UE_LOG(LogStory, Verbose, TEXT("Reaction strike: early, %d/%d cleared, %d mistakes"),
			RoundsCleared, Config.Rounds, Mistakes);

		if (Mistakes > Config.AllowedMistakes)
		{
			FinishMinigame(false, GetProgress());
			return;
		}
		break;
	}

	case EPhase::Signalled:
	{
		// PhaseTimer was set to the full window when the signal went up, so what is left of it is
		// exactly what the player did not use. Floored at zero because the last tick overshoots.
		const float Latency = FMath::Max(0.f, WindowSeconds - PhaseTimer);

		// Anything inside PerfectSeconds is a full mark; past it the score falls off linearly to
		// zero at the end of the window. The span is clamped because PerfectSeconds is authored
		// independently of the window, which the difficulty can push below it.
		const float Span = FMath::Max(StoryReaction::MinQualitySpan, WindowSeconds - PerfectSeconds);
		const float Quality = FMath::Clamp(1.f - (Latency - PerfectSeconds) / Span, 0.f, 1.f);

		QualitySum += Quality;

		ScoreRound(true);
		OnReactionScored(true, Latency);

		SetMarkerColor(Panel, Config.SuccessColor);
		if (PanelLabel)
		{
			PanelLabel->SetText(FText::Format(LOCTEXT("ReactionLatency", "{0} ms"), FMath::RoundToInt(Latency * 1000.f)));
		}

		Phase = EPhase::Settling;
		PhaseTimer = StoryReaction::HitSettleSeconds;

		UE_LOG(LogStory, Verbose, TEXT("Reaction strike: hit after %.0fms, quality %.2f, %d/%d cleared"),
			Latency * 1000.f, Quality, RoundsCleared, Config.Rounds);
		break;
	}

	case EPhase::Settling:
		// Swallowed on purpose: the round is resolved and the panel is showing its result. Letting
		// a strike during the pause count would roll a mash straight into the next signal.
		break;
	}
}

FReply UStoryReactionMinigame::NativeOnMouseButtonDown(const FGeometry& InGeometry, const FPointerEvent& InMouseEvent)
{
	Strike();

	// Always handled: the dialogue widget underneath advances the line on any click, and a player
	// reacting fast would otherwise skip the line they are reacting to.
	return FReply::Handled();
}

FReply UStoryReactionMinigame::NativeOnKeyDown(const FGeometry& InGeometry, const FKeyEvent& InKeyEvent)
{
	const FKey Key = InKeyEvent.GetKey();

	// Modifiers stay unhandled so Alt+F4, Alt+Enter and friends still reach the engine.
	if (Key.IsModifierKey())
	{
		return Super::NativeOnKeyDown(InGeometry, InKeyEvent);
	}

	if (Key == ConfirmKey)
	{
		Strike();
	}

	// Every other key is swallowed for the same reason as the mouse: "any key advances the line"
	// would pull the conversation out from under a running minigame.
	return FReply::Handled();
}

void UStoryReactionMinigame::NativeStopMinigame()
{
	// The base already removed the widgets from the canvas; drop the cached views so a restart
	// cannot write into slots that no longer exist.
	Panel = nullptr;
	PanelLabel = nullptr;

	Phase = EPhase::Waiting;
	PhaseTimer = 0.f;
	QualitySum = 0.f;
}

FText UStoryReactionMinigame::GetDefaultPrompt() const
{
	return LOCTEXT("ReactionPrompt", "Wait for the signal, then hit it. Going early counts against you.");
}

#undef LOCTEXT_NAMESPACE
