// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#include "Minigames/StoryLockRingMinigame.h"

#include "Components/Image.h"
#include "Components/SlateWrapperTypes.h"
#include "InputCoreTypes.h"
#include "Input/Events.h"
#include "Input/Reply.h"
#include "Layout/Geometry.h"
#include "Math/Color.h"
#include "Math/Rotator.h"
#include "Math/UnrealMathUtility.h"
#include "Styling/SlateBrush.h"
#include "Styling/SlateColor.h"
#include "StoryLog.h"

namespace
{
	/** Radial thickness of the notch and the pointer, in pixels. */
	constexpr float StoryLockRingMarkThickness = 14.f;

	/** Default tangential length of a mark before the notch is widened to match its arc. */
	constexpr float StoryLockRingMarkLength = 46.f;

	constexpr float StoryLockRingPipSize = 12.f;

	/** How far outside the ring the "tumbler set" pips sit, and how far apart they are. */
	constexpr float StoryLockRingPipOffset = 26.f;
	constexpr float StoryLockRingPipSpacingDegrees = 18.f;

	/** Feedback tint hold after a strike. Short - the pointer is still moving underneath it. */
	constexpr float StoryLockRingFeedbackSeconds = 0.2f;

	const FLinearColor StoryLockRingDialColor(0.03f, 0.04f, 0.06f, 0.85f);
	const FLinearColor StoryLockRingPointerColor(0.95f, 0.95f, 1.f, 1.f);

	/**
	 * The base AddMarker builds a small-radius rounded box, which reads as a rectangle. The dial
	 * plate and the pips want to be discs, so their brush is rebuilt with a half-height radius.
	 */
	void MakeRoundBrush(UImage* Image, const FLinearColor& Color, const FVector2D& Size)
	{
		if (!Image)
		{
			return;
		}

		FSlateBrush Brush;
		Brush.DrawAs = ESlateBrushDrawType::RoundedBox;
		Brush.OutlineSettings.RoundingType = ESlateBrushRoundingType::HalfHeightRadius;
		Brush.TintColor = FSlateColor(Color);
		Brush.ImageSize = Size;
		Image->SetBrush(Brush);
	}
}

void UStoryLockRingMinigame::NativeStartMinigame()
{
	// Clicks land on this widget and the confirm key needs focus, so it must be hit testable.
	SetVisibility(ESlateVisibility::Visible);
	SetIsFocusable(true);

	if (!ConfirmKey.IsValid())
	{
		ConfirmKey = EKeys::SpaceBar;
	}

	DialBackground = nullptr;
	NotchMark = nullptr;
	PointerMark = nullptr;
	TumblerPips.Empty();

	FeedbackTimer = 0.f;
	bLastStrikeWasHit = false;
	QualitySum = 0.f;
	PointerAngle = 0.f;
	Direction = 1.f;

	// Used as a divisor when the hit quality is normalised, so it can never reach zero.
	NotchHalfAngle = FMath::Max(1.f, ByDifficulty(EasyNotchHalfAngle, HardNotchHalfAngle));
	// Clamped like the other four games: the ClampMin meta on SpeedScale only constrains the
	// property grid, and a zero from C++/BP would freeze the pointer where no strike can land.
	AngularSpeed = ByDifficulty(EasyDegreesPerSecond, HardDegreesPerSecond) * FMath::Max(0.1f, Config.SpeedScale);

	LayoutRing();

	DialBackground = AddMarker(TEXT("LockRingDial"), FVector2D(DialRadius * 2.f, DialRadius * 2.f),
		StoryLockRingDialColor, 0);
	if (DialBackground)
	{
		MakeRoundBrush(DialBackground, StoryLockRingDialColor, FVector2D(DialRadius * 2.f, DialRadius * 2.f));
		SetCanvasPosition(DialBackground, DialCenter);
	}

	NotchMark = AddRadialMark(TEXT("LockRingNotch"), NotchAngle, DialRadius,
		FVector2D(StoryLockRingMarkThickness, StoryLockRingMarkLength), Config.AccentColor, 1);

	PointerMark = AddRadialMark(TEXT("LockRingPointer"), PointerAngle, DialRadius,
		FVector2D(StoryLockRingMarkThickness, StoryLockRingMarkLength), StoryLockRingPointerColor, 2);

	PlaceNotch();

	// Without focus the confirm key never reaches NativeOnKeyDown and the game is mouse-only.
	SetKeyboardFocus();

	UE_LOG(LogStory, Verbose, TEXT("LockRing started: %d tumblers, %.1f deg/s, notch +/-%.1f deg."),
		Config.Rounds, AngularSpeed, NotchHalfAngle);
}

void UStoryLockRingMinigame::LayoutRing()
{
	const FVector2D Area = GetPlayAreaSize();

	DialCenter = Area * 0.5f;
	DialRadius = FMath::Max(60.f, FMath::Min(Area.X, Area.Y) * 0.36f);
}

UImage* UStoryLockRingMinigame::AddRadialMark(FName MarkName, float AngleDegrees, float Radius,
	const FVector2D& Size, const FLinearColor& Color, int32 ZOrder)
{
	UImage* Mark = AddMarker(MarkName, Size, Color, ZOrder);
	PositionRadial(Mark, AngleDegrees, Radius);
	return Mark;
}

void UStoryLockRingMinigame::PositionRadial(UImage* Mark, float AngleDegrees, float Radius)
{
	if (!Mark)
	{
		return;
	}

	const float Radians = FMath::DegreesToRadians(AngleDegrees);

	// Y is negated because screen space grows downward: without it 90 degrees would read as
	// "down" and the dial would run backwards from what the pointer angle says.
	const FVector2D Position = DialCenter
		+ FVector2D(FMath::Cos(Radians) * Radius, -FMath::Sin(Radians) * Radius);

	SetCanvasPosition(Mark, Position);

	// Same reason, inverted: Slate rotates clockwise for positive angles, so -Angle keeps the
	// mark's local X axis pointing straight out of the dial.
	Mark->SetRenderTransformAngle(-AngleDegrees);
}

void UStoryLockRingMinigame::PlaceNotch()
{
	const float MinimumSeparation = NotchHalfAngle + 25.f;

	float Candidate = Rand.FRandRange(0.f, 360.f);
	bool bFarEnough = false;

	// A notch that spawns under the pointer would be a free tumbler, so keep rolling. The loop
	// is bounded because a huge notch on a slow dial can make the constraint unsatisfiable.
	for (int32 Attempt = 0; Attempt < 24; ++Attempt)
	{
		Candidate = Rand.FRandRange(0.f, 360.f);
		if (FMath::Abs(FMath::FindDeltaAngleDegrees(PointerAngle, Candidate)) >= MinimumSeparation)
		{
			bFarEnough = true;
			break;
		}
	}

	// Fallback for the unsatisfiable case: the far side of the dial is always the best we can do.
	NotchAngle = bFarEnough ? Candidate : FRotator::ClampAxis(PointerAngle + 180.f);

	PositionRadial(NotchMark, NotchAngle, DialRadius);

	if (NotchMark)
	{
		// The tangential extent is what the player reads as the hit window, so it tracks the arc
		// the tolerance actually covers. The radial thickness stays fixed.
		const float ArcWidth = FMath::Clamp(2.f * NotchHalfAngle * PI / 180.f * DialRadius, 12.f, 240.f);
		SetCanvasSize(NotchMark, FVector2D(StoryLockRingMarkThickness, ArcWidth));
	}
}

void UStoryLockRingMinigame::NativeTickMinigame(float DeltaSeconds)
{
	PointerAngle = FRotator::ClampAxis(PointerAngle + Direction * AngularSpeed * DeltaSeconds);
	PositionRadial(PointerMark, PointerAngle, DialRadius);

	if (NotchMark)
	{
		// Pulsing the target is the only cue that the notch is the thing to aim at.
		FLinearColor Pulsed = Config.AccentColor * FMath::Lerp(0.5f, 1.f, Blink(2.4f));
		Pulsed.A = Config.AccentColor.A;
		SetMarkerColor(NotchMark, Pulsed);
	}

	if (FeedbackTimer > 0.f)
	{
		FeedbackTimer -= DeltaSeconds;
		if (FeedbackTimer <= 0.f)
		{
			FeedbackTimer = 0.f;
			if (PointerMark)
			{
				SetMarkerColor(PointerMark, StoryLockRingPointerColor);
			}
		}
	}
}

void UStoryLockRingMinigame::TryStrike()
{
	if (!IsRunning())
	{
		return;
	}

	const float Error = FMath::Abs(FMath::FindDeltaAngleDegrees(PointerAngle, NotchAngle));
	const bool bHit = Error <= NotchHalfAngle;

	// Painted before the result is reported: a finish can tear this widget down synchronously.
	bLastStrikeWasHit = bHit;
	if (PointerMark)
	{
		SetMarkerColor(PointerMark, bHit ? Config.SuccessColor : Config.FailColor);
	}
	FeedbackTimer = StoryLockRingFeedbackSeconds;

	if (bHit)
	{
		QualitySum += 1.f - Error / NotchHalfAngle;
		ScoreRound(true);
		OnTumblerResolved(true, RoundsCleared);

		// One pip per tumbler, fanned across the top of the dial so progress is visible.
		const int32 PipIndex = FMath::Max(0, RoundsCleared - 1);
		const float PipAngle = 90.f
			+ ((Config.Rounds - 1) * 0.5f - PipIndex) * StoryLockRingPipSpacingDegrees;

		UImage* Pip = AddRadialMark(FName(*FString::Printf(TEXT("LockRingPip_%d"), PipIndex)),
			PipAngle, DialRadius + StoryLockRingPipOffset,
			FVector2D(StoryLockRingPipSize, StoryLockRingPipSize), Config.SuccessColor, 3);
		if (Pip)
		{
			MakeRoundBrush(Pip, Config.SuccessColor, FVector2D(StoryLockRingPipSize, StoryLockRingPipSize));
			TumblerPips.Add(Pip);
		}

		AngularSpeed *= SpeedRampPerTumbler;
		if (Rand.FRand() < ReverseChance)
		{
			Direction = -Direction;
		}

		if (RoundsCleared >= Config.Rounds)
		{
			FinishMinigame(true, QualitySum / FMath::Max(1, Config.Rounds));
		}
		else
		{
			PlaceNotch();
		}
	}
	else
	{
		ScoreRound(false);
		OnTumblerResolved(false, RoundsCleared);

		if (Mistakes > Config.AllowedMistakes)
		{
			FinishMinigame(false, GetProgress());
		}
	}
}

FReply UStoryLockRingMinigame::NativeOnMouseButtonDown(const FGeometry& InGeometry, const FPointerEvent& InMouseEvent)
{
	if (InMouseEvent.GetEffectingButton() == EKeys::LeftMouseButton)
	{
		TryStrike();
	}

	// Everything is swallowed, otherwise the click also advances the dialogue line behind us.
	return FReply::Handled();
}

FReply UStoryLockRingMinigame::NativeOnKeyDown(const FGeometry& InGeometry, const FKeyEvent& InKeyEvent)
{
	const FKey Key = InKeyEvent.GetKey();

	// Modifiers stay unhandled so Alt+F4, Alt+Enter and friends keep working while a game runs.
	if (Key.IsModifierKey())
	{
		return FReply::Unhandled();
	}

	if (Key == ConfirmKey)
	{
		TryStrike();
	}

	return FReply::Handled();
}

void UStoryLockRingMinigame::NativeStopMinigame()
{
	// The widgets are destroyed by the base ClearPlayArea; drop our references so a late tick
	// cannot write to a canvas slot that no longer exists.
	DialBackground = nullptr;
	NotchMark = nullptr;
	PointerMark = nullptr;
	TumblerPips.Empty();

	FeedbackTimer = 0.f;
	bLastStrikeWasHit = false;
}

FText UStoryLockRingMinigame::GetDefaultPrompt() const
{
	return NSLOCTEXT("StoryLockRingMinigame", "LockRingPrompt", "Stop the pointer on the notch.");
}
