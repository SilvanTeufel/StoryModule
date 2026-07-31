// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#include "Minigames/StoryTimingBarMinigame.h"

#include "Components/Image.h"
#include "InputCoreTypes.h"
#include "Input/Events.h"
#include "Input/Reply.h"
#include "Layout/Geometry.h"
#include "StoryLog.h"

#define LOCTEXT_NAMESPACE "StoryTimingBar"

namespace
{
	/** Resting needle tint. Kept out of the config because it must read as "neutral", never as feedback. */
	const FLinearColor GNeedleIdleColor(0.97f, 0.97f, 1.f, 1.f);

	/** The bar itself is only a backdrop; it has to stay darker than every marker drawn on top of it. */
	const FLinearColor GBarBackdropColor(0.03f, 0.04f, 0.06f, 0.92f);

	/** Sweet spot is never wider than this fraction of the bar, or PlaceSweetSpot's range inverts. */
	constexpr float GMaxHalfWidth = 0.40f;

	/** Half-width doubles as a divisor when scoring, so it can never reach zero. */
	constexpr float GMinHalfWidth = 0.01f;

	/** Seconds the needle stays tinted after a strike. */
	constexpr float GFeedbackSeconds = 0.18f;
}

void UStoryTimingBarMinigame::NativeStartMinigame()
{
	// The header declares no constructor, so an unconfigured BP hands us an invalid FKey.
	if (!ConfirmKey.IsValid())
	{
		ConfirmKey = EKeys::SpaceBar;
	}

	// Mouse and key events only reach a widget that hit-tests, and NativeOnKeyDown needs focus.
	SetVisibility(ESlateVisibility::Visible);
	SetIsFocusable(true);
	SetKeyboardFocus();

	LayoutBar();

	BarBackground = AddMarker(TEXT("TimingBar_Backdrop"), FVector2D(BarWidth, BarHeight), GBarBackdropColor, 0);
	SetCanvasPosition(BarBackground, BarOrigin + FVector2D(BarWidth * 0.5f, 0.f));

	FLinearColor SweetTint = Config.AccentColor;
	SweetTint.A = 0.55f;
	SweetSpot = AddMarker(TEXT("TimingBar_SweetSpot"), FVector2D(64.f, FMath::Max(6.f, BarHeight - 10.f)), SweetTint, 1);

	FLinearColor CoreTint = Config.SuccessColor;
	CoreTint.A = 0.65f;
	PerfectCore = AddMarker(TEXT("TimingBar_PerfectCore"), FVector2D(20.f, FMath::Max(4.f, BarHeight - 22.f)), CoreTint, 2);

	Needle = AddMarker(TEXT("TimingBar_Needle"), FVector2D(6.f, BarHeight + 18.f), GNeedleIdleColor, 3);

	NeedleAlpha = 0.f;
	SweepDirection = 1.f;
	QualitySum = 0.f;
	FeedbackTimer = 0.f;
	bLastStrikeWasHit = false;

	// Sentinel: PlaceSweetSpot() treats an out-of-range centre as "never placed" and always rolls one.
	SweetSpotCenter = -1.f;
	PlaceSweetSpot();

	SetCanvasPosition(Needle, BarOrigin + FVector2D(NeedleAlpha * BarWidth, 0.f));

	UE_LOG(LogStory, Verbose, TEXT("TimingBar started: %d beats, difficulty %.2f, bar %.0fpx"),
		Config.Rounds, Config.Difficulty, BarWidth);
}

void UStoryTimingBarMinigame::LayoutBar()
{
	const FVector2D Area = GetPlayAreaSize();

	// 80px of side padding keeps the needle's overhang clear of the border; the floor stops a
	// pre-first-paint geometry of ~0 from collapsing the bar to nothing.
	BarWidth = FMath::Max(160.f, FMath::Min(720.f, Area.X - 80.f));
	BarOrigin = FVector2D((Area.X - BarWidth) * 0.5f, Area.Y * 0.5f);
}

void UStoryTimingBarMinigame::PlaceSweetSpot()
{
	SweetSpotHalfWidth = FMath::Clamp(ByDifficulty(EasyHalfWidth, HardHalfWidth), GMinHalfWidth, GMaxHalfWidth);

	// 0.06 of breathing room keeps the zone off the bar ends, where the needle lingers a whole
	// frame while it bounces and would make the last beat trivially easy.
	const float Margin = FMath::Min(SweetSpotHalfWidth + 0.06f, 0.49f);
	const bool bNeverPlaced = SweetSpotCenter < 0.f || SweetSpotCenter > 1.f;
	if (bRelocateSweetSpot || bNeverPlaced)
	{
		SweetSpotCenter = Rand.FRandRange(Margin, 1.f - Margin);
	}
	SweetSpotCenter = FMath::Clamp(SweetSpotCenter, Margin, 1.f - Margin);

	const FVector2D Center = BarOrigin + FVector2D(SweetSpotCenter * BarWidth, 0.f);

	const float SweetWidth = FMath::Max(4.f, 2.f * SweetSpotHalfWidth * BarWidth);
	SetCanvasSize(SweetSpot, FVector2D(SweetWidth, FMath::Max(6.f, BarHeight - 10.f)));
	SetCanvasPosition(SweetSpot, Center);

	const float CoreWidth = FMath::Max(3.f, 2.f * SweetSpotHalfWidth * PerfectFraction * BarWidth);
	SetCanvasSize(PerfectCore, FVector2D(CoreWidth, FMath::Max(4.f, BarHeight - 22.f)));
	SetCanvasPosition(PerfectCore, Center);
}

void UStoryTimingBarMinigame::NativeTickMinigame(float DeltaSeconds)
{
	const float Sweeps = FMath::Max(0.01f, ByDifficulty(EasySweepsPerSecond, HardSweepsPerSecond))
		* FMath::Max(0.05f, Config.SpeedScale);

	// A "sweep" is 0 -> 1 -> 0, so one sweep covers the bar twice; hence the factor of two.
	NeedleAlpha += SweepDirection * Sweeps * 2.f * DeltaSeconds;
	if (NeedleAlpha >= 1.f)
	{
		NeedleAlpha = 1.f;
		SweepDirection = -1.f;
	}
	else if (NeedleAlpha <= 0.f)
	{
		NeedleAlpha = 0.f;
		SweepDirection = 1.f;
	}

	SetCanvasPosition(Needle, BarOrigin + FVector2D(NeedleAlpha * BarWidth, 0.f));

	// Pulse the perfect core so the player can find it without reading the (identical) shape twice.
	if (PerfectCore)
	{
		FLinearColor Pulse = Config.SuccessColor;
		Pulse.A = 0.45f + 0.35f * Blink(1.8f);
		SetMarkerColor(PerfectCore, Pulse);
	}

	if (FeedbackTimer > 0.f)
	{
		FeedbackTimer -= DeltaSeconds;
		if (FeedbackTimer <= 0.f)
		{
			FeedbackTimer = 0.f;
			SetMarkerColor(Needle, GNeedleIdleColor);
		}
	}
}

void UStoryTimingBarMinigame::TryStrike()
{
	// A queued click can arrive in the same frame the game finished; never score twice.
	if (!bRunning || bResultReported)
	{
		return;
	}

	const float HalfWidth = FMath::Max(GMinHalfWidth, SweetSpotHalfWidth);
	const float Error = FMath::Abs(NeedleAlpha - SweetSpotCenter);
	const bool bHit = Error <= HalfWidth;
	const bool bPerfect = bHit && Error <= HalfWidth * PerfectFraction;

	if (bHit)
	{
		// Dead centre scores 1, the very edge scores 0, so the final score reflects precision.
		QualitySum += FMath::Clamp(1.f - Error / HalfWidth, 0.f, 1.f);
	}

	bLastStrikeWasHit = bHit;
	ScoreRound(bHit);
	OnBeatResolved(bHit, bPerfect, RoundsCleared);

	SetMarkerColor(Needle, bHit ? Config.SuccessColor : Config.FailColor);
	FeedbackTimer = GFeedbackSeconds;

	UE_LOG(LogStory, Verbose, TEXT("TimingBar strike: %s error %.3f (half %.3f), %d/%d cleared, %d mistakes"),
		bPerfect ? TEXT("perfect") : (bHit ? TEXT("hit") : TEXT("miss")),
		Error, HalfWidth, RoundsCleared, Config.Rounds, Mistakes);

	if (RoundsCleared >= Config.Rounds)
	{
		FinishMinigame(true, QualitySum / FMath::Max(1, Config.Rounds));
		return;
	}

	if (Mistakes > Config.AllowedMistakes)
	{
		FinishMinigame(false, GetProgress());
		return;
	}

	PlaceSweetSpot();
}

FReply UStoryTimingBarMinigame::NativeOnMouseButtonDown(const FGeometry& InGeometry, const FPointerEvent& InMouseEvent)
{
	TryStrike();

	// Always handled: the dialogue widget underneath advances the line on any click, and letting
	// this one bubble would skip the line the moment the player strikes.
	return FReply::Handled();
}

FReply UStoryTimingBarMinigame::NativeOnKeyDown(const FGeometry& InGeometry, const FKeyEvent& InKeyEvent)
{
	const FKey Key = InKeyEvent.GetKey();

	// Modifiers stay unhandled so Alt+F4, Ctrl+Shift+, and friends still reach the engine.
	if (Key.IsModifierKey())
	{
		return Super::NativeOnKeyDown(InGeometry, InKeyEvent);
	}

	if (Key == ConfirmKey)
	{
		TryStrike();
	}

	// Every other key is swallowed for the same reason as the mouse: the dialogue widget's
	// "any key advances" would otherwise pull the line out from under a running minigame.
	return FReply::Handled();
}

FText UStoryTimingBarMinigame::GetDefaultPrompt() const
{
	return LOCTEXT("TimingBarPrompt", "Stop the needle inside the marked zone.");
}

void UStoryTimingBarMinigame::NativeStopMinigame()
{
	// The base removes the widgets from the canvas; only the cached views have to be dropped so a
	// restart cannot address destroyed slots.
	BarBackground = nullptr;
	SweetSpot = nullptr;
	PerfectCore = nullptr;
	Needle = nullptr;

	FeedbackTimer = 0.f;
}

#undef LOCTEXT_NAMESPACE
