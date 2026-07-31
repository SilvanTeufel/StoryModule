// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#include "Data/StoryProgression.h"

#include "Containers/Array.h"
#include "Containers/Set.h"
#include "Data/StoryTypes.h"
#include "Math/UnrealMathUtility.h"
#include "StoryLog.h"
#include "UObject/NameTypes.h"

namespace StoryProgression
{
	bool PassesFlags(FName RequiredFlag, FName ForbiddenFlag, const TSet<FName>& Flags)
	{
		// None never gates. Both fields are optional and most rows leave them empty, so treating an
		// unnamed flag as "not held" would hide every line and every choice in an ordinary table.
		if (!RequiredFlag.IsNone() && !Flags.Contains(RequiredFlag))
		{
			return false;
		}

		if (!ForbiddenFlag.IsNone() && Flags.Contains(ForbiddenFlag))
		{
			return false;
		}

		return true;
	}

	int32 IndexOfRow(const TArray<FStoryResolvedLine>& Lines, FName RowName)
	{
		// A None GotoRow means "no jump", not "the row literally called None"; resolving it would
		// turn every unset jump target into a match against an unnamed row.
		if (RowName.IsNone())
		{
			return INDEX_NONE;
		}

		for (int32 Index = 0; Index < Lines.Num(); ++Index)
		{
			if (Lines[Index].RowName == RowName)
			{
				return Index;
			}
		}

		return INDEX_NONE;
	}

	int32 NextPlayableIndex(const TArray<FStoryResolvedLine>& Lines, int32 FromIndex, const TSet<FName>& Flags)
	{
		// FromIndex is routinely CurrentIndex + 1 with CurrentIndex still INDEX_NONE, so it can be
		// zero or negative; clamping here keeps every caller from having to think about it.
		for (int32 Index = FMath::Max(0, FromIndex); Index < Lines.Num(); ++Index)
		{
			const FStoryLineRow& Row = Lines[Index].Row;

			if (PassesFlags(Row.RequiredFlag, Row.ForbiddenFlag, Flags))
			{
				return Index;
			}
		}

		return INDEX_NONE;
	}

	void CollectVisibleChoices(const FStoryLineRow& Row, const TSet<FName>& Flags, TArray<int32>& OutVisibleToChoice)
	{
		// Reset rather than Empty: the callers reuse one scratch array per frame and the allocation
		// is worth keeping.
		OutVisibleToChoice.Reset();

		for (int32 Index = 0; Index < Row.Choices.Num(); ++Index)
		{
			const FStoryChoice& Choice = Row.Choices[Index];

			if (PassesFlags(Choice.RequiredFlag, Choice.ForbiddenFlag, Flags))
			{
				OutVisibleToChoice.Add(Index);
			}
		}
	}

	int32 ResolveNextIndex(const TArray<FStoryResolvedLine>& Lines, int32 FromIndex, FName GotoRow,
		const TSet<FName>& Flags)
	{
		if (!GotoRow.IsNone())
		{
			const int32 Target = IndexOfRow(Lines, GotoRow);

			if (Target != INDEX_NONE)
			{
				// Deliberately unfiltered: an explicit jump target is played even when its own flag
				// gates would have skipped it in sequence. The widget's GotoRowOrNext does the same,
				// and the two must not disagree.
				return Target;
			}

			// Typo'd or cross-scene jump target. Falling through to the next line keeps the
			// conversation alive instead of dead-ending on a data bug.
			UE_LOG(LogStory, Warning,
				TEXT("StoryProgression: GotoRow '%s' is not part of this scene; continuing in order."),
				*GotoRow.ToString());
		}

		return NextPlayableIndex(Lines, FromIndex + 1, Flags);
	}
}
