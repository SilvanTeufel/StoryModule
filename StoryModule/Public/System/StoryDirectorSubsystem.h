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
DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(FOnStorySceneInputBlocked, bool, bBlocked);
DECLARE_DYNAMIC_MULTICAST_DELEGATE_TwoParams(FOnStoryStageEvent, FName, EventId, FName, RowName);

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

	/**
	 * Fires when a scene takes movement away from the player and again when it gives it back.
	 *
	 * The plugin holds the controller's ignore-move/ignore-look counters, which stops every pawn
	 * that moves through AddMovementInput - but not one that writes its own transform in Tick, and
	 * an RTS camera usually does exactly that. A game with such a pawn hangs one line off this and
	 * freezes it itself; the plugin cannot know what that line is.
	 */
	UPROPERTY(BlueprintAssignable, Category = "Story|Director")
	FOnStorySceneInputBlocked OnSceneInputBlocked;

	/**
	 * A line reached its FStoryLineRow::StageEvent. Everything a conversation wants to happen in
	 * the level that the table cannot describe comes through here: a light change, a door, a shake.
	 *
	 * On the director rather than on the widget because the widget is rebuilt for every scene and a
	 * level BP would have to re-bind each time. This one outlives the whole session.
	 */
	UPROPERTY(BlueprintAssignable, Category = "Story|Director")
	FOnStoryStageEvent OnStageEvent;

	/** Raises OnStageEvent. Called by the playback loop; BP may use it for its own cues. */
	UFUNCTION(BlueprintCallable, Category = "Story|Director")
	void BroadcastStageEvent(FName EventId, FName RowName);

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

	/**
	 * Hands the view target to the story camera for the scene, and gives it back afterwards.
	 *
	 * Deliberately sitting next to the input-mode pair, and called from exactly the same places:
	 * those two are the only points that both the local and the shared path pass through on their
	 * way in and out. There is no single delegate that covers every end of a scene - a hard cut
	 * through PlaySceneNow and a ClearAll during shutdown broadcast nothing at all - so a camera
	 * restore hung off OnSceneFinished would leave the player stuck in a cinematic view.
	 */
	void ApplySceneCamera(APlayerController* PC, const FStoryScenePlayRequest& Request);
	void RestoreSceneCamera();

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

	/** True while we are holding one increment of the controller's ignore-move/look counters. */
	bool bMovementBlockedByUs = false;

	/**
	 * The controller the active scene took its input from. Every restore has to land on this one:
	 * teardown runs from paths where the world is already going, and the controller the caller can
	 * find there is often null and occasionally a different one.
	 */
	TWeakObjectPtr<APlayerController> ScenePlayerController;

	/** Resolved at apply time, because Auto depends on what the game looked like before the scene. */
	EStoryRestoreInputMode PendingRestoreInputMode = EStoryRestoreInputMode::GameOnly;
};
