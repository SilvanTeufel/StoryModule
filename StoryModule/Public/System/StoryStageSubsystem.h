// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Engine/TimerHandle.h"
#include "Subsystems/WorldSubsystem.h"
#include "Data/StoryStageTypes.h"
#include "StoryStageSubsystem.generated.h"

class AActor;
class APlayerController;
class AStoryAvatarActor;
class AStoryCameraActor;

/**
 * The level half of a conversation: which characters stand where, and what the camera does about it.
 *
 * A world subsystem rather than a game-instance one on purpose. Everything it holds - avatars, the
 * spawned camera, the view target it has to give back - belongs to one world, and a level change
 * has to take all of it with the world rather than leave a registry full of stale actors behind.
 *
 * The camera is deliberately reference-counted by nothing: BeginStoryCamera is idempotent for the
 * same owner and EndStoryCamera is safe to call from every teardown path there is, which is what
 * the director does. Ending it does not destroy the camera on the spot - it hands the view target
 * back with a blend and then collects the actor - and a Begin that lands during that blend simply
 * takes the same camera back, so two scenes queued behind each other do not flick through the
 * gameplay camera for a frame.
 */
UCLASS()
class STORYMODULE_API UStoryStageSubsystem : public UWorldSubsystem
{
	GENERATED_BODY()

public:
	/** Null on a world that has no game instance, and on a dedicated server world. */
	static UStoryStageSubsystem* Get(const UObject* WorldContext);

	/**
	 * Never on a dedicated server. Everything here is a widget, a material instance or a camera -
	 * none of which exist on a machine with no viewport - and a null subsystem is what makes the
	 * avatars skip their own setup rather than each having to know where they are running.
	 */
	virtual bool ShouldCreateSubsystem(UObject* Outer) const override;

	virtual void Deinitialize() override;

	// -- Avatar registry -------------------------------------------------------------------------

	/** Called by AStoryAvatarActor::BeginPlay. Ignores avatars with no SpeakerId. */
	void RegisterAvatar(AStoryAvatarActor* Avatar);

	void UnregisterAvatar(AStoryAvatarActor* Avatar);

	/** The avatar standing in for a speaker, or null when that character has no body in the level. */
	UFUNCTION(BlueprintPure, Category = "Story|Stage")
	AStoryAvatarActor* FindAvatar(FName InSpeakerId) const;

	UFUNCTION(BlueprintPure, Category = "Story|Stage")
	bool HasAvatar(FName InSpeakerId) const;

	/** Every registered avatar, for BP that wants to pose or hide them itself. */
	UFUNCTION(BlueprintPure, Category = "Story|Stage")
	TArray<AStoryAvatarActor*> GetAvatars() const;

	// -- Camera ----------------------------------------------------------------------------------

	/**
	 * Take the view target for the duration of a scene. Does nothing when Settings.bEnabled is off,
	 * on a dedicated server, or when no local player controller exists yet.
	 *
	 * Owner is whoever asked - normally the director subsystem. It is only used to make EndStoryCamera
	 * idempotent: an end from something that never started it is ignored.
	 */
	void BeginStoryCamera(UObject* Owner, const FStoryCameraSettings& InSettings, APlayerController* PC);

	/**
	 * Hand the view target back. Safe from every teardown path, including ones that run while the
	 * world is already going away, and safe to call twice.
	 */
	void EndStoryCamera(UObject* Owner);

	/** Frame this speaker. None (a narrator line) holds the framing the camera already has. */
	UFUNCTION(BlueprintCallable, Category = "Story|Stage")
	void FocusOnSpeaker(FName InSpeakerId);

	/**
	 * Frame this actor until the override is cleared, whoever is speaking.
	 *
	 * For the stretch of a scene that is not about a face - a video playing on something in the
	 * level, a ship arriving. FocusOnSpeaker is ignored while it is set rather than fighting it:
	 * every line change calls that, and an override the next line silently undid would be no
	 * override at all.
	 */
	UFUNCTION(BlueprintCallable, Category = "Story|Stage")
	void SetCameraFocusOverride(AActor* Target);

	/** Hands the framing back to the current speaker. Safe when nothing was overridden. */
	UFUNCTION(BlueprintCallable, Category = "Story|Stage")
	void ClearCameraFocusOverride();

	UFUNCTION(BlueprintPure, Category = "Story|Stage")
	bool HasCameraFocusOverride() const { return bFocusOverridden; }

	/** First actor in the world carrying this tag, or null. Empty tags never match. */
	UFUNCTION(BlueprintPure, Category = "Story|Stage")
	AActor* FindTaggedActor(FName Tag) const;

	/**
	 * Hand the mouse back to the scene: while this is set the camera stops letting the player
	 * deflect the shot and eases whatever deflection is on it back out. The dialogue widget sets it
	 * for as long as a minigame or a choice prompt owns the cursor.
	 */
	UFUNCTION(BlueprintCallable, Category = "Story|Stage")
	void SetCameraMouseSuppressed(bool bSuppressed);

	UFUNCTION(BlueprintPure, Category = "Story|Stage")
	AStoryCameraActor* GetStoryCamera() const;

	UFUNCTION(BlueprintPure, Category = "Story|Stage")
	bool IsStoryCameraActive() const;

private:
	/** The deferred half of EndStoryCamera: blend back, then collect the actor. */
	void ReleaseCamera();

	/** Destroys the camera actor once the blend back has had time to finish. */
	void DestroyCamera();

	/**
	 * Weak, and keyed by SpeakerId. Two avatars claiming the same character is a level mistake, not
	 * a supported layout: the first one registered wins and the second is called out in the log.
	 */
	TMap<FName, TWeakObjectPtr<AStoryAvatarActor>> Avatars;

	UPROPERTY(Transient)
	TObjectPtr<AStoryCameraActor> StoryCamera = nullptr;

	/** What the game was looking through before the scene. Weak: it may not survive the scene. */
	TWeakObjectPtr<AActor> PreviousViewTarget;

	TWeakObjectPtr<APlayerController> CameraController;

	/** Whoever called BeginStoryCamera; see the parameter's comment. */
	TWeakObjectPtr<UObject> CameraOwner;

	FStoryCameraSettings CameraSettings;

	/** See SetCameraMouseSuppressed. Kept here so it survives a camera being rebuilt mid-scene. */
	bool bMouseSuppressed = false;

	/**
	 * See SetCameraFocusOverride. Weak: it is an actor somebody placed in the level, and a level
	 * that unloads it mid-scene must not keep the camera staring at a dangling pointer.
	 */
	TWeakObjectPtr<AActor> FocusOverride;

	/** Whether an override is in force. See ClearCameraFocusOverride for why this is not the pointer. */
	bool bFocusOverridden = false;

	/** Whoever spoke last, so clearing the override can hand the framing straight back. */
	FName LastFocusSpeaker;

	/**
	 * The shot the override was taken from. Clearing it drives the rig back here rather than
	 * re-framing the speaker from wherever the override left the camera - see
	 * AStoryCameraActor::ReturnToPose for why those are not the same thing.
	 */
	FVector PreOverrideLocation = FVector::ZeroVector;
	FRotator PreOverrideRotation = FRotator::ZeroRotator;
	bool bHasPreOverridePose = false;

	/** Next-tick handle for the deferred release, and the blend-out handle for the destroy. */
	FTimerHandle ReleaseTimer;
	FTimerHandle DestroyTimer;
};
