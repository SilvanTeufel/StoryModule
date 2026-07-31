// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#include "Minigames/StoryBalanceMinigame.h"

#include "Components/Image.h"
#include "Components/SlateWrapperTypes.h"
#include "Math/Color.h"
#include "Math/UnrealMathUtility.h"
#include "Math/Vector2D.h"
#include "StoryLog.h"

#define LOCTEXT_NAMESPACE "StoryBalance"

namespace
{
	/** The track is only a backdrop; it has to stay darker than everything drawn on top of it. */
	const FLinearColor StoryBalanceTrackColor(0.03f, 0.04f, 0.06f, 0.92f);

	/** The band is a zone, not a marker - it must never compete with the needle inside it. */
	constexpr float StoryBalanceBandAlpha = 0.28f;

	/** Band half-width doubles as the win condition's tolerance, so it can never reach zero. */
	constexpr float StoryBalanceMinBandHalfWidth = 0.02f;

	/** Needle geometry, in pixels. The overhang is what makes the position readable at a glance. */
	constexpr float StoryBalanceNeedleWidth = 8.f;
	constexpr float StoryBalanceNeedleOverhang = 20.f;

	/** Charge readout: a thin bar directly below the track, growing from its left edge. */
	constexpr float StoryBalanceChargeBarHeight = 6.f;
	constexpr float StoryBalanceChargeBarGap = 16.f;

	/** Velocity damping per second. Without it the drift integrates into an unrecoverable swing. */
	constexpr float StoryBalanceDamping = 3.f;

	/** Rate of the two detuned drift oscillators, in radians per second. */
	constexpr float StoryBalanceDriftRateA = 0.7f;
	constexpr float StoryBalanceDriftRateB = 1.3f;

	/** Each filled charge narrows the band and pushes harder. */
	constexpr float StoryBalanceBandTightenPerCharge = 0.88f;
	constexpr float StoryBalanceDriftRampPerCharge = 1.12f;
}

void UStoryBalanceMinigame::NativeStartMinigame()
{
	// The needle is driven by the cursor, which Slate only reports for a widget that is part of the
	// hit-testable tree.
	SetVisibility(ESlateVisibility::Visible);

	LayoutTrack();

	BandHalfWidth = FMath::Max(StoryBalanceMinBandHalfWidth, ByDifficulty(EasyBandHalfWidth, HardBandHalfWidth));

	// SpeedScale's ClampMin only constrains the property grid; a zero handed in from C++ or BP would
	// leave the needle perfectly still and the game would hold itself.
	DriftStrength = ByDifficulty(EasyDrift, HardDrift) * FMath::Max(0.1f, Config.SpeedScale);

	NeedleAlpha = 0.5f;
	BandCenter = 0.5f;
	NeedleVelocity = 0.f;
	Charge = 0.f;

	// Seeded from the run's stream: two unseeded runs never wander identically, and a seeded run
	// still replays exactly.
	DriftPhaseA = static_cast<float>(Rand.FRandRange(0.f, 2.f * UE_PI));
	DriftPhaseB = static_cast<float>(Rand.FRandRange(0.f, 2.f * UE_PI));

	Track = AddMarker(TEXT("Balance_Track"), FVector2D(TrackWidth, TrackHeight), StoryBalanceTrackColor, 0);
	SetCanvasPosition(Track, TrackOrigin + FVector2D(TrackWidth * 0.5f, 0.f));

	FLinearColor BandTint = Config.SuccessColor;
	BandTint.A = StoryBalanceBandAlpha;
	Band = AddMarker(TEXT("Balance_Band"),
		FVector2D(FMath::Max(4.f, 2.f * BandHalfWidth * TrackWidth), FMath::Max(6.f, TrackHeight - 10.f)),
		BandTint, 1);
	SetCanvasPosition(Band, TrackOrigin + FVector2D(BandCenter * TrackWidth, 0.f));

	// Starts at zero width; the tick grows it out of the left edge of the track.
	ChargeBar = AddMarker(TEXT("Balance_ChargeBar"), FVector2D(0.f, StoryBalanceChargeBarHeight), Config.AccentColor, 1);
	SetCanvasPosition(ChargeBar, TrackOrigin + FVector2D(0.f, TrackHeight * 0.5f + StoryBalanceChargeBarGap));

	Needle = AddMarker(TEXT("Balance_Needle"),
		FVector2D(StoryBalanceNeedleWidth, TrackHeight + StoryBalanceNeedleOverhang), Config.AccentColor, 2);
	SetCanvasPosition(Needle, TrackOrigin + FVector2D(NeedleAlpha * TrackWidth, 0.f));

	if (!Needle || !Band)
	{
		// The hold is a purely visual read: with either of these missing the player has no way of
		// telling where the needle is relative to the band.
		UE_LOG(LogStory, Warning, TEXT("%s: balance could not build its markers; the run will be unplayable."), *GetName());
	}

	UE_LOG(LogStory, Verbose, TEXT("Balance started: %d charges of %.2fs, band +/-%.3f, drift %.2f, track %.0fpx"),
		Config.Rounds, FMath::Max(0.05f, Config.HoldSeconds), BandHalfWidth, DriftStrength, TrackWidth);
}

void UStoryBalanceMinigame::LayoutTrack()
{
	const FVector2D Area = GetPlayAreaSize();
	const float AreaX = static_cast<float>(Area.X);
	const float AreaY = static_cast<float>(Area.Y);

	// 80px of side padding keeps the needle clear of the border. The floor matters twice over: the
	// track is the divisor that maps the cursor onto 0..1, so a pre-first-paint geometry must not be
	// able to collapse it.
	TrackWidth = FMath::Max(160.f, FMath::Min(640.f, AreaX - 80.f));
	TrackOrigin = FVector2D((AreaX - TrackWidth) * 0.5f, AreaY * 0.5f);
}

void UStoryBalanceMinigame::NativeTickMinigame(float DeltaSeconds)
{
	// GetPlayAreaSize() answers with a fallback until the canvas has been painted once, so the track
	// built at start can be the wrong width for a frame. Re-run the layout every tick but only push
	// the static bar when it actually moved - a panel resize takes the same path.
	const float PreviousWidth = TrackWidth;
	const FVector2D PreviousOrigin = TrackOrigin;
	LayoutTrack();
	if (!FMath::IsNearlyEqual(TrackWidth, PreviousWidth, 0.5f) || !TrackOrigin.Equals(PreviousOrigin, 0.5))
	{
		SetCanvasSize(Track, FVector2D(TrackWidth, TrackHeight));
		SetCanvasPosition(Track, TrackOrigin + FVector2D(TrackWidth * 0.5f, 0.f));
	}

	// Detuned on purpose, and detuned again by the golden ratio inside the second term: a single
	// sine is a rhythm the player learns in seconds, two that never line up read as a machine that
	// genuinely will not sit still.
	DriftPhaseA += StoryBalanceDriftRateA * DeltaSeconds;
	DriftPhaseB += StoryBalanceDriftRateB * DeltaSeconds;
	const float Drift = (FMath::Sin(DriftPhaseA) * 0.6f + FMath::Sin(DriftPhaseB * 1.618f) * 0.4f) * DriftStrength;

	// No cursor (no Slate application, a touch pointer) or no cached geometry yet: the needle keeps
	// drifting on its own rather than snapping to the left end of the track.
	float Control = 0.f;
	FVector2D MousePosition = FVector2D::ZeroVector;
	if (GetPlayAreaMousePosition(MousePosition))
	{
		// TrackWidth is floored in LayoutTrack, so it is safe as a divisor.
		const float MouseAlpha = FMath::Clamp(
			(static_cast<float>(MousePosition.X) - static_cast<float>(TrackOrigin.X)) / TrackWidth, 0.f, 1.f);

		// Pushing towards the cursor instead of following it is what gives the needle its weight -
		// the player steers a force, never the position itself.
		Control = (MouseAlpha - NeedleAlpha) * ControlAuthority;
	}

	NeedleVelocity += (Drift + Control) * DeltaSeconds;
	NeedleVelocity *= FMath::Clamp(1.f - StoryBalanceDamping * DeltaSeconds, 0.f, 1.f);

	NeedleAlpha += NeedleVelocity * DeltaSeconds;
	if (NeedleAlpha <= 0.f || NeedleAlpha >= 1.f)
	{
		// Kill the velocity at the ends. Left running it keeps integrating into the wall, and the
		// player then has to spend a second of counter-push before the needle even starts to move.
		NeedleAlpha = FMath::Clamp(NeedleAlpha, 0.f, 1.f);
		NeedleVelocity = 0.f;
	}

	// The band wanders too, so the answer is never "park at the middle". Clamped to keep it fully on
	// the track: a band hanging off an end could not be entered from that side at all.
	const float WanderLimit = FMath::Max(0.f, 0.5f - BandHalfWidth);
	const float Wander = FMath::Sin(DriftPhaseA * 0.55f) * 0.5f * FMath::Clamp(BandWander, 0.f, 1.f);
	BandCenter = FMath::Clamp(0.5f + Wander, 0.5f - WanderLimit, 0.5f + WanderLimit);

	// HoldSeconds is the charge's whole timescale, so it is a divisor on both the gain and the loss.
	const float HoldSeconds = FMath::Max(0.05f, Config.HoldSeconds);
	const bool bInsideBand = FMath::Abs(NeedleAlpha - BandCenter) <= BandHalfWidth;

	if (bInsideBand)
	{
		Charge += DeltaSeconds / HoldSeconds;
		SetMarkerColor(Needle, Config.SuccessColor);
	}
	else
	{
		const float ChargeBefore = Charge;
		Charge = FMath::Max(0.f, Charge - DeltaSeconds * ChargeDecayRate / HoldSeconds);
		SetMarkerColor(Needle, Config.AccentColor);

		// The transition is the latch. Charge can only leave zero by being inside the band again, so
		// comparing against this frame's own start value fires the mistake exactly once per drop
		// instead of every frame the needle spends outside an already empty charge.
		if (bDroppedChargeCountsAsMistake && ChargeBefore > 0.f && Charge <= 0.f)
		{
			ScoreRound(false);
			OnChargeDropped(Mistakes);

			UE_LOG(LogStory, Verbose, TEXT("Balance charge dropped: %d mistakes, %d allowed"),
				Mistakes, Config.AllowedMistakes);

			if (Mistakes > Config.AllowedMistakes)
			{
				// Everything below writes to widgets this call tears down - do not fall through.
				FinishMinigame(false, GetProgress());
				return;
			}
		}
	}

	if (Charge >= 1.f)
	{
		ScoreRound(true);
		OnChargeCompleted(RoundsCleared);
		Charge = 0.f;

		UE_LOG(LogStory, Verbose, TEXT("Balance charge %d/%d filled; band +/-%.3f, drift %.2f"),
			RoundsCleared, Config.Rounds, BandHalfWidth, DriftStrength);

		if (RoundsCleared >= Config.Rounds)
		{
			// A hold is either kept or it is not, so a win is always a full score.
			FinishMinigame(true, 1.f);
			return;
		}

		BandHalfWidth = FMath::Max(StoryBalanceMinBandHalfWidth, BandHalfWidth * StoryBalanceBandTightenPerCharge);
		DriftStrength *= StoryBalanceDriftRampPerCharge;
	}

	const float BandPixelWidth = FMath::Max(4.f, 2.f * BandHalfWidth * TrackWidth);
	SetCanvasSize(Band, FVector2D(BandPixelWidth, FMath::Max(6.f, TrackHeight - 10.f)));
	SetCanvasPosition(Band, TrackOrigin + FVector2D(BandCenter * TrackWidth, 0.f));

	SetCanvasPosition(Needle, TrackOrigin + FVector2D(NeedleAlpha * TrackWidth, 0.f));

	// Canvas slots built by AddMarker are centre-aligned, so a bar that has to grow out of the left
	// end of the track is re-centred on its own half width every frame.
	const float ChargePixelWidth = FMath::Clamp(Charge, 0.f, 1.f) * TrackWidth;
	SetCanvasSize(ChargeBar, FVector2D(ChargePixelWidth, StoryBalanceChargeBarHeight));
	SetCanvasPosition(ChargeBar, TrackOrigin
		+ FVector2D(ChargePixelWidth * 0.5f, TrackHeight * 0.5f + StoryBalanceChargeBarGap));
}

FText UStoryBalanceMinigame::GetDefaultPrompt() const
{
	return LOCTEXT("BalancePrompt", "Keep the needle inside the band until the charge fills.");
}

void UStoryBalanceMinigame::NativeStopMinigame()
{
	// The base detaches the widgets; drop the references so a late tick cannot write to a canvas
	// slot that no longer exists.
	Track = nullptr;
	Band = nullptr;
	Needle = nullptr;
	ChargeBar = nullptr;

	NeedleVelocity = 0.f;
	Charge = 0.f;
}

#undef LOCTEXT_NAMESPACE
