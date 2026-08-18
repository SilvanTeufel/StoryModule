// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Subsystems/WorldSubsystem.h"
#include "Data/StoryTypes.h"
#include "StoryMediaSubsystem.generated.h"

class AActor;
class UAudioComponent;
class UMediaPlayer;
class UMediaSoundComponent;
class UMediaSource;

DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(FOnStoryMediaStarted, UMediaSource*, Media);
DECLARE_DYNAMIC_MULTICAST_DELEGATE(FOnStoryMediaEnded);

/**
 * The one film surface a conversation can drive.
 *
 * It owns a UMediaPlayer, opens the clips a line asks for, paces the fade in and out and reports
 * when a clip is over. What it deliberately does not own is the picture: nothing here knows about
 * spheres, screens or materials. A project points a MediaTexture at the same MediaPlayer, samples
 * it wherever it likes, and reads the fade out of a Material Parameter Collection - because a
 * material cannot be reached from C++ that has no handle on it, and a collection is the only
 * channel that needs none.
 *
 * Both the player and the collection are named in Project Settings -> Plugins -> Story Module.
 * Neither is required: with an empty MediaPlayer setting the subsystem makes a transient one, so
 * BP can still bind its own texture to it, and with no collection the fade is simply not published
 * anywhere. A scene whose settings are blank plays no video and logs why, once.
 *
 * A world subsystem rather than a game-instance one, for the same reason the stage is: the sound
 * component it spawns is an actor, and an actor has to go when the world does.
 */
UCLASS()
class STORYMODULE_API UStoryMediaSubsystem : public UTickableWorldSubsystem
{
	GENERATED_BODY()

public:
	/** Null on a dedicated server and on a world with no game instance. */
	static UStoryMediaSubsystem* Get(const UObject* WorldContext);

	/** Never on a dedicated server: there is no decoder, no viewport and nothing to show. */
	virtual bool ShouldCreateSubsystem(UObject* Outer) const override;

	virtual void Deinitialize() override;

	// -- FTickableGameObject ---------------------------------------------------------------------

	virtual void Tick(float DeltaTime) override;
	virtual TStatId GetStatId() const override;

	/**
	 * A scene may pause the game (FStoryScenePlayRequest::bPauseGame) and the clip it is playing
	 * has to keep running through that, exactly like the story camera does. The media player itself
	 * decodes on its own thread regardless; what would freeze is this fade.
	 */
	virtual bool IsTickableWhenPaused() const override { return true; }

	// -- Playback --------------------------------------------------------------------------------

	/** Runs one row's cue. A cue with Action = Nothing does nothing at all. */
	UFUNCTION(BlueprintCallable, Category = "Story|Media")
	void ApplyCue(const FStoryMediaCue& Cue);

	/** Opens and plays a clip with the cue's settings. Replaces whatever was on screen. */
	UFUNCTION(BlueprintCallable, Category = "Story|Media")
	void PlayMedia(UMediaSource* Media, const FStoryMediaCue& Cue);

	/** Fades out over FadeOutSeconds, then closes. A negative value uses the running cue's. */
	UFUNCTION(BlueprintCallable, Category = "Story|Media")
	void StopMedia(float FadeOutSeconds = -1.f);

	UFUNCTION(BlueprintCallable, Category = "Story|Media")
	void PauseMedia();

	UFUNCTION(BlueprintCallable, Category = "Story|Media")
	void ResumeMedia();

	/**
	 * True from the moment a clip is asked for until it ends, fails to open or is stopped -
	 * including the time spent opening it, which is what a line waiting on the clip has to wait
	 * through as well.
	 */
	UFUNCTION(BlueprintPure, Category = "Story|Media")
	bool IsMediaBusy() const { return bMediaWanted; }

	UFUNCTION(BlueprintPure, Category = "Story|Media")
	bool IsMediaPlaying() const;

	/** Where the fade currently sits. Same number the collection parameter is given. */
	UFUNCTION(BlueprintPure, Category = "Story|Media")
	float GetMediaOpacity() const { return CurrentOpacity; }

	/** The player the clips run on. Bind a MediaTexture to this one, or set it in the settings. */
	UFUNCTION(BlueprintPure, Category = "Story|Media")
	UMediaPlayer* GetMediaPlayer();

	// -- Delegates -------------------------------------------------------------------------------

	UPROPERTY(BlueprintAssignable, Category = "Story|Media")
	FOnStoryMediaStarted OnMediaStarted;

	/** Fires on a clean end, on a failure to open and on a stop. Never twice for one clip. */
	UPROPERTY(BlueprintAssignable, Category = "Story|Media")
	FOnStoryMediaEnded OnMediaEnded;

private:
	UFUNCTION()
	void HandleMediaOpened(FString OpenedUrl);

	UFUNCTION()
	void HandleMediaOpenFailed(FString FailedUrl);

	UFUNCTION()
	void HandleEndReached();

	/** Ends the current clip: reports it once, and starts the fade back to nothing. */
	void FinishMedia(float FadeOutSeconds);

	/** Publishes CurrentOpacity (and the playing flag) into the configured collection. */
	void PublishParameters();

	/** Builds the audio path on demand. Nothing is spawned for a clip nobody can hear. */
	void EnsureSoundComponent();

	/** Collects the audio components a cue asked to duck, and remembers what they were set to. */
	void CollectDuckedAudio(FName Tag);

	/** Writes the current duck level onto them; hands the originals back once the fade is out. */
	void ApplyDuckedAudio();

	/**
	 * One music component held down for the length of a clip.
	 *
	 * The original multiplier is stored rather than assumed to be 1: a level that already turned
	 * its music down would otherwise get it handed back louder than it set it.
	 */
	struct FStoryDuckedAudio
	{
		TWeakObjectPtr<UAudioComponent> Component;
		float OriginalVolume = 1.f;
	};

	TArray<FStoryDuckedAudio> DuckedAudio;

	/** Whether the ducked audio is currently paused, so the call only happens on the transition. */
	bool bDuckedAudioPaused = false;

	UPROPERTY(Transient)
	TObjectPtr<UMediaPlayer> Player = nullptr;

	/** Owns the MediaSoundComponent. Spawned on the first clip, destroyed with the world. */
	UPROPERTY(Transient)
	TObjectPtr<AActor> SoundActor = nullptr;

	UPROPERTY(Transient)
	TObjectPtr<UMediaSoundComponent> SoundComponent = nullptr;

	/** The clip currently open, kept alive for the length of its playback. */
	UPROPERTY(Transient)
	TObjectPtr<UMediaSource> CurrentMedia = nullptr;

	/** Settings of the cue that opened CurrentMedia; the fade out and the seek come from here. */
	FStoryMediaCue CurrentCue;

	/** See IsMediaBusy. Cleared by exactly one place - FinishMedia. */
	bool bMediaWanted = false;

	/** Set between OpenSource and OnMediaOpened, so the seek/rate land once the tracks exist. */
	bool bOpenPending = false;

	float CurrentOpacity = 0.f;
	float TargetOpacity = 0.f;

	/** Opacity units per second. 0 means "arrive on the next write", i.e. a cut. */
	float FadeSpeed = 0.f;

	/**
	 * Counts down after Play(). The "it stopped without telling us" fallback in Tick is blind
	 * during it, because a player that has just been told to play is not playing yet either.
	 */
	float PlayGuardSeconds = 0.f;

	/** Last values pushed to the collection, so a settled fade stops writing every frame. */
	float PublishedOpacity = -1.f;
	float PublishedPlaying = -1.f;

	/** A project with no MediaPlayer configured is told once, not once per line. */
	bool bWarnedAboutMissingPlayer = false;
};
