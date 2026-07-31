// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Engine/TimerHandle.h"
#include "Subsystems/GameInstanceSubsystem.h"
#include "Data/StoryTypes.h"
#include "StoryDirectorSubsystem.generated.h"

class UStoryDialogueWidget;
class APlayerController;

DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(FOnStoryDirectorSceneStarted, FName, SceneId);
DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(FOnStoryDirectorSceneFinished, FName, SceneId);

/**
 * Owns the on-screen conversation for the local player.
 *
 * Only one scene is up at a time; further requests queue behind it, which is what keeps two
 * triggers firing on the same frame from stacking two dialogue widgets on top of each other.
 * Also the durable home of the story flags, so branches taken in one scene are still visible
 * in the next.
 *
 * Client-side by definition - it creates widgets and touches the player controller's input
 * mode, so every entry point bails out on a dedicated server.
 */
UCLASS()
class STORYMODULE_API UStoryDirectorSubsystem : public UGameInstanceSubsystem
{
	GENERATED_BODY()

public:
	virtual void Deinitialize() override;

	/** Play now when idle, otherwise append to the queue. */
	UFUNCTION(BlueprintCallable, Category = "Story|Director")
	void QueueScene(const FStoryScenePlayRequest& Request);

	/** Drop whatever is on screen and play this immediately. The queue is left intact. */
	UFUNCTION(BlueprintCallable, Category = "Story|Director")
	void PlaySceneNow(const FStoryScenePlayRequest& Request);

	/** Close the active scene and move to the next queued one. */
	UFUNCTION(BlueprintCallable, Category = "Story|Director")
	void CloseActiveScene();

	/** Close the active scene and throw the queue away. */
	UFUNCTION(BlueprintCallable, Category = "Story|Director")
	void ClearAll();

	UFUNCTION(BlueprintPure, Category = "Story|Director")
	bool IsSceneActive() const { return ActiveWidget != nullptr; }

	UFUNCTION(BlueprintPure, Category = "Story|Director")
	UStoryDialogueWidget* GetActiveWidget() const { return ActiveWidget; }

	UFUNCTION(BlueprintPure, Category = "Story|Director")
	int32 GetQueueLength() const { return Pending.Num(); }

	// -- Flags ---------------------------------------------------------------------------------

	UFUNCTION(BlueprintCallable, Category = "Story|Flags")
	void SetStoryFlag(FName Flag, bool bSet = true);

	UFUNCTION(BlueprintPure, Category = "Story|Flags")
	bool HasStoryFlag(FName Flag) const;

	UFUNCTION(BlueprintCallable, Category = "Story|Flags")
	void ClearStoryFlags();

	UFUNCTION(BlueprintPure, Category = "Story|Flags")
	TArray<FName> GetStoryFlags() const;

	/** Bulk restore, for save games. */
	UFUNCTION(BlueprintCallable, Category = "Story|Flags")
	void RestoreStoryFlags(const TArray<FName>& Flags);

	/** Scenes already played to completion. Lets a trigger fire only once per save. */
	UFUNCTION(BlueprintPure, Category = "Story|Director")
	bool HasPlayedScene(FName InSceneId) const;

	UFUNCTION(BlueprintCallable, Category = "Story|Director")
	void MarkScenePlayed(FName InSceneId);

	UFUNCTION(BlueprintPure, Category = "Story|Director")
	TArray<FName> GetPlayedScenes() const;

	UFUNCTION(BlueprintCallable, Category = "Story|Director")
	void RestorePlayedScenes(const TArray<FName>& Scenes);

	// -- Delegates -----------------------------------------------------------------------------

	UPROPERTY(BlueprintAssignable, Category = "Story|Director")
	FOnStoryDirectorSceneStarted OnSceneStarted;

	UPROPERTY(BlueprintAssignable, Category = "Story|Director")
	FOnStoryDirectorSceneFinished OnSceneFinished;

	/** Convenience accessor; null on a dedicated server or before the game instance exists. */
	static UStoryDirectorSubsystem* Get(const UObject* WorldContext);

	// -- Shared scenes ---------------------------------------------------------------------------

	/**
	 * A replicated session appeared on this machine. Builds the local widget, hands it over to
	 * external control and wires its request delegates to this player's component. Called from
	 * the session actor's BeginPlay, on every machine including the listen server's own.
	 */
	void AttachNetSession(class AStoryNetSession* Session);

	/** The session went away. Tears the local widget down. */
	void DetachNetSession(class AStoryNetSession* Session);

	/** The replicated state moved; push it into the local widget. */
	void OnNetSessionStateChanged(class AStoryNetSession* Session);

	UFUNCTION(BlueprintPure, Category = "Story|Director")
	bool IsFollowingSharedScene() const { return AttachedSession != nullptr; }

private:
	UFUNCTION()
	void HandleSceneFinished(FName InSceneId);

	void StartRequest(const FStoryScenePlayRequest& Request);
	void TearDownActive();
	void PlayNextQueued();

	/** Applies bTakeUIInput / bPauseGame and remembers what to put back. */
	void ApplyInputMode(APlayerController* PC, const FStoryScenePlayRequest& Request);
	void RestoreInputMode(APlayerController* PC);

	void OnLifetimeExpired();

	UPROPERTY(Transient)
	TObjectPtr<UStoryDialogueWidget> ActiveWidget = nullptr;

	UPROPERTY(Transient)
	TArray<FStoryScenePlayRequest> Pending;

	UPROPERTY(Transient)
	FStoryScenePlayRequest ActiveRequest;

	/** Set while this machine is showing a replicated scene rather than one of its own. */
	UPROPERTY(Transient)
	TObjectPtr<class AStoryNetSession> AttachedSession = nullptr;

	/** Last serial pushed into the widget, so an unrelated state change does not restart the line. */
	int32 LastAppliedSerial = -1;

	TSet<FName> StoryFlags;
	TSet<FName> PlayedScenes;

	FTimerHandle LifetimeTimer;

	/** True while the active request changed the input mode / pause state. */
	bool bInputModeChanged = false;
	bool bPausedByUs = false;
	bool bRestoreShowCursor = false;
};
