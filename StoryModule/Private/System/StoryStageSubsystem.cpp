// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#include "System/StoryStageSubsystem.h"

#include "Actors/StoryAvatarActor.h"
#include "Camera/StoryCameraActor.h"
#include "Engine/Engine.h"
// GetNumLocalPlayers needs the complete UGameInstance, and the derived-to-base cast from the
// controller's pawn needs the complete APawn. A project build gets both through a neighbouring
// translation unit; a standalone plugin build does not.
#include "Engine/GameInstance.h"
#include "Engine/World.h"
#include "GameFramework/Pawn.h"
#include "GameFramework/PlayerController.h"
#include "Camera/PlayerCameraManager.h"
#include "StoryLog.h"
#include "EngineUtils.h"
#include "TimerManager.h"

namespace StoryStageLocal
{
	/**
	 * Grace between handing the view target back and collecting the camera actor. The blend still
	 * reads the outgoing view target's POV every frame, so destroying it mid-blend snaps the shot.
	 */
	constexpr float DestroyGraceSeconds = 0.35f;

	bool IsHeadlessWorld(const UWorld* World)
	{
		return World == nullptr || World->GetNetMode() == NM_DedicatedServer;
	}
}

UStoryStageSubsystem* UStoryStageSubsystem::Get(const UObject* WorldContext)
{
	if (!WorldContext || !GEngine)
	{
		return nullptr;
	}

	// ReturnNull rather than the asserting variants: BP can hand us a CDO or a stale object.
	UWorld* World = GEngine->GetWorldFromContextObject(WorldContext, EGetWorldErrorMode::ReturnNull);
	if (!World)
	{
		return nullptr;
	}

	return World->GetSubsystem<UStoryStageSubsystem>();
}

bool UStoryStageSubsystem::ShouldCreateSubsystem(UObject* Outer) const
{
	if (IsRunningDedicatedServer())
	{
		return false;
	}

	return Super::ShouldCreateSubsystem(Outer);
}

void UStoryStageSubsystem::Deinitialize()
{
	// The world is going away and will take the camera with it; what matters is that no timer
	// fires into a half-torn-down subsystem and that the registry does not outlive its actors.
	if (UWorld* World = GetWorld())
	{
		World->GetTimerManager().ClearTimer(ReleaseTimer);
		World->GetTimerManager().ClearTimer(DestroyTimer);
	}

	if (AStoryCameraActor* Camera = StoryCamera)
	{
		StoryCamera = nullptr;

		if (IsValid(Camera))
		{
			Camera->Destroy();
		}
	}

	Avatars.Reset();
	CameraOwner = nullptr;
	CameraController = nullptr;
	PreviousViewTarget = nullptr;

	Super::Deinitialize();
}

// ---------------------------------------------------------------------------------------------
// Registry
// ---------------------------------------------------------------------------------------------

void UStoryStageSubsystem::RegisterAvatar(AStoryAvatarActor* Avatar)
{
	if (!Avatar || Avatar->SpeakerId.IsNone())
	{
		if (Avatar)
		{
			UE_LOG(LogStory, Warning, TEXT("Story avatar '%s' has no SpeakerId and will never be used."),
				*Avatar->GetName());
		}

		return;
	}

	if (const TWeakObjectPtr<AStoryAvatarActor>* Existing = Avatars.Find(Avatar->SpeakerId))
	{
		// A stale entry from a previous instance of the same actor (level streaming, a re-run in
		// the editor) is simply replaced; a genuine duplicate is a level mistake worth naming.
		if (AStoryAvatarActor* Live = Existing->Get())
		{
			if (Live != Avatar)
			{
				UE_LOG(LogStory, Warning,
					TEXT("Story avatar '%s' claims speaker '%s', which '%s' already stands in for; the second one is ignored."),
					*Avatar->GetName(), *Avatar->SpeakerId.ToString(), *Live->GetName());
				return;
			}
		}
	}

	Avatars.Add(Avatar->SpeakerId, Avatar);
}

void UStoryStageSubsystem::UnregisterAvatar(AStoryAvatarActor* Avatar)
{
	if (!Avatar)
	{
		return;
	}

	// Removed by identity, not by id: a duplicate that lost the registration race must not be able
	// to unregister the avatar that won it.
	if (const TWeakObjectPtr<AStoryAvatarActor>* Existing = Avatars.Find(Avatar->SpeakerId))
	{
		if (Existing->Get() == Avatar)
		{
			Avatars.Remove(Avatar->SpeakerId);
		}
	}

	// The camera is deliberately not told. It holds its focus target weakly and simply keeps the
	// framing it had once the avatar is gone, which is what a character streamed out mid-scene
	// should look like - not a lurch back to some default.
}

AStoryAvatarActor* UStoryStageSubsystem::FindAvatar(FName InSpeakerId) const
{
	if (InSpeakerId.IsNone())
	{
		return nullptr;
	}

	if (const TWeakObjectPtr<AStoryAvatarActor>* Found = Avatars.Find(InSpeakerId))
	{
		return Found->Get();
	}

	return nullptr;
}

bool UStoryStageSubsystem::HasAvatar(FName InSpeakerId) const
{
	return FindAvatar(InSpeakerId) != nullptr;
}

TArray<AStoryAvatarActor*> UStoryStageSubsystem::GetAvatars() const
{
	TArray<AStoryAvatarActor*> Result;
	Result.Reserve(Avatars.Num());

	for (const TPair<FName, TWeakObjectPtr<AStoryAvatarActor>>& Pair : Avatars)
	{
		if (AStoryAvatarActor* Avatar = Pair.Value.Get())
		{
			Result.Add(Avatar);
		}
	}

	return Result;
}

// ---------------------------------------------------------------------------------------------
// Camera
// ---------------------------------------------------------------------------------------------

void UStoryStageSubsystem::BeginStoryCamera(UObject* Owner, const FStoryCameraSettings& InSettings, APlayerController* PC)
{
	UWorld* World = GetWorld();

	if (!InSettings.bEnabled || StoryStageLocal::IsHeadlessWorld(World))
	{
		return;
	}

	if (!PC)
	{
		PC = World->GetFirstPlayerController();
	}

	// Split screen is out of scope by construction: one story camera drives one view target, and
	// the second player would be taken along for a ride through a conversation framed for someone
	// else. A project that wants that can drive AStoryCameraActor itself.
	if (!PC || !PC->IsLocalController())
	{
		UE_LOG(LogStory, Verbose, TEXT("Story camera: no local player controller yet; the scene runs on the game's own camera."));
		return;
	}

	CameraSettings = InSettings;
	CameraOwner = Owner;

	// A release that was scheduled for this frame is cancelled rather than allowed to fire behind
	// the new scene's back. This is the queued-scene case: the director tears one scene down and
	// starts the next a tick later, and without this the camera would visibly snap back to gameplay
	// in between.
	if (World)
	{
		World->GetTimerManager().ClearTimer(ReleaseTimer);
		World->GetTimerManager().ClearTimer(DestroyTimer);
	}

	if (StoryCamera && IsValid(StoryCamera))
	{
		// Reusing the camera that is already up. Its rig pose is kept - the outgoing scene left it
		// framing something, and re-initialising would throw that away for no reason - but the new
		// scene's settings apply from here.
		StoryCamera->ApplySettings(CameraSettings);
		StoryCamera->SetMouseDeflectionSuppressed(bMouseSuppressed);
		CameraController = PC;

		if (PC->GetViewTarget() != StoryCamera)
		{
			PC->SetViewTargetWithBlend(StoryCamera, CameraSettings.BlendInSeconds, VTBlend_Cubic);
		}

		StoryCamera->SetOwnsViewTarget(true);

		return;
	}

	FActorSpawnParameters SpawnParams;
	SpawnParams.ObjectFlags |= RF_Transient;
	SpawnParams.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;

	AStoryCameraActor* Camera = World->SpawnActor<AStoryCameraActor>(AStoryCameraActor::StaticClass(),
		PC->PlayerCameraManager ? PC->PlayerCameraManager->GetCameraLocation() : FVector::ZeroVector,
		PC->PlayerCameraManager ? PC->PlayerCameraManager->GetCameraRotation() : FRotator::ZeroRotator,
		SpawnParams);

	if (!Camera)
	{
		UE_LOG(LogStory, Warning, TEXT("Story camera: SpawnActor failed; the scene runs on the game's own camera."));
		return;
	}

	StoryCamera = Camera;
	CameraController = PC;

	// Never a story camera. GetViewTarget hands back the pending target while a blend is running,
	// so a scene starting on top of one that is still blending out would cache the camera it is
	// about to destroy and "restore" the player into a dead actor.
	AActor* Current = PC->GetViewTarget();
	PreviousViewTarget = Cast<AStoryCameraActor>(Current) ? nullptr : Current;

	const UGameInstance* GameInstance = World->GetGameInstance();
	if (GameInstance && GameInstance->GetNumLocalPlayers() > 1)
	{
		// One story camera drives one view target. The second player would either keep the gameplay
		// camera through a conversation framed for somebody else, or - worse, if the scene pauses -
		// sit on a frozen one. Said out loud rather than half-supported.
		UE_LOG(LogStory, Warning,
			TEXT("Story camera: more than one local player. Only the first one's view is taken over; the others keep the game camera."));
	}

	// Snapped to the POV the player is already looking through, so the blend has nothing to cross.
	Camera->InitialiseFrom(PC, CameraSettings);
	Camera->SetMouseDeflectionSuppressed(bMouseSuppressed);

	// Note: nothing is done here about the camera manager not being updated on a paused frame.
	// The player controller's own bShouldPerformFullTickWhenPaused is protected with no setter, and
	// flipping it would re-enable the whole controller tick rather than just the camera - so the
	// story camera pumps the manager itself from its Tick instead. See AStoryCameraActor::Tick.

	PC->SetViewTargetWithBlend(Camera, CameraSettings.BlendInSeconds, VTBlend_Cubic);

	// A zero blend is a cut, and temporal effects have to be told so or the first frames smear
	// between two completely different views.
	if (CameraSettings.BlendInSeconds <= 0.f && PC->PlayerCameraManager)
	{
		PC->PlayerCameraManager->SetGameCameraCutThisFrame();
	}

	// Ab hier verteidigt die Kamera den Anspruch selbst; ein spaeter einwandernder Pawn wuerde ihn
	// sonst stillschweigend uebernehmen. Siehe AStoryCameraActor::SetOwnsViewTarget.
	Camera->SetOwnsViewTarget(true);

	UE_LOG(LogStory, Log, TEXT("Story camera took the view target (blend %.2fs)."), CameraSettings.BlendInSeconds);
}

void UStoryStageSubsystem::EndStoryCamera(UObject* Owner)
{
	if (!StoryCamera)
	{
		return;
	}

	// An end from something that never started it - a second teardown pass, a director whose scene
	// was preempted by the one that is on screen now - must not take the running camera away.
	if (Owner && CameraOwner.IsValid() && CameraOwner.Get() != Owner)
	{
		return;
	}

	UWorld* World = GetWorld();

	// Deferred by one tick on purpose. The director tears a scene down and starts the next one from
	// a next-tick timer, and a blend back issued in between would be visible as a lurch towards the
	// gameplay camera and straight back again. BeginStoryCamera cancels this timer.
	if (World && !World->bIsTearingDown)
	{
		World->GetTimerManager().SetTimer(ReleaseTimer, this, &UStoryStageSubsystem::ReleaseCamera, 0.001f, false);
		return;
	}

	ReleaseCamera();
}

void UStoryStageSubsystem::ReleaseCamera()
{
	AStoryCameraActor* Camera = StoryCamera;
	if (!Camera)
	{
		return;
	}

	Camera->ClearFocus();

	// And stop taking the mouse. The blend back to gameplay still runs through this camera, and a
	// player reaching for the mouse the moment the scene ends would swing the outgoing shot for the
	// length of it - the hand-back would read as the camera losing control rather than releasing.
	Camera->SetMouseDeflectionSuppressed(true);

	APlayerController* PC = CameraController.Get();
	UWorld* World = GetWorld();

	if (PC)
	{
		// The view target the game had before us, when it is still alive - a pawn can easily have
		// died during the conversation. Then the current pawn, then the controller itself, which
		// lets the game's own camera logic pick up again rather than leaving the player looking
		// through a corpse.
		AActor* Restore = PreviousViewTarget.Get();
		if (!IsValid(Restore))
		{
			Restore = PC->GetPawn();
		}
		if (!IsValid(Restore))
		{
			Restore = PC;
		}

		// Erst abmelden, dann zurueckgeben - sonst holt sich die Kamera die Sicht im naechsten
		// Tick gleich wieder und die Ausblende kaeme nie zustande.
		StoryCamera->SetOwnsViewTarget(false);

		PC->SetViewTargetWithBlend(Restore, CameraSettings.BlendOutSeconds, VTBlend_Cubic);
	}

	CameraOwner = nullptr;
	PreviousViewTarget = nullptr;

	// The actor has to outlive the blend: the camera manager keeps reading the outgoing view
	// target's POV until it is over, and a destroyed one is a hard cut.
	const float Grace = FMath::Max(CameraSettings.BlendOutSeconds, 0.f) + StoryStageLocal::DestroyGraceSeconds;

	if (World && !World->bIsTearingDown)
	{
		World->GetTimerManager().SetTimer(DestroyTimer, this, &UStoryStageSubsystem::DestroyCamera, Grace, false);
		return;
	}

	DestroyCamera();
}

void UStoryStageSubsystem::DestroyCamera()
{
	AStoryCameraActor* Camera = StoryCamera;
	StoryCamera = nullptr;
	CameraController = nullptr;

	if (Camera && IsValid(Camera))
	{
		Camera->Destroy();
	}
}

void UStoryStageSubsystem::FocusOnSpeaker(FName InSpeakerId)
{
	// Remembered even while overridden, so clearing the override can put the shot back on whoever
	// has been talking through it rather than on whoever happened to speak before it started.
	if (!InSpeakerId.IsNone())
	{
		LastFocusSpeaker = InSpeakerId;
	}

	if (!StoryCamera || bFocusOverridden)
	{
		return;
	}

	// A narrator line, or a character with no body in the level. Holding the framing is the honest
	// answer: there is nothing new to look at, and swinging back to a default would read as the
	// camera losing interest halfway through the scene.
	if (AStoryAvatarActor* Avatar = FindAvatar(InSpeakerId))
	{
		StoryCamera->SetFocusAvatar(Avatar);
	}
}

void UStoryStageSubsystem::SetCameraFocusOverride(AActor* Target)
{
	if (!Target)
	{
		ClearCameraFocusOverride();
		return;
	}

	// Captured before the rig is pushed anywhere, and only for the first override of a run: a
	// second one landing mid-shot must not record the shot the first one produced as "home".
	if (!bFocusOverridden && StoryCamera)
	{
		PreOverrideLocation = StoryCamera->GetRigLocation();
		PreOverrideRotation = StoryCamera->GetRigRotation();
		bHasPreOverridePose = true;
	}

	FocusOverride = Target;
	bFocusOverridden = true;

	// [FokusDiag] Siehe StoryDialogueWidget: eine fehlende StoryCamera schluckt den Schwenk hier
	// stumm, das musste sichtbar werden.
	UE_LOG(LogStory, Warning, TEXT("[FokusDiag] Override auf %s bei %s, Kamera=%d"),
		*Target->GetName(), *Target->GetActorLocation().ToCompactString(), StoryCamera ? 1 : 0);

	if (StoryCamera)
	{
		StoryCamera->SetFocusLocation(Target->GetActorLocation());
	}
}

void UStoryStageSubsystem::ClearCameraFocusOverride()
{
	// Keyed off the flag rather than off the pointer: an override whose actor was destroyed
	// mid-scene still has to hand the framing back, and a weak pointer that has gone null cannot
	// tell that apart from never having been set.
	if (!bFocusOverridden)
	{
		return;
	}

	bFocusOverridden = false;
	FocusOverride.Reset();

	// Straight back to the speaker rather than to nothing: the override is released mid-scene, and
	// a camera left holding the shot it was pushed into would spend the rest of the conversation
	// pointed at scenery. With nobody to go back to, the explicit point still has to go, or the
	// camera keeps framing it for the same reason.
	if (StoryCamera && !FindAvatar(LastFocusSpeaker))
	{
		StoryCamera->ClearFocus();
	}

	// The way back is the way out, reversed - not a fresh approach to the speaker from wherever the
	// override parked the camera. The override can carry the rig past the characters, and framing
	// them again from there means turning round and looking at their backs.
	if (StoryCamera && bHasPreOverridePose)
	{
		StoryCamera->ReturnToPose(PreOverrideLocation, PreOverrideRotation);
	}

	bHasPreOverridePose = false;

	// Queued behind the return: the rig ignores the focus until it is home, and then settles onto
	// the speaker from the shot the scene started in.
	FocusOnSpeaker(LastFocusSpeaker);
}

AActor* UStoryStageSubsystem::FindTaggedActor(FName Tag) const
{
	if (Tag.IsNone())
	{
		return nullptr;
	}

	const UWorld* World = GetWorld();

	if (!World)
	{
		return nullptr;
	}

	for (TActorIterator<AActor> It(const_cast<UWorld*>(World)); It; ++It)
	{
		if (It->ActorHasTag(Tag))
		{
			return *It;
		}
	}

	UE_LOG(LogStory, Warning, TEXT("StoryStage: no actor in the level carries the tag '%s'."),
		*Tag.ToString());

	return nullptr;
}

void UStoryStageSubsystem::SetCameraMouseSuppressed(bool bSuppressed)
{
	// Remembered even with no camera up, so a scene that starts while a minigame is already on
	// screen does not begin by handing the mouse a camera it is not supposed to have.
	bMouseSuppressed = bSuppressed;

	if (StoryCamera)
	{
		StoryCamera->SetMouseDeflectionSuppressed(bSuppressed);
	}
}

AStoryCameraActor* UStoryStageSubsystem::GetStoryCamera() const
{
	return StoryCamera;
}

bool UStoryStageSubsystem::IsStoryCameraActive() const
{
	return StoryCamera != nullptr;
}
