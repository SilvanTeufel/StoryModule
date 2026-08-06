// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Engine/TimerHandle.h"
#include "GameFramework/Actor.h"
#include "Data/StoryTypes.h"
#include "StoryDialogueTriggerActor.generated.h"

class UBoxComponent;
class UPrimitiveComponent;
class UDataTable;
class UStoryDialogueWidget;
class USoundBase;

DECLARE_DYNAMIC_MULTICAST_DELEGATE(FOnStoryDialogueTriggered);
DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(FOnStoryDialogueTriggerFinished, FName, SceneId);

/**
 * Drops a conversation into the level. Overlap the box with an actor that passes the filter
 * and the scene is queued on the director.
 *
 * The filter is deliberately generic - a class and/or an actor tag - so the plugin stays
 * free of any dependency on a particular pawn or unit type.
 */
UCLASS()
class STORYMODULE_API AStoryDialogueTriggerActor : public AActor
{
	GENERATED_BODY()

public:
	AStoryDialogueTriggerActor();

	/** Fire the scene without waiting for an overlap. */
	UFUNCTION(BlueprintCallable, Category = "Story")
	void TriggerStory();

	UPROPERTY(BlueprintAssignable, Category = "Story")
	FOnStoryDialogueTriggered OnStoryTriggered;

	UPROPERTY(BlueprintAssignable, Category = "Story")
	FOnStoryDialogueTriggerFinished OnStoryFinished;

protected:
	virtual void BeginPlay() override;
	virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;

	UFUNCTION()
	void OnOverlapBegin(UPrimitiveComponent* OverlappedComp, AActor* OtherActor, UPrimitiveComponent* OtherComp,
		int32 OtherBodyIndex, bool bFromSweep, const FHitResult& SweepResult);

	UFUNCTION()
	void HandleDirectorSceneFinished(FName InSceneId);

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Story")
	TObjectPtr<UBoxComponent> TriggerBox;

	// -- Scene ---------------------------------------------------------------------------------

	/** Row struct FStoryCharacterRow. Falls back to the project setting when unset. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Scene")
	TObjectPtr<UDataTable> CharacterTable = nullptr;

	/** Row struct FStoryLineRow. Falls back to the project setting when unset. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Scene")
	TObjectPtr<UDataTable> DialogueTable = nullptr;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Scene")
	FName SceneId;

	/** BP subclass of UStoryDialogueWidget. Falls back to the project setting when unset. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Scene")
	TSubclassOf<UStoryDialogueWidget> DialogueWidgetClass;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Scene")
	TObjectPtr<USoundBase> OpeningSound = nullptr;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Scene")
	bool bTakeUIInput = true;

	/** What the input mode goes back to when the scene ends. See EStoryRestoreInputMode. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Scene", meta = (EditCondition = "bTakeUIInput"))
	EStoryRestoreInputMode RestoreInputMode = EStoryRestoreInputMode::Auto;

	/** Hold the player still while the scene is on screen. See FStoryScenePlayRequest. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Scene")
	bool bBlockPlayerMovement = true;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Scene")
	bool bPauseGame = false;

	/** Hard cap on how long the widget may stay up. <= 0 means no cap. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Scene", meta = (ClampMin = "0.0"))
	float MaxLifetimeSeconds = 0.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Scene", meta = (ClampMin = "0"))
	int32 ZOrder = 100;

	// -- Camera ---------------------------------------------------------------------------------

	/**
	 * Use this trigger's own camera setup instead of the project default (Project Settings ->
	 * Plugins -> Story Module). Off means the project decides, which is what keeps a trigger that
	 * only names a SceneId from switching off a camera the project turned on.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Camera")
	bool bOverrideCameraSettings = false;

	/**
	 * Only read when bOverrideCameraSettings is set. Replicated to every client on a Shared scene,
	 * because each machine frames the conversation with its own camera.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Camera", meta = (EditCondition = "bOverrideCameraSettings"))
	FStoryCameraSettings CameraSettings;

	/**
	 * Shared (default) runs one conversation for the whole session: the server owns the progress,
	 * every client sees the same line, and any of them can advance it. In a standalone game the
	 * local player simply is the authority, so this costs nothing there.
	 *
	 * Local gives each machine its own private copy of the scene instead.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Scene")
	EStorySyncMode SyncMode = EStorySyncMode::Shared;

	// -- Filtering -----------------------------------------------------------------------------

	/** Only actors of this class trigger. Null accepts any class. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Filter")
	TSubclassOf<AActor> AcceptedActorClass;

	/** Only actors carrying this tag trigger. None accepts any actor. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Filter")
	FName RequiredActorTag;

	/** Only the actor currently possessed/viewed by the local player triggers. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Filter")
	bool bOnlyLocalPlayerPawn = true;

	/** Disable the trigger after the first successful fire. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Filter")
	bool bTriggerOnce = true;

	/** Skip when the director already recorded this SceneId as played. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Filter")
	bool bSkipIfAlreadyPlayed = false;

	/** Ignore repeat overlaps for this many seconds. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Filter", meta = (ClampMin = "0.0"))
	float RetriggerCooldownSeconds = 2.f;

	/**
	 * Opt in to also firing for an actor that is ALREADY inside the box when the level opens.
	 *
	 * Off by default: a story normally starts because someone walked into the trigger, and a
	 * conversation that opens over the loading screen is rarely what you want. Turn it on for a
	 * box drawn around the player start - that case cannot work through OnComponentBeginOverlap,
	 * because the pawn's overlap is generated while it spawns, before BeginPlay binds the
	 * delegate. The check is then retried for a moment, since the pawn does not exist yet on
	 * the first frame.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Filter")
	bool bTriggerIfAlreadyInside = false;

	/** How long to keep looking for an actor already inside the box. Only used by the flag above. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Filter", meta = (ClampMin = "0.0", ClampMax = "30.0", EditCondition = "bTriggerIfAlreadyInside"))
	float InitialOverlapGraceSeconds = 3.f;

	UPROPERTY(VisibleInstanceOnly, BlueprintReadOnly, Category = "Story")
	bool bHasTriggered = false;

private:
	bool PassesFilter(const AActor* OtherActor) const;

	/**
	 * Everything except "is this the right actor": once-only, the cooldown, the already-played
	 * check and the still-running-our-scene wait. Shared by the overlap callback and the
	 * initial-overlap poll, because the poll used to reach TriggerStory without any of them and
	 * would happily replay a scene a save game had already recorded as finished.
	 *
	 * Not const: it clears a stale bWaitingForOurScene when the director turns out to be idle.
	 */
	bool PassesTriggerGates();

	/** Polls the box for an actor that was already inside it when play started. */
	void CheckInitialOverlap();

	FTimerHandle InitialOverlapTimer;

	/** World time at which the initial-overlap poll gives up. */
	float InitialOverlapDeadline = 0.f;

	float LastTriggerTime = -1000.f;

	/** Set while our scene is on screen, so the finished delegate can be attributed to us. */
	bool bWaitingForOurScene = false;
};
