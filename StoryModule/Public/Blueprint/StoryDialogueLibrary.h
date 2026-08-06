// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Kismet/BlueprintFunctionLibrary.h"
#include "Data/StoryTypes.h"
#include "StoryDialogueLibrary.generated.h"

class APlayerController;
class AStoryAvatarActor;
class UDataTable;
class UStoryDialogueWidget;
class UStoryMinigameWidgetBase;

/**
 * Blueprint conveniences around the director and the dialogue tables.
 * Named Dialogue* so it does not collide with RTSUnitTemplate's UStoryBlueprintLibrary.
 */
UCLASS()
class STORYMODULE_API UStoryDialogueLibrary : public UBlueprintFunctionLibrary
{
	GENERATED_BODY()

public:
	/** One-liner for BP: build a request from the loose arguments and queue it. */
	UFUNCTION(BlueprintCallable, Category = "Story", meta = (WorldContext = "WorldContextObject", AdvancedDisplay = "4"))
	static void PlayStoryScene(const UObject* WorldContextObject, UDataTable* CharacterTable,
		UDataTable* DialogueTable, FName SceneId, TSubclassOf<UStoryDialogueWidget> WidgetClass,
		bool bTakeUIInput = true, bool bPauseGame = false, int32 ZOrder = 100);

	/** Queue a fully-specified request. */
	UFUNCTION(BlueprintCallable, Category = "Story", meta = (WorldContext = "WorldContextObject"))
	static void QueueStoryScene(const UObject* WorldContextObject, const FStoryScenePlayRequest& Request);

	UFUNCTION(BlueprintCallable, Category = "Story", meta = (WorldContext = "WorldContextObject"))
	static void CloseStoryScene(const UObject* WorldContextObject);

	UFUNCTION(BlueprintPure, Category = "Story", meta = (WorldContext = "WorldContextObject"))
	static bool IsStorySceneActive(const UObject* WorldContextObject);

	// -- Table helpers --------------------------------------------------------------------------

	/**
	 * Rows of a scene in play order. SceneId None returns the whole table, sorted by
	 * SceneId then Order. Rows with an empty Line and no minigame are skipped.
	 */
	UFUNCTION(BlueprintCallable, Category = "Story|Data")
	static TArray<FStoryResolvedLine> GetSceneLines(UDataTable* DialogueTable, FName SceneId);

	/** Distinct SceneIds present in a dialogue table, in first-appearance order. */
	UFUNCTION(BlueprintCallable, Category = "Story|Data")
	static TArray<FName> GetSceneIds(UDataTable* DialogueTable);

	/** Distinct SpeakerIds used by a scene, in first-appearance order. */
	UFUNCTION(BlueprintCallable, Category = "Story|Data")
	static TArray<FName> GetSceneSpeakers(UDataTable* DialogueTable, FName SceneId);

	UFUNCTION(BlueprintCallable, Category = "Story|Data")
	static bool FindCharacterRow(UDataTable* CharacterTable, FName SpeakerId, FStoryCharacterRow& OutRow);

	// -- Stage ----------------------------------------------------------------------------------

	/** The avatar standing in for a speaker in this level, or null when it has no body here. */
	UFUNCTION(BlueprintPure, Category = "Story|Stage", meta = (WorldContext = "WorldContextObject"))
	static AStoryAvatarActor* FindStoryAvatar(const UObject* WorldContextObject, FName SpeakerId);

	/**
	 * Take the player's camera with the story rig outside of a dialogue scene - a set piece, an
	 * establishing shot, a BP-driven cutscene. A camera started this way belongs to whoever called
	 * it: a scene ending will not take it away, and it runs until EndStoryCameraNow.
	 */
	UFUNCTION(BlueprintCallable, Category = "Story|Stage", meta = (WorldContext = "WorldContextObject"))
	static void BeginStoryCameraNow(const UObject* WorldContextObject, const FStoryCameraSettings& CameraSettings,
		APlayerController* PlayerController);

	UFUNCTION(BlueprintCallable, Category = "Story|Stage", meta = (WorldContext = "WorldContextObject"))
	static void EndStoryCameraNow(const UObject* WorldContextObject);

	/** Point the story camera at a speaker's avatar. Does nothing when no camera is up. */
	UFUNCTION(BlueprintCallable, Category = "Story|Stage", meta = (WorldContext = "WorldContextObject"))
	static void FocusStoryCameraOnSpeaker(const UObject* WorldContextObject, FName SpeakerId);

	// -- Flags ----------------------------------------------------------------------------------

	UFUNCTION(BlueprintCallable, Category = "Story|Flags", meta = (WorldContext = "WorldContextObject"))
	static void SetStoryFlag(const UObject* WorldContextObject, FName Flag, bool bSet = true);

	UFUNCTION(BlueprintPure, Category = "Story|Flags", meta = (WorldContext = "WorldContextObject"))
	static bool HasStoryFlag(const UObject* WorldContextObject, FName Flag);

	// -- Minigames ------------------------------------------------------------------------------

	/** Widget class for a built-in kind, honouring the project setting overrides. */
	UFUNCTION(BlueprintCallable, Category = "Story|Minigame")
	static TSubclassOf<UStoryMinigameWidgetBase> ResolveMinigameClass(EStoryMinigameKind Kind);

	/** Letter -> viseme index, exposed so BP-side mouth rigs can reuse the same mapping. */
	UFUNCTION(BlueprintPure, Category = "Story|LipSync")
	static EStoryViseme GetVisemeForCharacter(const FString& SingleCharacter);
};
