// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Data/StoryTypes.h"

/**
 * The branching rules of a scene, in one place.
 *
 * Two very different things walk a scene: the dialogue widget, when each machine reads the
 * conversation for itself, and the replicated session actor, when the server owns the progress
 * for everybody. They have to agree exactly - a client that computed a different "next line"
 * than the server would desync the conversation - so the rules live here rather than in either
 * of them.
 *
 * Plain functions, no UObject: the session needs them on a dedicated server where no widget exists.
 */
namespace StoryProgression
{
	/** Flag gate shared by lines and choices. A None flag never gates anything. */
	STORYMODULE_API bool PassesFlags(FName RequiredFlag, FName ForbiddenFlag, const TSet<FName>& Flags);

	/** Index of a row by name, or INDEX_NONE. */
	STORYMODULE_API int32 IndexOfRow(const TArray<FStoryResolvedLine>& Lines, FName RowName);

	/** First index at or after FromIndex whose flag gates pass, or INDEX_NONE. */
	STORYMODULE_API int32 NextPlayableIndex(const TArray<FStoryResolvedLine>& Lines, int32 FromIndex,
		const TSet<FName>& Flags);

	/**
	 * Indices into Row.Choices that survive flag filtering, in order.
	 * The visible index the player clicks is a position in this array, not in Row.Choices.
	 */
	STORYMODULE_API void CollectVisibleChoices(const FStoryLineRow& Row, const TSet<FName>& Flags,
		TArray<int32>& OutVisibleToChoice);

	/**
	 * Where the scene goes after Lines[FromIndex] finished, following GotoRow when set and
	 * falling through to the next playable line otherwise. INDEX_NONE means the scene is over.
	 * A GotoRow that does not resolve is logged and treated as "not set".
	 */
	STORYMODULE_API int32 ResolveNextIndex(const TArray<FStoryResolvedLine>& Lines, int32 FromIndex,
		FName GotoRow, const TSet<FName>& Flags);
}
