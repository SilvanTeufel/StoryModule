// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#include "Minigames/StoryPathTraceMinigame.h"

#include "Components/Image.h"
#include "Math/Color.h"
#include "Math/NumericLimits.h"
#include "Math/UnrealMathUtility.h"
#include "Math/Vector2D.h"

#include "StoryLog.h"

#define LOCTEXT_NAMESPACE "StoryPathTrace"

namespace StoryPathTrace
{
	/** Gap between the corridor's ends and the left/right edge of the play area. */
	static constexpr float EdgeMargin = 60.f;

	/** The header clamps the authored half-widths to this, and the per-round shrink has to respect
	 *  the same floor - a corridor thinner than the cursor marker cannot be walked at all. */
	static constexpr float MinHalfWidth = 6.f;

	/** Every cleared corridor narrows the next one by this factor, down to MinHalfWidth. */
	static constexpr float HalfWidthShrinkPerRound = 0.9f;

	/** The walls are a backdrop; the cursor and the end markers have to stay readable on top. */
	static constexpr float CorridorAlpha = 0.22f;

	/** How much of the vertical swing the first and last point keep. */
	static constexpr float EndPull = 0.35f;

	/** Vertical breathing room between the outer wall and the panel edge. */
	static constexpr float WallEdgePadding = 8.f;

	static constexpr float CursorSize = 12.f;

	/** How long the walls stay red after a stray. */
	static constexpr float FeedbackSeconds = 0.25f;

	/** End marker edge length as a multiple of the corridor half-width. */
	static constexpr float EndMarkerScale = 1.7f;
	static constexpr float MinEndMarkerSize = 18.f;

	/** Neutral cursor tint - it must never read as feedback while the run has not started. */
	static const FLinearColor CursorIdleColor(0.97f, 0.97f, 1.f, 1.f);

	/** A field narrower than two margins would put the corridor's end left of its start, so the
	 *  margin gives way before the ordering does. */
	static float MarginFor(float AreaX)
	{
		return FMath::Min(EdgeMargin, AreaX * 0.3f);
	}

	static float EndXFor(float AreaX)
	{
		const float Margin = MarginFor(AreaX);
		return FMath::Max(Margin + 1.f, AreaX - Margin);
	}

	/**
	 * True while the cached points still describe the field we are drawing into. Derived from the
	 * geometry instead of a "laid out yet" flag so a corridor built against the fallback play area
	 * and one built against a real area of the same size are correctly treated as identical.
	 */
	static bool MatchesArea(const TArray<FVector2D>& Points, const FVector2D& Area)
	{
		if (Points.Num() < 2)
		{
			return false;
		}

		if (!FMath::IsNearlyEqual(static_cast<float>(Points.Last().X), EndXFor(static_cast<float>(Area.X)), 1.f))
		{
			return false;
		}

		// A shorter field than the one the wave was rolled against pushes the bends off the panel.
		for (const FVector2D& Point : Points)
		{
			if (Point.Y < 0.0 || Point.Y > Area.Y)
			{
				return false;
			}
		}

		return true;
	}

	static FLinearColor WallTint(const FLinearColor& Accent)
	{
		FLinearColor Tint = Accent;
		Tint.A *= CorridorAlpha;
		return Tint;
	}
}

void UStoryPathTraceMinigame::NativeStartMinigame()
{
	PathPoints.Reset();
	PathSegments.Reset();

	Checkpoint = 0;
	bEngaged = false;
	StrayTimer = 0.f;
	FeedbackTimer = 0.f;

	// Built before the corridor because BuildCorridor() is what places and sizes them - it runs
	// again for every cleared corridor and must not construct a second set of markers each time.
	StartMarker = AddMarker(TEXT("PathTraceStart"), FVector2D(24.f, 24.f), Config.SuccessColor, 2);
	EndMarker = AddMarker(TEXT("PathTraceEnd"), FVector2D(24.f, 24.f), Config.AccentColor, 2);

	// No lag and no smoothing: this game is the precision counterpart to CursorChase, so the
	// marker is nothing but a readable stand-in for the hardware cursor.
	CursorMarker = AddMarker(TEXT("PathTraceCursor"), FVector2D(StoryPathTrace::CursorSize, StoryPathTrace::CursorSize),
		StoryPathTrace::CursorIdleColor, 3);

	BuildCorridor();

	if (!CursorMarker || PathSegments.Num() == 0)
	{
		UE_LOG(LogStory, Warning, TEXT("%s: path trace could not build its corridor, the run will be unplayable."), *GetName());
	}

	UE_LOG(LogStory, Verbose, TEXT("PathTrace started: %d corridors, %d segments, half-width %.1fpx"),
		Config.Rounds, FMath::Max(0, PathPoints.Num() - 1), HalfWidth);
}

void UStoryPathTraceMinigame::BuildCorridor()
{
	const FVector2D Area = GetPlayAreaSize();
	const float AreaX = static_cast<float>(Area.X);
	const float AreaY = static_cast<float>(Area.Y);

	// Recomputed from the base value every time instead of shrinking HalfWidth in place: a corridor
	// rebuilt because the geometry turned out different is then exactly as wide as the one it
	// replaces, and a seeded replay produces the same ramp as the original run.
	const float BaseHalfWidth = ByDifficulty(EasyHalfWidth, HardHalfWidth);
	HalfWidth = FMath::Max(StoryPathTrace::MinHalfWidth,
		BaseHalfWidth * FMath::Pow(StoryPathTrace::HalfWidthShrinkPerRound, static_cast<float>(RoundsCleared)));

	// Floored at one segment: a corridor of zero segments has no direction to walk, and the
	// projection in DistanceToPath needs a segment to project onto.
	const int32 SegmentCount = FMath::Max(1, FMath::RoundToInt(
		ByDifficulty(static_cast<float>(EasySegments), static_cast<float>(HardSegments))));
	const int32 PointCount = SegmentCount + 1;

	const float StartX = StoryPathTrace::MarginFor(AreaX);
	const float EndX = StoryPathTrace::EndXFor(AreaX);
	const float StepX = (EndX - StartX) / static_cast<float>(SegmentCount);

	const float CenterY = AreaY * 0.5f;

	// The wall extends HalfWidth to either side of the centre line, so the swing has to stop short
	// of the panel edge by that much or the corridor gets clipped where it is hardest to see.
	const float SwingLimit = FMath::Max(0.f, AreaY * 0.5f - HalfWidth - StoryPathTrace::WallEdgePadding);
	const float SwingScale = FMath::Clamp(Waviness, 0.f, 0.9f) * SwingLimit;

	PathPoints.Reset(PointCount);
	for (int32 Index = 0; Index < PointCount; ++Index)
	{
		float Offset = static_cast<float>(Rand.FRandRange(-1.f, 1.f)) * SwingScale;

		// The ends carry the start and finish markers. At full amplitude they land in a corner,
		// where the player has to leave the panel to reach them and the run cannot be started.
		if (Index == 0 || Index == PointCount - 1)
		{
			Offset *= StoryPathTrace::EndPull;
		}

		PathPoints.Add(FVector2D(StartX + StepX * static_cast<float>(Index), CenterY + Offset));
	}

	const FLinearColor Tint = StoryPathTrace::WallTint(Config.AccentColor);

	// One image per segment plus one per interior joint. SegmentCount only depends on
	// Config.Difficulty, which cannot change during a run, so the pool is allocated once and every
	// later corridor reuses it - re-constructing widgets under a name that is still taken would
	// recycle the live object underneath the canvas slot.
	const int32 JointCount = FMath::Max(0, PointCount - 2);
	const int32 NeededImages = SegmentCount + JointCount;

	for (int32 Index = PathSegments.Num(); Index < NeededImages; ++Index)
	{
		PathSegments.Add(AddMarker(FName(*FString::Printf(TEXT("PathTraceCorridor_%d"), Index)),
			FVector2D::ZeroVector, Tint, 0));
	}

	for (int32 Index = 0; Index < SegmentCount; ++Index)
	{
		const FVector2D SegmentStart = PathPoints[Index];
		const FVector2D SegmentEnd = PathPoints[Index + 1];
		const FVector2D Delta = SegmentEnd - SegmentStart;

		UImage* Wall = PathSegments.IsValidIndex(Index) ? PathSegments[Index].Get() : nullptr;

		SetCanvasSize(Wall, FVector2D(FMath::Max(1.f, static_cast<float>(Delta.Size())), HalfWidth * 2.f));
		SetCanvasPosition(Wall, (SegmentStart + SegmentEnd) * 0.5f);
		SetMarkerColor(Wall, Tint);

		if (Wall)
		{
			// Screen Y grows downward, so atan2 of the raw delta is already a clockwise angle -
			// which is the direction Slate rotates for a positive value. No sign flip needed here,
			// unlike the lock ring, whose angles come from maths-convention polar coordinates.
			Wall->SetRenderTransformAngle(static_cast<float>(FMath::RadiansToDegrees(FMath::Atan2(Delta.Y, Delta.X))));
		}
	}

	for (int32 JointIndex = 0; JointIndex < JointCount; ++JointIndex)
	{
		// Two rotated rectangles meeting at a bend leave a wedge of background on the outside of
		// the corner, which reads as a hole in the wall the player is not allowed to use. A square
		// marker rounds to a disc (the brush uses HalfHeightRadius) and fills exactly that wedge.
		UImage* Cap = PathSegments.IsValidIndex(SegmentCount + JointIndex)
			? PathSegments[SegmentCount + JointIndex].Get() : nullptr;

		SetCanvasSize(Cap, FVector2D(HalfWidth * 2.f, HalfWidth * 2.f));
		SetCanvasPosition(Cap, PathPoints[JointIndex + 1]);
		SetMarkerColor(Cap, Tint);
	}

	const float MarkerSize = FMath::Max(StoryPathTrace::MinEndMarkerSize, HalfWidth * StoryPathTrace::EndMarkerScale);

	SetCanvasSize(StartMarker, FVector2D(MarkerSize, MarkerSize));
	SetCanvasPosition(StartMarker, PathPoints[0]);
	SetMarkerColor(StartMarker, Config.SuccessColor);

	SetCanvasSize(EndMarker, FVector2D(MarkerSize, MarkerSize));
	SetCanvasPosition(EndMarker, PathPoints.Last());
	SetMarkerColor(EndMarker, Config.AccentColor);

	// A fresh corridor is always entered at its mouth, whatever the previous one ended in.
	Checkpoint = 0;
	bEngaged = false;
	StrayTimer = 0.f;
}

float UStoryPathTraceMinigame::DistanceToPath(const FVector2D& P, int32& OutSegment) const
{
	OutSegment = 0;

	if (PathPoints.Num() < 2)
	{
		return TNumericLimits<float>::Max();
	}

	float Best = -1.f;

	for (int32 Index = 0; Index < PathPoints.Num() - 1; ++Index)
	{
		// ClosestPointOnSegment2D clamps the projection to the segment ends, so a point beyond a
		// bend is measured against the joint rather than against the infinite line - which is what
		// makes the corner caps and the hit test agree.
		const FVector2D Closest = FMath::ClosestPointOnSegment2D(P, PathPoints[Index], PathPoints[Index + 1]);
		const float Distance = static_cast<float>(FVector2D::Distance(P, Closest));

		if (Best < 0.f || Distance < Best)
		{
			Best = Distance;
			OutSegment = Index;
		}
	}

	return Best;
}

void UStoryPathTraceMinigame::NativeTickMinigame(float DeltaSeconds)
{
	FVector2D MousePosition;
	if (!GetPlayAreaMousePosition(MousePosition))
	{
		// No Slate cursor, or the canvas has not been painted yet. Scoring a stray against a
		// position that cannot be read would hand out mistakes the player never made.
		return;
	}

	const FVector2D Area = GetPlayAreaSize();

	// The opening corridor was laid out against the fallback play area, which is only the real one
	// by accident - on a different field its far end sits outside the panel and the run could then
	// end on the timeout alone. Rebuilding is restricted to a run that has not been entered yet, so
	// a mid-run resize can never pull the corridor out from under a player halfway along it.
	if (!bEngaged && !StoryPathTrace::MatchesArea(PathPoints, Area))
	{
		BuildCorridor();
	}

	if (PathPoints.Num() < 2)
	{
		// BuildCorridor always emits at least two points, so this only trips when the canvas
		// refused the markers entirely; the base class watchdog is then the remaining exit.
		return;
	}

	auto TintWalls = [this](const FLinearColor& Tint)
	{
		for (const TObjectPtr<UImage>& Wall : PathSegments)
		{
			SetMarkerColor(Wall, Tint);
		}
	};

	if (FeedbackTimer > 0.f)
	{
		FeedbackTimer -= DeltaSeconds;
		if (FeedbackTimer <= 0.f)
		{
			FeedbackTimer = 0.f;
			TintWalls(StoryPathTrace::WallTint(Config.AccentColor));
		}
	}

	SetCanvasPosition(CursorMarker, MousePosition);

	if (!bEngaged)
	{
		// Nothing is scored before the mouse touches the mouth of the corridor; without the pulse
		// there is no cue that a run has to be started at one specific spot.
		FLinearColor StartTint = Config.SuccessColor;
		StartTint.A = Config.SuccessColor.A * FMath::Lerp(0.35f, 1.f, Blink(2.f));
		SetMarkerColor(StartMarker, StartTint);
		SetMarkerColor(CursorMarker, StoryPathTrace::CursorIdleColor);

		// Checkpoint is a segment index and PathPoints[Checkpoint] is where that segment begins,
		// so this is the corridor mouth on a fresh run and the last cleared bend after a stray.
		const FVector2D EntryPoint = PathPoints[FMath::Clamp(Checkpoint, 0, PathPoints.Num() - 1)];
		if (FVector2D::Distance(MousePosition, EntryPoint) <= HalfWidth)
		{
			bEngaged = true;
			StrayTimer = 0.f;
			SetMarkerColor(StartMarker, Config.SuccessColor);
		}

		return;
	}

	int32 Segment = 0;
	const float Distance = DistanceToPath(MousePosition, Segment);

	if (Distance <= HalfWidth)
	{
		StrayTimer = 0.f;
		SetMarkerColor(CursorMarker, Config.SuccessColor);

		// Only ever forwards: walking back down the corridor must not surrender a checkpoint that
		// was already earned, or a stray near the end would send the run back to the start.
		if (Segment > Checkpoint)
		{
			Checkpoint = Segment;
			OnCheckpointReached(Checkpoint, PathPoints.Num() - 1);
		}

		// The finish only counts while the last segment is the closest one. A corridor folds back
		// on itself, so the mouse can be a few pixels from the end point with several bends still
		// to go - accepting that would let the player skip most of the field.
		const int32 LastSegment = PathPoints.Num() - 2;
		if (Segment >= LastSegment && FVector2D::Distance(MousePosition, PathPoints.Last()) <= HalfWidth)
		{
			ScoreRound(true);

			UE_LOG(LogStory, Verbose, TEXT("PathTrace corridor cleared: %d/%d, %d mistakes, half-width %.1fpx"),
				RoundsCleared, Config.Rounds, Mistakes, HalfWidth);

			if (RoundsCleared >= Config.Rounds)
			{
				// Everything this function touches is torn down in here - do not fall through.
				FinishMinigame(true, 1.f);
				return;
			}

			BuildCorridor();
		}

		return;
	}

	SetMarkerColor(CursorMarker, Config.FailColor);
	StrayTimer += DeltaSeconds;

	if (StrayTimer < FMath::Max(0.f, StrayGraceSeconds))
	{
		// Grace window: clipping a wall for a frame while the hand corrects is not a mistake, and
		// at the hard end of the difficulty range that happens on almost every bend.
		return;
	}

	StrayTimer = 0.f;
	ScoreRound(false);
	OnStrayedOffPath(Mistakes);

	// Full alpha on purpose - the flash has to be visible against walls that are drawn at a fifth
	// of it for the rest of the run.
	TintWalls(Config.FailColor);
	FeedbackTimer = StoryPathTrace::FeedbackSeconds;

	// Disengaging is what sends the run back to the checkpoint. Leaving bEngaged on would let the
	// player rejoin anywhere, which turns every failed bend into a free shortcut past it.
	bEngaged = false;
	SetCanvasPosition(StartMarker, PathPoints[FMath::Clamp(Checkpoint, 0, PathPoints.Num() - 1)]);

	if (Mistakes > Config.AllowedMistakes)
	{
		FinishMinigame(false, GetProgress());
	}
}

void UStoryPathTraceMinigame::NativeStopMinigame()
{
	// The base already detached the widgets; drop the references so a restart cannot address canvas
	// slots that no longer exist, and forget the geometry so the next run rebuilds from scratch.
	PathSegments.Empty();
	PathPoints.Empty();

	StartMarker = nullptr;
	EndMarker = nullptr;
	CursorMarker = nullptr;

	Checkpoint = 0;
	bEngaged = false;
	StrayTimer = 0.f;
	FeedbackTimer = 0.f;
}

FText UStoryPathTraceMinigame::GetDefaultPrompt() const
{
	return LOCTEXT("PathTracePrompt", "Follow the line from end to end without touching the walls.");
}

#undef LOCTEXT_NAMESPACE
