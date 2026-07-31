// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#include "Minigames/StoryWordOrderMinigame.h"

#include "Components/Image.h"
#include "Components/TextBlock.h"
#include "Components/SlateWrapperTypes.h"
#include "Input/Events.h"
#include "Input/Reply.h"
#include "Layout/Geometry.h"
#include "Math/Color.h"
#include "Math/UnrealMathUtility.h"
#include "Styling/SlateColor.h"
#include "StoryLog.h"

namespace
{
	/** Band reserved at the top of the play area for the solution readout, in local pixels. */
	constexpr float StoryWordOrderSolutionBand = 52.f;

	/** Space between two tiles, horizontally and between rows. */
	constexpr float StoryWordOrderGutter = 14.f;

	/** Total horizontal breathing room kept free at the edges of the play area. */
	constexpr float StoryWordOrderMargin = 40.f;

	/** Used when the config, the spoken line and the BP fallback are all empty. */
	const TCHAR* StoryWordOrderBuiltInSentence =
		TEXT("The quiet road home is longer than the one that brought us here");

	/** Unclaimed tile: the accent colour, knocked back so the word stays readable on top of it. */
	FLinearColor WordTileIdleColor(const FLinearColor& Accent)
	{
		FLinearColor Result = Accent;
		Result.A = 0.30f;
		return Result;
	}

	/** Placed / wrongly clicked tiles use the same alpha so only the hue changes. */
	FLinearColor WordTileStateColor(const FLinearColor& Base)
	{
		FLinearColor Result = Base;
		Result.A = 0.55f;
		return Result;
	}
}

TArray<FString> UStoryWordOrderMinigame::SplitSentence(const FString& Sentence)
{
	TArray<FString> RawTokens;
	Sentence.ParseIntoArrayWS(RawTokens);

	// Only the ends are stripped: an inner apostrophe ("don't") is part of the word, a trailing
	// one is punctuation that would make two otherwise identical words look different.
	auto IsStrippable = [](TCHAR Character)
	{
		return Character == TEXT(',') || Character == TEXT('.') || Character == TEXT('!')
			|| Character == TEXT('?') || Character == TEXT(';') || Character == TEXT(':')
			|| Character == TEXT('"') || Character == TEXT('\'');
	};

	TArray<FString> Words;
	Words.Reserve(RawTokens.Num());

	for (const FString& Token : RawTokens)
	{
		int32 Start = 0;
		int32 End = Token.Len();

		while (Start < End && IsStrippable(Token[Start]))
		{
			++Start;
		}
		while (End > Start && IsStrippable(Token[End - 1]))
		{
			--End;
		}

		if (End > Start)
		{
			Words.Add(Token.Mid(Start, End - Start));
		}
	}

	return Words;
}

void UStoryWordOrderMinigame::NativeStartMinigame()
{
	// The tiles are clicked directly, so the widget itself has to be hit testable. A BP that
	// left the root as SelfHitTestInvisible would otherwise swallow every press.
	SetVisibility(ESlateVisibility::Visible);

	Tiles.Reset();
	SolutionLabel = nullptr;
	NextExpectedIndex = 0;
	WrongTile = INDEX_NONE;
	WrongFlashTimer = 0.f;

	FString Source = Config.Sentence.ToString().TrimStartAndEnd();
	if (Source.IsEmpty())
	{
		Source = ContextText.ToString().TrimStartAndEnd();
	}
	if (Source.IsEmpty())
	{
		Source = FallbackSentence.ToString().TrimStartAndEnd();
	}
	if (Source.IsEmpty())
	{
		Source = StoryWordOrderBuiltInSentence;
	}

	TArray<FString> Words = SplitSentence(Source);
	if (Words.Num() < 2)
	{
		// A one-word line cannot be put back in order; rather than finish instantly with a
		// meaningless result, fall through to the built-in sentence.
		UE_LOG(LogStory, Verbose, TEXT("WordOrder: '%s' yields %d usable words, using the built-in sentence."),
			*Source, Words.Num());
		Words = SplitSentence(StoryWordOrderBuiltInSentence);
	}

	int32 KeepCount = FMath::RoundToInt(ByDifficulty(static_cast<float>(EasyWordCount), static_cast<float>(HardWordCount)));
	KeepCount = FMath::Min(KeepCount, Words.Num());
	KeepCount = FMath::Max(KeepCount, FMath::Min(2, Words.Num()));

	Tiles.Reserve(KeepCount);
	for (int32 Index = 0; Index < KeepCount; ++Index)
	{
		FWordTile Tile;
		Tile.CorrectIndex = Index;
		Tile.Word = Words[Index];
		Tiles.Add(MoveTemp(Tile));
	}

	// Shuffle where the tiles are drawn, never their CorrectIndex - that is the answer key.
	TArray<int32> DrawOrder;
	DrawOrder.Reserve(Tiles.Num());
	for (int32 Index = 0; Index < Tiles.Num(); ++Index)
	{
		DrawOrder.Add(Index);
	}
	for (int32 Index = DrawOrder.Num() - 1; Index > 0; --Index)
	{
		DrawOrder.Swap(Index, Rand.RandRange(0, Index));
	}

	TArray<FWordTile> Shuffled;
	Shuffled.Reserve(Tiles.Num());
	for (const int32 SourceIndex : DrawOrder)
	{
		Shuffled.Add(Tiles[SourceIndex]);
	}
	Tiles = MoveTemp(Shuffled);

	BuildTiles();
	LayoutTiles();

	SolutionLabel = AddLabel(TEXT("WordOrderSolution"), FText::GetEmpty(), Config.SuccessColor, 20, 4);
	if (SolutionLabel)
	{
		const FVector2D Area = GetPlayAreaSize();
		SetCanvasPosition(SolutionLabel, FVector2D(Area.X * 0.5f, StoryWordOrderSolutionBand * 0.5f));
	}
	UpdateSolutionLabel();

	UE_LOG(LogStory, Verbose, TEXT("WordOrder started with %d tiles."), Tiles.Num());
}

void UStoryWordOrderMinigame::BuildTiles()
{
	const FLinearColor IdleColor = WordTileIdleColor(Config.AccentColor);

	for (int32 Index = 0; Index < Tiles.Num(); ++Index)
	{
		FWordTile& Tile = Tiles[Index];

		// This module deliberately has no font-measure dependency, so the box is estimated from
		// the glyph count. It only has to be close enough that clicking the visible word hits.
		const float Width = Tile.Word.Len() * TileFontSize * 0.62f + 26.f;
		const float Height = TileFontSize * 1.9f;
		Tile.Size = FVector2D(Width, Height);

		Tile.Background = AddMarker(FName(*FString::Printf(TEXT("WordTileBg_%d"), Index)),
			Tile.Size, IdleColor, 2);

		Tile.Label = AddLabel(FName(*FString::Printf(TEXT("WordTileText_%d"), Index)),
			FText::FromString(Tile.Word), FLinearColor::White, TileFontSize, 3);
	}
}

void UStoryWordOrderMinigame::LayoutTiles()
{
	if (Tiles.Num() == 0)
	{
		return;
	}

	const FVector2D Area = GetPlayAreaSize();
	const float UsableWidth = FMath::Max(120.f, Area.X - StoryWordOrderMargin);

	TArray<TArray<int32>> Rows;
	TArray<float> RowWidths;
	TArray<int32> CurrentRow;
	float CurrentWidth = 0.f;

	for (int32 Index = 0; Index < Tiles.Num(); ++Index)
	{
		const float TileWidth = Tiles[Index].Size.X;

		// The Num() test keeps a single over-wide tile on a row of its own instead of looping.
		if (CurrentRow.Num() > 0 && CurrentWidth + StoryWordOrderGutter + TileWidth > UsableWidth)
		{
			Rows.Add(CurrentRow);
			RowWidths.Add(CurrentWidth);
			CurrentRow.Reset();
			CurrentWidth = 0.f;
		}

		CurrentWidth += (CurrentRow.Num() > 0 ? StoryWordOrderGutter : 0.f) + TileWidth;
		CurrentRow.Add(Index);
	}

	if (CurrentRow.Num() > 0)
	{
		Rows.Add(CurrentRow);
		RowWidths.Add(CurrentWidth);
	}

	float RowHeight = 0.f;
	for (const FWordTile& Tile : Tiles)
	{
		RowHeight = FMath::Max(RowHeight, Tile.Size.Y);
	}

	const float BlockHeight = Rows.Num() * RowHeight + FMath::Max(0, Rows.Num() - 1) * StoryWordOrderGutter;
	float RowTop = StoryWordOrderSolutionBand
		+ FMath::Max(0.f, (Area.Y - StoryWordOrderSolutionBand - BlockHeight) * 0.5f);

	for (int32 RowIndex = 0; RowIndex < Rows.Num(); ++RowIndex)
	{
		float PenX = FMath::Max(0.f, (Area.X - RowWidths[RowIndex]) * 0.5f);

		for (const int32 TileIndex : Rows[RowIndex])
		{
			FWordTile& Tile = Tiles[TileIndex];

			// Hit testing runs against Center/Size, so the drawn slot and the stored rectangle
			// have to be written from the same values here.
			Tile.Center = FVector2D(PenX + Tile.Size.X * 0.5f, RowTop + RowHeight * 0.5f);

			if (UImage* Background = Tile.Background.Get())
			{
				SetCanvasPosition(Background, Tile.Center);
				SetCanvasSize(Background, Tile.Size);
			}
			if (UTextBlock* Label = Tile.Label.Get())
			{
				SetCanvasPosition(Label, Tile.Center);
			}

			PenX += Tile.Size.X + StoryWordOrderGutter;
		}

		RowTop += RowHeight + StoryWordOrderGutter;
	}
}

int32 UStoryWordOrderMinigame::TileUnderPosition(const FVector2D& LocalPosition) const
{
	for (int32 Index = 0; Index < Tiles.Num(); ++Index)
	{
		const FWordTile& Tile = Tiles[Index];
		if (Tile.bPlaced)
		{
			continue;
		}

		const FVector2D Half = Tile.Size * 0.5f;
		if (FMath::Abs(LocalPosition.X - Tile.Center.X) <= Half.X
			&& FMath::Abs(LocalPosition.Y - Tile.Center.Y) <= Half.Y)
		{
			return Index;
		}
	}

	return INDEX_NONE;
}

void UStoryWordOrderMinigame::UpdateSolutionLabel()
{
	if (!SolutionLabel)
	{
		return;
	}

	// Tiles are stored in draw order, so the sentence has to be rebuilt by answer key.
	FString Solution;
	for (int32 Position = 0; Position < NextExpectedIndex; ++Position)
	{
		for (const FWordTile& Tile : Tiles)
		{
			if (Tile.CorrectIndex == Position)
			{
				if (!Solution.IsEmpty())
				{
					Solution.AppendChar(TEXT(' '));
				}
				Solution.Append(Tile.Word);
				break;
			}
		}
	}

	if (NextExpectedIndex < Tiles.Num())
	{
		Solution.Append(Solution.IsEmpty() ? TEXT("_") : TEXT(" _"));
	}

	SolutionLabel->SetText(FText::FromString(Solution));
}

FReply UStoryWordOrderMinigame::NativeOnMouseButtonDown(const FGeometry& InGeometry, const FPointerEvent& InMouseEvent)
{
	// Every press is swallowed: letting one through would advance the dialogue line behind us.
	if (!IsRunning())
	{
		return FReply::Handled();
	}

	FVector2D LocalPosition = FVector2D::ZeroVector;
	if (!GetPlayAreaMousePosition(LocalPosition))
	{
		return FReply::Handled();
	}

	const int32 Index = TileUnderPosition(LocalPosition);
	if (Index == INDEX_NONE)
	{
		return FReply::Handled();
	}

	FWordTile& Tile = Tiles[Index];

	if (Tile.CorrectIndex == NextExpectedIndex)
	{
		Tile.bPlaced = true;

		if (UImage* Background = Tile.Background.Get())
		{
			SetMarkerColor(Background, WordTileStateColor(Config.SuccessColor));
		}
		if (UTextBlock* Label = Tile.Label.Get())
		{
			Label->SetColorAndOpacity(FSlateColor(FLinearColor(1.f, 1.f, 1.f, 0.35f)));
		}

		// A tile can be flashing red from an earlier wrong click and then become the correct
		// one; drop the flash so the tick does not repaint it over the placed colour.
		if (WrongTile == Index)
		{
			WrongTile = INDEX_NONE;
			WrongFlashTimer = 0.f;
		}

		++NextExpectedIndex;
		UpdateSolutionLabel();
		OnWordPlaced(Index, true);

		if (NextExpectedIndex >= Tiles.Num())
		{
			ScoreRound(true);
			FinishMinigame(true, 1.f - Mistakes / static_cast<float>(FMath::Max(1, Config.AllowedMistakes + 1)));
		}
	}
	else
	{
		ScoreRound(false);
		OnWordPlaced(Index, false);

		WrongTile = Index;
		WrongFlashTimer = 0.35f;

		if (Mistakes > Config.AllowedMistakes)
		{
			const float Progress = Tiles.Num() > 0
				? NextExpectedIndex / static_cast<float>(Tiles.Num())
				: 0.f;
			FinishMinigame(false, Progress);
		}
	}

	return FReply::Handled();
}

void UStoryWordOrderMinigame::NativeTickMinigame(float DeltaSeconds)
{
	if (WrongFlashTimer <= 0.f)
	{
		return;
	}

	WrongFlashTimer -= DeltaSeconds;

	if (Tiles.IsValidIndex(WrongTile))
	{
		FWordTile& Tile = Tiles[WrongTile];
		if (UImage* Background = Tile.Background.Get())
		{
			SetMarkerColor(Background, WrongFlashTimer > 0.f
				? WordTileStateColor(Config.FailColor)
				: WordTileIdleColor(Config.AccentColor));
		}
	}

	if (WrongFlashTimer <= 0.f)
	{
		WrongFlashTimer = 0.f;
		WrongTile = INDEX_NONE;
	}
}

void UStoryWordOrderMinigame::NativeStopMinigame()
{
	// The widgets themselves are owned by the base ClearPlayArea; only the bookkeeping is ours.
	Tiles.Empty();
	SolutionLabel = nullptr;
	NextExpectedIndex = 0;
	WrongTile = INDEX_NONE;
	WrongFlashTimer = 0.f;
}

FText UStoryWordOrderMinigame::GetDefaultPrompt() const
{
	return NSLOCTEXT("StoryWordOrderMinigame", "WordOrderPrompt",
		"Put the sentence back together - click the words in order.");
}
