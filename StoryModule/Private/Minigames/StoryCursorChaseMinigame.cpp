// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#include "Minigames/StoryCursorChaseMinigame.h"

#include "Components/Image.h"

#include "StoryLog.h"

#define LOCTEXT_NAMESPACE "StoryCursorChase"

namespace StoryCursorChase
{
	/** Half the follower's edge length; keeps the marker fully on the field when it is clamped. */
	static constexpr float FollowerHalfSize = 14.f;

	/** Gap between the target's edge and the edge of the play area. */
	static constexpr float TargetEdgePadding = 24.f;

	/** A new target has to be at least this many radii away from the marker. */
	static constexpr float MinSeparationInRadii = 1.6f;

	/** Every cleared target shrinks the next one by this factor, down to MinTargetRadius. */
	static constexpr float RadiusShrinkPerRound = 0.92f;
	static constexpr float MinTargetRadius = 18.f;

	/** How long one drift impulse lasts before a new direction is rolled. */
	static constexpr float DriftReseedSeconds = 1.1f;

	/** Attempts at finding a target position that is far enough from the marker. */
	static constexpr int32 PlacementAttempts = 12;
}

void UStoryCursorChaseMinigame::NativeStartMinigame()
{
	TargetRadius = ByDifficulty(EasyTargetRadius, HardTargetRadius);
	HoldProgress = 0.f;
	DriftVelocity = FVector2D::ZeroVector;
	DriftReseedTimer = 0.f;
	bFollowerInitialised = false;

	// The real cursor position is not knowable until the canvas has been painted once, so the
	// marker starts in the middle instead of flashing in the top-left corner for a frame.
	const FVector2D Area = GetPlayAreaSize();
	FollowerPosition = Area * 0.5f;

	// Drawn under the target: a disc that grows out of nothing as the hold completes.
	FLinearColor HoldTint = Config.SuccessColor;
	HoldTint.A *= 0.3f;
	HoldIndicator = AddMarker(TEXT("HoldIndicator"), FVector2D::ZeroVector, HoldTint, 0);

	// Square, so the brush's HalfHeightRadius rounding reads as a circle.
	TargetMarker = AddMarker(TEXT("TargetMarker"), FVector2D(TargetRadius * 2.f, TargetRadius * 2.f), Config.AccentColor, 1);

	FollowerMarker = AddMarker(TEXT("FollowerMarker"), FVector2D(28.f, 28.f), Config.AccentColor, 2);
	SetCanvasPosition(FollowerMarker, FollowerPosition);

	if (!FollowerMarker || !TargetMarker)
	{
		UE_LOG(LogStory, Warning, TEXT("%s: cursor chase could not build its markers, the run will be unplayable."), *GetName());
	}

	PlaceNewTarget();
}

void UStoryCursorChaseMinigame::NativeTickMinigame(float DeltaSeconds)
{
	FVector2D MousePosition;
	if (!GetPlayAreaMousePosition(MousePosition))
	{
		// No cached geometry yet (first frames) or no Slate cursor. Nothing sensible to
		// integrate against, so sit the frame out rather than snapping to the origin.
		return;
	}

	// FVector2D is double-precision in UE5; everything tuned here is float, so the field size is
	// narrowed once instead of mixing the two in every FMath::Clamp call.
	const FVector2D AreaSize = GetPlayAreaSize();
	const float AreaX = static_cast<float>(AreaSize.X);
	const float AreaY = static_cast<float>(AreaSize.Y);

	const float SpeedScale = FMath::Max(0.1f, Config.SpeedScale);

	if (!bFollowerInitialised)
	{
		// First usable frame: adopt the cursor so the marker does not lunge across the field.
		FollowerPosition = MousePosition;
		bFollowerInitialised = true;

		// The opening target was rolled before the canvas had geometry, so it sits inside the
		// fallback play area and not the real one. On any field narrower than the fallback that
		// leaves it outside the bounds the marker is clamped to below - unreachable for the whole
		// run, which could then only end on the timeout. Re-roll it against the real field; that
		// also covers the case where it happened to land under the marker for a free capture.
		PlaceNewTarget();
	}
	else
	{
		if (MaxDriftSpeed > 0.f)
		{
			DriftReseedTimer -= DeltaSeconds;
			if (DriftReseedTimer <= 0.f)
			{
				DriftReseedTimer = StoryCursorChase::DriftReseedSeconds;

				// FRandomStream::FRandRange works in FVector::FReal (double), narrow it explicitly.
				const float DriftAngle = static_cast<float>(Rand.FRandRange(0.f, 2.f * UE_PI));
				const float DriftSpeed = MaxDriftSpeed * FMath::Clamp(Config.Difficulty, 0.f, 1.f) * SpeedScale;
				DriftVelocity = FVector2D(FMath::Cos(DriftAngle), FMath::Sin(DriftAngle)) * DriftSpeed;
			}

			// Drift is applied before the chase so the follow term fights it every frame - that
			// is what stops the player from simply parking the cursor and waiting.
			FollowerPosition += DriftVelocity * DeltaSeconds;
		}

		const float FollowSpeed = ByDifficulty(EasyFollowSpeed, HardFollowSpeed) * SpeedScale;
		FollowerPosition = FMath::Vector2DInterpTo(FollowerPosition, MousePosition, DeltaSeconds, FollowSpeed);
	}

	// Drift can push the marker off the field; the target is always placed well inside it, so
	// clamping never makes a capture impossible.
	const float MaxX = FMath::Max(StoryCursorChase::FollowerHalfSize, AreaX - StoryCursorChase::FollowerHalfSize);
	const float MaxY = FMath::Max(StoryCursorChase::FollowerHalfSize, AreaY - StoryCursorChase::FollowerHalfSize);
	FollowerPosition.X = FMath::Clamp(static_cast<float>(FollowerPosition.X), StoryCursorChase::FollowerHalfSize, MaxX);
	FollowerPosition.Y = FMath::Clamp(static_cast<float>(FollowerPosition.Y), StoryCursorChase::FollowerHalfSize, MaxY);

	const float CaptureRadius = TargetRadius * FMath::Max(0.05f, CaptureRadiusScale);
	const bool bInsideTarget = FVector2D::DistSquared(FollowerPosition, TargetPosition) <= FMath::Square(CaptureRadius);

	const float HoldTime = FMath::Max(0.05f, Config.HoldSeconds);
	if (bInsideTarget)
	{
		HoldProgress += DeltaSeconds;
	}
	else
	{
		// Decay rather than reset: brushing the edge of the target should cost progress, not
		// the whole attempt.
		HoldProgress = FMath::Max(0.f, HoldProgress - DeltaSeconds * HoldDecayRate);
	}

	const float HoldFraction = FMath::Clamp(HoldProgress / HoldTime, 0.f, 1.f);

	// Being inside is worth an immediate colour step even at zero hold, otherwise the player
	// cannot tell a near miss from a hit while the marker is still lagging.
	const float InsideTint = bInsideTarget ? FMath::Max(0.35f, HoldFraction) : HoldFraction;

	SetCanvasPosition(FollowerMarker, FollowerPosition);
	SetMarkerColor(FollowerMarker, FMath::Lerp(Config.AccentColor, Config.SuccessColor, InsideTint));

	FLinearColor TargetTint = FMath::Lerp(Config.AccentColor, Config.SuccessColor, bInsideTarget ? InsideTint : HoldFraction * 0.5f);
	TargetTint.A = Config.AccentColor.A * FMath::Lerp(0.35f, 1.f, Blink(TargetBlinkHz));
	SetMarkerColor(TargetMarker, TargetTint);

	const float IndicatorDiameter = TargetRadius * 2.f * HoldFraction;
	SetCanvasSize(HoldIndicator, FVector2D(IndicatorDiameter, IndicatorDiameter));

	if (HoldProgress >= HoldTime)
	{
		ScoreRound(true);
		OnTargetCaptured(RoundsCleared);

		if (RoundsCleared >= Config.Rounds)
		{
			// Everything this function touches is torn down in here - do not fall through.
			FinishMinigame(true, 1.f);
			return;
		}

		PlaceNewTarget();
	}
}

void UStoryCursorChaseMinigame::NativeStopMinigame()
{
	// The base class already detached and forgot the widgets; just drop the raw references so a
	// restart cannot address the old ones.
	FollowerMarker = nullptr;
	TargetMarker = nullptr;
	HoldIndicator = nullptr;
}

FText UStoryCursorChaseMinigame::GetDefaultPrompt() const
{
	return LOCTEXT("CursorChasePrompt", "Guide the marker onto the blinking target and hold it there.");
}

void UStoryCursorChaseMinigame::PlaceNewTarget()
{
	const FVector2D AreaSize = GetPlayAreaSize();
	const float AreaX = static_cast<float>(AreaSize.X);
	const float AreaY = static_cast<float>(AreaSize.Y);

	// Recomputed from the base radius instead of shrinking in place, so the ramp is identical
	// whether the run is replayed from a seed or resumed after a restart.
	const float BaseRadius = ByDifficulty(EasyTargetRadius, HardTargetRadius);
	TargetRadius = FMath::Max(StoryCursorChase::MinTargetRadius,
		BaseRadius * FMath::Pow(StoryCursorChase::RadiusShrinkPerRound, static_cast<float>(RoundsCleared)));

	// Keep the whole target on screen. On a field too small for the margin both bounds collapse
	// to the centre, which is still a legal (if boring) placement.
	const float Margin = TargetRadius + StoryCursorChase::TargetEdgePadding;
	const float MinX = FMath::Min(Margin, AreaX * 0.5f);
	const float MaxX = FMath::Max(AreaX - Margin, AreaX * 0.5f);
	const float MinY = FMath::Min(Margin, AreaY * 0.5f);
	const float MaxY = FMath::Max(AreaY - Margin, AreaY * 0.5f);

	const float MinSeparationSq = FMath::Square(TargetRadius * StoryCursorChase::MinSeparationInRadii);

	FVector2D Chosen(AreaX * 0.5f, AreaY * 0.5f);
	double BestDistanceSq = -1.0;

	for (int32 Attempt = 0; Attempt < StoryCursorChase::PlacementAttempts; ++Attempt)
	{
		const FVector2D Candidate(Rand.FRandRange(MinX, MaxX), Rand.FRandRange(MinY, MaxY));
		const double DistanceSq = FVector2D::DistSquared(Candidate, FollowerPosition);

		if (DistanceSq > BestDistanceSq)
		{
			BestDistanceSq = DistanceSq;
			Chosen = Candidate;
		}

		if (DistanceSq >= MinSeparationSq)
		{
			break;
		}
		// Otherwise keep rolling; on a cramped field we settle for the furthest candidate seen.
	}

	TargetPosition = Chosen;
	HoldProgress = 0.f;

	SetCanvasPosition(TargetMarker, TargetPosition);
	SetCanvasSize(TargetMarker, FVector2D(TargetRadius * 2.f, TargetRadius * 2.f));
	SetMarkerColor(TargetMarker, Config.AccentColor);

	SetCanvasPosition(HoldIndicator, TargetPosition);
	SetCanvasSize(HoldIndicator, FVector2D::ZeroVector);
}

#undef LOCTEXT_NAMESPACE
