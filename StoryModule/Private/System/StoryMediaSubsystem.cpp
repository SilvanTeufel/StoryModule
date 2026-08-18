// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#include "System/StoryMediaSubsystem.h"

#include "Components/AudioComponent.h"
#include "Components/SynthComponent.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "GameFramework/Actor.h"
#include "Materials/MaterialParameterCollection.h"
#include "Materials/MaterialParameterCollectionInstance.h"
#include "MediaPlayer.h"
#include "MediaSoundComponent.h"
#include "MediaSource.h"
#include "Settings/StoryModuleSettings.h"
#include "StoryLog.h"

UStoryMediaSubsystem* UStoryMediaSubsystem::Get(const UObject* WorldContext)
{
	if (!WorldContext)
	{
		return nullptr;
	}

	const UWorld* World = GEngine ? GEngine->GetWorldFromContextObject(WorldContext, EGetWorldErrorMode::ReturnNull) : nullptr;

	return World ? World->GetSubsystem<UStoryMediaSubsystem>() : nullptr;
}

bool UStoryMediaSubsystem::ShouldCreateSubsystem(UObject* Outer) const
{
	if (!Super::ShouldCreateSubsystem(Outer))
	{
		return false;
	}

	const UWorld* World = Cast<UWorld>(Outer);

	return World && World->GetNetMode() != NM_DedicatedServer;
}

void UStoryMediaSubsystem::Deinitialize()
{
	// Hard, not faded: the world is going away and there is nothing left to fade in front of.
	if (Player)
	{
		Player->OnMediaOpened.RemoveAll(this);
		Player->OnMediaOpenFailed.RemoveAll(this);
		Player->OnEndReached.RemoveAll(this);
		Player->Close();
	}

	// The collection instance belongs to the world and outlives this call by a hair; a fade left
	// standing at 1 would greet the next scene in this world with a frozen frame of the last clip.
	CurrentOpacity = 0.f;
	TargetOpacity = 0.f;
	PublishParameters();

	if (SoundActor)
	{
		SoundActor->Destroy();
	}

	// The world is going away, but the components might outlive this by a frame; handing the
	// volume back costs nothing and a level left permanently ducked is a bug nobody would trace.
	for (const FStoryDuckedAudio& Entry : DuckedAudio)
	{
		if (UAudioComponent* Component = Entry.Component.Get())
		{
			Component->SetVolumeMultiplier(Entry.OriginalVolume);
			Component->SetPaused(false);
		}
	}

	DuckedAudio.Reset();
	bDuckedAudioPaused = false;

	SoundComponent = nullptr;
	SoundActor = nullptr;
	CurrentMedia = nullptr;
	Player = nullptr;
	bMediaWanted = false;
	bOpenPending = false;

	Super::Deinitialize();
}

TStatId UStoryMediaSubsystem::GetStatId() const
{
	RETURN_QUICK_DECLARE_CYCLE_STAT(UStoryMediaSubsystem, STATGROUP_Tickables);
}

// ---------------------------------------------------------------------------------------------
// Playback
// ---------------------------------------------------------------------------------------------

UMediaPlayer* UStoryMediaSubsystem::GetMediaPlayer()
{
	if (Player)
	{
		return Player;
	}

	const UStoryModuleSettings* Settings = UStoryModuleSettings::Get();

	if (Settings && !Settings->MediaPlayer.IsNull())
	{
		Player = Settings->MediaPlayer.LoadSynchronous();
	}

	if (!Player)
	{
		// Still worth having: BP can bind its own MediaTexture to this one and everything below
		// keeps working. What it cannot do is guess which texture the project's materials sample,
		// so a project that never set the asset gets a working player nobody is looking at.
		Player = NewObject<UMediaPlayer>(this, NAME_None, RF_Transient);

		if (!bWarnedAboutMissingPlayer)
		{
			bWarnedAboutMissingPlayer = true;

			UE_LOG(LogStory, Warning,
				TEXT("StoryMedia: no MediaPlayer asset in Project Settings -> Plugins -> Story Module. ")
				TEXT("Clips will decode into a throwaway player that no MediaTexture is bound to, so nothing will be visible."));
		}
	}

	if (Player)
	{
		// Rebound rather than added to: this runs again for a player that was already wired up
		// when the settings asset failed to load once, and two bindings would report every clip
		// twice - including its end, which is what a waiting line listens for.
		Player->OnMediaOpened.RemoveAll(this);
		Player->OnMediaOpenFailed.RemoveAll(this);
		Player->OnEndReached.RemoveAll(this);

		Player->OnMediaOpened.AddDynamic(this, &UStoryMediaSubsystem::HandleMediaOpened);
		Player->OnMediaOpenFailed.AddDynamic(this, &UStoryMediaSubsystem::HandleMediaOpenFailed);
		Player->OnEndReached.AddDynamic(this, &UStoryMediaSubsystem::HandleEndReached);

		// The seek and the rate have to land after the tracks exist, which is what HandleMediaOpened
		// is for. Letting the player start on its own would run the first frames at the wrong rate
		// and from the wrong place.
		Player->PlayOnOpen = false;
	}

	return Player;
}

void UStoryMediaSubsystem::ApplyCue(const FStoryMediaCue& Cue)
{
	switch (Cue.Action)
	{
	case EStoryMediaAction::None:
		break;

	case EStoryMediaAction::Play:
		{
			// Synchronous on purpose. An async load would put the clip on screen some frames after
			// the line that asked for it, and a table has no way to say "start loading two lines
			// early" - the soft pointer is there to keep unplayed clips out of memory, not to make
			// the start of this one a race.
			UMediaSource* Media = Cue.Media.LoadSynchronous();

			if (!Media)
			{
				UE_LOG(LogStory, Warning, TEXT("StoryMedia: a line asks to play '%s', which did not load."),
					*Cue.Media.ToString());
				return;
			}

			PlayMedia(Media, Cue);
		}
		break;

	case EStoryMediaAction::Stop:
		StopMedia(Cue.FadeOutSeconds);
		break;

	case EStoryMediaAction::Pause:
		PauseMedia();
		break;

	case EStoryMediaAction::Resume:
		ResumeMedia();
		break;
	}
}

void UStoryMediaSubsystem::PlayMedia(UMediaSource* Media, const FStoryMediaCue& Cue)
{
	if (!Media)
	{
		return;
	}

	UMediaPlayer* MediaPlayer = GetMediaPlayer();

	if (!MediaPlayer)
	{
		return;
	}

	// Whatever was running is over as far as anybody waiting on it is concerned, and it has to be
	// said before the new clip claims bMediaWanted - otherwise the end of the old one would be
	// reported as the end of the new one and release a line that had only just started waiting.
	if (bMediaWanted)
	{
		FinishMedia(0.f);
	}

	CurrentMedia = Media;
	CurrentCue = Cue;
	bMediaWanted = true;
	bOpenPending = true;

	MediaPlayer->SetLooping(Cue.bLoop);

	if (Cue.Volume > 0.f)
	{
		EnsureSoundComponent();
	}

	if (SoundComponent)
	{
		SoundComponent->SetVolumeMultiplier(FMath::Clamp(Cue.Volume, 0.f, 1.f));
	}

	CollectDuckedAudio(Cue.DuckAudioTag);

	if (!MediaPlayer->OpenSource(Media))
	{
		UE_LOG(LogStory, Warning, TEXT("StoryMedia: '%s' could not be opened."), *Media->GetName());

		bOpenPending = false;
		FinishMedia(0.f);
		return;
	}

	// The fade starts here rather than in HandleMediaOpened, so a clip that takes a moment to open
	// is already coming up as it arrives instead of popping in at full strength.
	TargetOpacity = FMath::Clamp(Cue.Opacity, 0.f, 1.f);
	FadeSpeed = Cue.FadeInSeconds > 0.f ? (1.f / Cue.FadeInSeconds) : 0.f;
}

void UStoryMediaSubsystem::StopMedia(float FadeOutSeconds)
{
	if (!bMediaWanted && CurrentOpacity <= 0.f)
	{
		return;
	}

	FinishMedia(FadeOutSeconds < 0.f ? CurrentCue.FadeOutSeconds : FadeOutSeconds);
}

void UStoryMediaSubsystem::PauseMedia()
{
	if (Player && Player->CanPause())
	{
		Player->Pause();
	}
}

void UStoryMediaSubsystem::ResumeMedia()
{
	if (Player && Player->IsPaused())
	{
		Player->Play();
	}
}

bool UStoryMediaSubsystem::IsMediaPlaying() const
{
	return Player && Player->IsPlaying();
}

void UStoryMediaSubsystem::FinishMedia(float FadeOutSeconds)
{
	const bool bWasWanted = bMediaWanted;

	bMediaWanted = false;
	bOpenPending = false;

	TargetOpacity = 0.f;
	FadeSpeed = FadeOutSeconds > 0.f ? (1.f / FadeOutSeconds) : 0.f;

	// Closed by the fade in Tick, not here: a player closed while the surface still shows it goes
	// black on the spot, and the whole point of the fade out is that it does not.
	if (FadeOutSeconds <= 0.f)
	{
		CurrentOpacity = 0.f;

		if (Player)
		{
			Player->Close();
		}

		CurrentMedia = nullptr;
	}

	if (bWasWanted)
	{
		OnMediaEnded.Broadcast();
	}
}

void UStoryMediaSubsystem::Tick(float DeltaTime)
{
	Super::Tick(DeltaTime);

	if (CurrentOpacity != TargetOpacity)
	{
		if (FadeSpeed <= 0.f)
		{
			CurrentOpacity = TargetOpacity;
		}
		else
		{
			const float Step = FadeSpeed * DeltaTime;
			CurrentOpacity = FMath::Abs(TargetOpacity - CurrentOpacity) <= Step
				? TargetOpacity
				: CurrentOpacity + FMath::Sign(TargetOpacity - CurrentOpacity) * Step;
		}
	}

	// The fade out is what holds the decoder open past the end of the clip; once it is at zero
	// there is nothing left on screen and the player can go. Outside the fade branch on purpose:
	// a clip stopped before it ever faded up arrives here with the fade already at its target.
	if (!bMediaWanted && CurrentOpacity <= 0.f && Player && !Player->IsClosed())
	{
		Player->Close();
		CurrentMedia = nullptr;
	}

	if (PlayGuardSeconds > 0.f)
	{
		PlayGuardSeconds = FMath::Max(0.f, PlayGuardSeconds - DeltaTime);
	}

	// A clip can also end without OnEndReached: a decoder that hits an error mid-file simply stops.
	// Behind a grace period because a player is not playing yet for the first frames after Play()
	// either, and a clip declared finished before its first frame would take the line waiting on
	// it with it.
	if (bMediaWanted && !bOpenPending && PlayGuardSeconds <= 0.f && Player
		&& !Player->IsPlaying() && !Player->IsPaused() && !Player->IsBuffering() && !Player->IsPreparing())
	{
		FinishMedia(CurrentCue.FadeOutSeconds);
	}

	ApplyDuckedAudio();
	PublishParameters();
}

// ---------------------------------------------------------------------------------------------
// Player callbacks
// ---------------------------------------------------------------------------------------------

void UStoryMediaSubsystem::HandleMediaOpened(FString OpenedUrl)
{
	bOpenPending = false;

	if (!Player || !bMediaWanted)
	{
		return;
	}

	if (CurrentCue.StartSeconds > 0.f)
	{
		Player->Seek(FTimespan::FromSeconds(CurrentCue.StartSeconds));
	}

	Player->Play();

	// See the fallback in Tick: the player takes a few frames to report that it is playing.
	PlayGuardSeconds = 1.f;

	if (!FMath::IsNearlyEqual(CurrentCue.Rate, 1.f))
	{
		Player->SetRate(CurrentCue.Rate);
	}

	OnMediaStarted.Broadcast(CurrentMedia);
}

void UStoryMediaSubsystem::HandleMediaOpenFailed(FString FailedUrl)
{
	UE_LOG(LogStory, Warning, TEXT("StoryMedia: failed to open '%s'."), *FailedUrl);

	bOpenPending = false;
	FinishMedia(0.f);
}

void UStoryMediaSubsystem::HandleEndReached()
{
	// A looping clip reaches the end of the file on every pass. It is not over until somebody stops it.
	if (CurrentCue.bLoop)
	{
		return;
	}

	FinishMedia(CurrentCue.FadeOutSeconds);
}

// ---------------------------------------------------------------------------------------------
// Plumbing
// ---------------------------------------------------------------------------------------------

void UStoryMediaSubsystem::PublishParameters()
{
	const UStoryModuleSettings* Settings = UStoryModuleSettings::Get();

	if (!Settings || Settings->MediaParameterCollection.IsNull())
	{
		return;
	}

	const float PlayingValue = bMediaWanted ? 1.f : 0.f;

	if (FMath::IsNearlyEqual(PublishedOpacity, CurrentOpacity) && FMath::IsNearlyEqual(PublishedPlaying, PlayingValue))
	{
		return;
	}

	UWorld* World = GetWorld();
	UMaterialParameterCollection* Collection = Settings->MediaParameterCollection.LoadSynchronous();

	if (!World || !Collection)
	{
		return;
	}

	UMaterialParameterCollectionInstance* Instance = World->GetParameterCollectionInstance(Collection);

	if (!Instance)
	{
		return;
	}

	if (!Settings->MediaOpacityParameter.IsNone())
	{
		Instance->SetScalarParameterValue(Settings->MediaOpacityParameter, CurrentOpacity);
	}

	if (!Settings->MediaPlayingParameter.IsNone())
	{
		Instance->SetScalarParameterValue(Settings->MediaPlayingParameter, PlayingValue);
	}

	PublishedOpacity = CurrentOpacity;
	PublishedPlaying = PlayingValue;
}

void UStoryMediaSubsystem::CollectDuckedAudio(FName Tag)
{
	// Whatever the last clip held down has already been handed back by the time a new one opens;
	// starting from empty is what stops a second clip from recording the ducked level as original.
	DuckedAudio.Reset();
	bDuckedAudioPaused = false;

	if (Tag.IsNone())
	{
		return;
	}

	UWorld* World = GetWorld();

	if (!World)
	{
		return;
	}

	for (TActorIterator<AActor> It(World); It; ++It)
	{
		if (!It->ActorHasTag(Tag))
		{
			continue;
		}

		TArray<UAudioComponent*> Components;
		It->GetComponents<UAudioComponent>(Components);

		for (UAudioComponent* Component : Components)
		{
			if (Component)
			{
				DuckedAudio.Add({ Component, Component->VolumeMultiplier });
			}
		}
	}

	if (DuckedAudio.Num() == 0)
	{
		UE_LOG(LogStory, Warning,
			TEXT("StoryMedia: nothing tagged '%s' has an audio component to duck."), *Tag.ToString());
	}
}

void UStoryMediaSubsystem::ApplyDuckedAudio()
{
	if (DuckedAudio.Num() == 0)
	{
		return;
	}

	// Normalised against the cue's own target, so a clip that only fades up to half opacity still
	// ducks the music all the way down rather than to half of it.
	const float Target = FMath::Max(CurrentCue.Opacity, UE_KINDA_SMALL_NUMBER);
	const float Alpha = FMath::Clamp(CurrentOpacity / Target, 0.f, 1.f);
	const float Duck = FMath::Clamp(CurrentCue.DuckVolume, 0.f, 1.f);

	for (const FStoryDuckedAudio& Entry : DuckedAudio)
	{
		if (UAudioComponent* Component = Entry.Component.Get())
		{
			Component->SetVolumeMultiplier(FMath::Lerp(Entry.OriginalVolume,
				Entry.OriginalVolume * Duck, Alpha));
		}
	}

	// Only once the fade has actually arrived, so the music is already inaudible when it stops -
	// a pause on the way down would cut it off mid-note, which is the thing the fade is for.
	const bool bWantPaused = CurrentCue.bPauseDuckedAudio && bMediaWanted
		&& Alpha >= 1.f - UE_KINDA_SMALL_NUMBER;

	// On the transition only. SetPaused posts an audio-thread command; every frame of a two-minute
	// clip is a lot of them to post for no change.
	if (bWantPaused != bDuckedAudioPaused)
	{
		bDuckedAudioPaused = bWantPaused;

		for (const FStoryDuckedAudio& Entry : DuckedAudio)
		{
			if (UAudioComponent* Component = Entry.Component.Get())
			{
				Component->SetPaused(bWantPaused);
			}
		}
	}

	// Released only once the fade is fully out, not when the clip ends: the fade out is the music
	// coming back, and dropping the list at the end of the clip would restore it in one step.
	if (!bMediaWanted && CurrentOpacity <= 0.f)
	{
		for (const FStoryDuckedAudio& Entry : DuckedAudio)
		{
			if (UAudioComponent* Component = Entry.Component.Get())
			{
				Component->SetVolumeMultiplier(Entry.OriginalVolume);
			}
		}

		DuckedAudio.Reset();
	}
}

void UStoryMediaSubsystem::EnsureSoundComponent()
{
	const UStoryModuleSettings* Settings = UStoryModuleSettings::Get();

	if (Settings && !Settings->bPlayMediaAudio)
	{
		return;
	}

	if (SoundComponent)
	{
		return;
	}

	UWorld* World = GetWorld();
	UMediaPlayer* MediaPlayer = GetMediaPlayer();

	if (!World || !MediaPlayer)
	{
		return;
	}

	FActorSpawnParameters SpawnParams;
	SpawnParams.ObjectFlags |= RF_Transient;
	SpawnParams.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;

	SoundActor = World->SpawnActor<AActor>(AActor::StaticClass(), FTransform::Identity, SpawnParams);

	if (!SoundActor)
	{
		return;
	}

#if WITH_EDITOR
	SoundActor->SetActorLabel(TEXT("StoryMediaAudio"));
#endif

	SoundComponent = NewObject<UMediaSoundComponent>(SoundActor, TEXT("StoryMediaSound"));

	// A clip's soundtrack is score, not something in the room: spatialising it would pan the teaser
	// according to where an invisible actor happens to sit, and pause it with the game underneath.
	SoundComponent->bAllowSpatialization = false;
	SoundComponent->bIsUISound = true;
	SoundComponent->SetMediaPlayer(MediaPlayer);

	SoundActor->SetRootComponent(SoundComponent);
	SoundComponent->RegisterComponent();

	// USynthComponent does not auto-activate (its constructor clears bAutoActivate), and an
	// unactivated one is silent.
	SoundComponent->Activate(true);
}
