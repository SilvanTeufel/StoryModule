// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#include "Actors/StoryDialogueTriggerActor.h"

#include "System/StoryDirectorSubsystem.h"
#include "Net/StoryNetSession.h"
#include "Widgets/StoryDialogueWidget.h"
#include "StoryLog.h"

#include "Components/BoxComponent.h"
#include "Components/PrimitiveComponent.h"
#include "Engine/DataTable.h"
#include "Engine/EngineTypes.h"
#include "Engine/HitResult.h"
#include "Engine/World.h"
#include "GameFramework/Controller.h"
#include "GameFramework/Pawn.h"
#include "GameFramework/PlayerController.h"
#include "Kismet/GameplayStatics.h"
#include "Sound/SoundBase.h"
#include "TimerManager.h"

AStoryDialogueTriggerActor::AStoryDialogueTriggerActor()
{
	// Everything happens on overlap and on the director's delegate; nothing needs a tick.
	PrimaryActorTick.bCanEverTick = false;
	PrimaryActorTick.bStartWithTickEnabled = false;

	TriggerBox = CreateDefaultSubobject<UBoxComponent>(TEXT("TriggerBox"));
	RootComponent = TriggerBox;

	TriggerBox->SetBoxExtent(FVector(200.f, 200.f, 200.f));
	TriggerBox->SetCollisionEnabled(ECollisionEnabled::QueryOnly);
	TriggerBox->SetCollisionObjectType(ECC_WorldDynamic);
	TriggerBox->SetGenerateOverlapEvents(true);

	// Ignore everything by default and opt back in, so the trigger never blocks anything and
	// never fires on projectiles, debris or line traces.
	TriggerBox->SetCollisionResponseToAllChannels(ECR_Ignore);
	TriggerBox->SetCollisionResponseToChannel(ECC_Pawn, ECR_Overlap);
	TriggerBox->SetCollisionResponseToChannel(ECC_WorldDynamic, ECR_Overlap);
}

void AStoryDialogueTriggerActor::BeginPlay()
{
	Super::BeginPlay();

	const UWorld* World = GetWorld();
	if (!World)
	{
		return;
	}

	// Who is allowed to notice the overlap depends on who will own the conversation. A shared scene
	// is started by the authority - including a dedicated server, which has no director but does
	// spawn the session actor everyone else reads - so the authority always watches the box. A
	// local scene is the opposite: it only exists on the machine that shows it, so every client
	// watches its own box and the server has nothing to do unless it is also a player.
	const bool bAuthority = HasAuthority();
	const bool bWatchOverlaps = bAuthority || SyncMode == EStorySyncMode::Local;

	if (!bWatchOverlaps)
	{
		UE_LOG(LogStory, Verbose, TEXT("%s leaves its shared scene to the authority."), *GetName());
		return;
	}

	if (TriggerBox)
	{
		TriggerBox->OnComponentBeginOverlap.AddDynamic(this, &AStoryDialogueTriggerActor::OnOverlapBegin);
	}

	// No director on a dedicated server, and nothing there to wait for: its scenes live in the
	// session actor, whose lifetime the trigger tracks through the session itself.
	if (World->GetNetMode() != NM_DedicatedServer)
	{
		if (UStoryDirectorSubsystem* Director = UStoryDirectorSubsystem::Get(this))
		{
			Director->OnSceneFinished.AddDynamic(this, &AStoryDialogueTriggerActor::HandleDirectorSceneFinished);
		}
	}

	// A box drawn around the player start is the most obvious way to open a level with a
	// conversation, and it is exactly the case OnComponentBeginOverlap cannot serve: the pawn's
	// overlap is generated as it spawns, which is before the delegate above exists. Poll for it
	// instead, on a timer because the pawn is usually not spawned yet on this frame.
	if (bTriggerIfAlreadyInside && TriggerBox && InitialOverlapGraceSeconds > 0.f)
	{
		InitialOverlapDeadline = World->GetTimeSeconds() + InitialOverlapGraceSeconds;
		World->GetTimerManager().SetTimer(InitialOverlapTimer, this,
			&AStoryDialogueTriggerActor::CheckInitialOverlap, 0.25f, true, 0.1f);
	}
}

void AStoryDialogueTriggerActor::CheckInitialOverlap()
{
	const UWorld* World = GetWorld();
	if (!World || !TriggerBox)
	{
		return;
	}

	const bool bExpired = World->GetTimeSeconds() >= InitialOverlapDeadline;

	if (!bHasTriggered)
	{
		TArray<AActor*> Overlapping;
		TriggerBox->GetOverlappingActors(Overlapping);

		for (AActor* Other : Overlapping)
		{
			// Same gates as a real overlap. Reaching TriggerStory directly from here is how a
			// scene a save game had already recorded as played came back on every level load.
			if (PassesFilter(Other) && PassesTriggerGates())
			{
				TriggerStory();
				break;
			}
		}
	}

	// Stop as soon as the scene is on its way, or once the pawn has had long enough to appear.
	if (bHasTriggered || bExpired)
	{
		World->GetTimerManager().ClearTimer(InitialOverlapTimer);
	}
}

void AStoryDialogueTriggerActor::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
	// The subsystem lives on the game instance and outlives this actor by a whole level load,
	// so a binding left behind would fire into freed memory on the next scene.
	if (UStoryDirectorSubsystem* Director = UStoryDirectorSubsystem::Get(this))
	{
		Director->OnSceneFinished.RemoveDynamic(this, &AStoryDialogueTriggerActor::HandleDirectorSceneFinished);
	}

	if (TriggerBox)
	{
		TriggerBox->OnComponentBeginOverlap.RemoveDynamic(this, &AStoryDialogueTriggerActor::OnOverlapBegin);
	}

	if (const UWorld* World = GetWorld())
	{
		World->GetTimerManager().ClearTimer(InitialOverlapTimer);
	}

	Super::EndPlay(EndPlayReason);
}

bool AStoryDialogueTriggerActor::PassesFilter(const AActor* OtherActor) const
{
	if (!OtherActor)
	{
		return false;
	}

	// "Local" has no meaning where a shared scene is decided. The authority watches this box on
	// behalf of everyone, and on a dedicated server player 0 is merely whoever connected first, so
	// the filter widens to "a player" instead of "this machine's player". Any other combination -
	// a local scene, or a client - keeps the original meaning exactly.
	const bool bAuthorityOfSharedScene = (SyncMode == EStorySyncMode::Shared) && HasAuthority();

	if (bOnlyLocalPlayerPawn && bAuthorityOfSharedScene)
	{
		const APawn* AsPawn = Cast<APawn>(OtherActor);
		const bool bIsPlayerPawn = (AsPawn != nullptr) && AsPawn->IsPlayerControlled();

		// Same reasoning as below: some setups put the collision on the controller.
		if (!bIsPlayerPawn && !OtherActor->IsA<APlayerController>())
		{
			return false;
		}
	}
	else if (bOnlyLocalPlayerPawn)
	{
		const APawn* LocalPawn = UGameplayStatics::GetPlayerPawn(this, 0);
		if (!LocalPawn)
		{
			return false;
		}

		// Some setups (top-down RTS-style controllers, spectators) put the collision on the
		// controller-owned actor instead of the pawn itself, so accept either.
		const bool bIsLocalPawn = (OtherActor == LocalPawn);
		const bool bIsLocalController = (LocalPawn->GetController() == OtherActor);
		if (!bIsLocalPawn && !bIsLocalController)
		{
			return false;
		}
	}

	if (AcceptedActorClass && !OtherActor->IsA(AcceptedActorClass))
	{
		return false;
	}

	if (!RequiredActorTag.IsNone() && !OtherActor->ActorHasTag(RequiredActorTag))
	{
		return false;
	}

	return true;
}

void AStoryDialogueTriggerActor::OnOverlapBegin(UPrimitiveComponent* OverlappedComp, AActor* OtherActor,
	UPrimitiveComponent* OtherComp, int32 OtherBodyIndex, bool bFromSweep, const FHitResult& SweepResult)
{
	if (!PassesFilter(OtherActor))
	{
		return;
	}

	if (!PassesTriggerGates())
	{
		return;
	}

	TriggerStory();
}

bool AStoryDialogueTriggerActor::PassesTriggerGates()
{
	if (bTriggerOnce && bHasTriggered)
	{
		return false;
	}

	// Our own scene is still on screen - a second overlap while it plays would stack a
	// duplicate on the director's queue.
	if (bWaitingForOurScene)
	{
		// Unless the director is idle with an empty queue: a request that failed to start
		// elsewhere throws the whole queue away, and a hard cut via PlaySceneNow drops the
		// active scene without a finish, so ours can disappear without ever reaching
		// HandleDirectorSceneFinished. Treat the wait as stale rather than staying dead.
		const UStoryDirectorSubsystem* Director = UStoryDirectorSubsystem::Get(this);
		if (!Director || Director->IsSceneActive() || Director->GetQueueLength() > 0)
		{
			return false;
		}

		UE_LOG(LogStory, Verbose, TEXT("%s stops waiting for scene '%s': the director is idle, so no finish is coming."),
			*GetName(), *SceneId.ToString());
		bWaitingForOurScene = false;
	}

	const UWorld* World = GetWorld();
	if (!World)
	{
		return false;
	}

	const float Now = World->GetTimeSeconds();
	if (bHasTriggered && RetriggerCooldownSeconds > 0.f && (Now - LastTriggerTime) < RetriggerCooldownSeconds)
	{
		return false;
	}

	if (bSkipIfAlreadyPlayed && !SceneId.IsNone())
	{
		const UStoryDirectorSubsystem* Director = UStoryDirectorSubsystem::Get(this);
		if (Director && Director->HasPlayedScene(SceneId))
		{
			UE_LOG(LogStory, Verbose, TEXT("%s skipped: scene '%s' was already played."), *GetName(), *SceneId.ToString());
			return false;
		}
	}

	return true;
}

void AStoryDialogueTriggerActor::TriggerStory()
{
	UWorld* World = GetWorld();
	if (!World)
	{
		return;
	}

	FStoryScenePlayRequest Request;
	Request.WidgetClass = DialogueWidgetClass;
	Request.CharacterTable = CharacterTable;
	Request.DialogueTable = DialogueTable;
	Request.SceneId = SceneId;
	Request.ZOrder = ZOrder;
	Request.bTakeUIInput = bTakeUIInput;
	Request.RestoreInputMode = RestoreInputMode;
	Request.bBlockPlayerMovement = bBlockPlayerMovement;
	Request.bPauseGame = bPauseGame;
	Request.MaxLifetimeSeconds = MaxLifetimeSeconds;
	Request.OpeningSound = OpeningSound;
	Request.SyncMode = SyncMode;
	Request.bOverrideCameraSettings = bOverrideCameraSettings;
	Request.CameraSettings = CameraSettings;
	Request.Instigator = this;

	if (SyncMode == EStorySyncMode::Shared)
	{
		// Only the authority. A client's own overlap is not ignored out of caution but because the
		// server saw the same one - the pawn is replicated - and a second session actor would be a
		// second conversation for a room that only has one.
		if (!HasAuthority())
		{
			UE_LOG(LogStory, Verbose, TEXT("%s: shared scene '%s' is the authority's to start."),
				*GetName(), *SceneId.ToString());
			return;
		}

		// One conversation at a time, for everybody. Unlike the local director there is no queue to
		// fall back on: a second session would replicate a second widget onto every machine.
		if (AStoryNetSession::GetActive(this) != nullptr)
		{
			UE_LOG(LogStory, Verbose, TEXT("%s: a shared conversation is already running; scene '%s' waits."),
				*GetName(), *SceneId.ToString());
			return;
		}

		FActorSpawnParameters SpawnParams;
		SpawnParams.Owner = this;
		// The session is pure bookkeeping with no collision of its own, and it is spawned wherever
		// the trigger happens to sit - refusing to place it there would silently drop the scene.
		SpawnParams.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;

		AStoryNetSession* Session = World->SpawnActor<AStoryNetSession>(
			AStoryNetSession::StaticClass(), GetActorLocation(), GetActorRotation(), SpawnParams);

		if (!Session)
		{
			UE_LOG(LogStory, Warning, TEXT("%s could not spawn a story session; shared scene '%s' not played."),
				*GetName(), *SceneId.ToString());
			return;
		}

		bHasTriggered = true;
		LastTriggerTime = World->GetTimeSeconds();

		// Only where a finish can actually arrive. The pairing runs through the local director's
		// OnSceneFinished, and a dedicated server has no director to raise it - leaving the flag set
		// there would block every later overlap on a trigger with bTriggerOnce off.
		bWaitingForOurScene = (World->GetNetMode() != NM_DedicatedServer);

		OnStoryTriggered.Broadcast();

		// Last: BeginScene loads the scene and starts the first line, and it destroys the session
		// again when the scene turns out to be empty.
		Session->BeginScene(Request);
		return;
	}

	if (World->GetNetMode() == NM_DedicatedServer)
	{
		// Local scenes only exist on the machine that shows them, and this one shows nothing.
		UE_LOG(LogStory, Verbose, TEXT("%s::TriggerStory ignored on a dedicated server."), *GetName());
		return;
	}

	UStoryDirectorSubsystem* Director = UStoryDirectorSubsystem::Get(this);
	if (!Director)
	{
		UE_LOG(LogStory, Warning, TEXT("%s could not reach the story director; scene '%s' not played."),
			*GetName(), *SceneId.ToString());
		return;
	}

	// Bookkeeping and the triggered broadcast happen before the queue call on purpose: an empty
	// or fully flag-gated scene finishes synchronously inside QueueScene, and we would otherwise
	// miss our own finish (bWaitingForOurScene still false) and report Triggered after Finished.
	// Remembered so a request the director refuses can be rolled back again.
	const bool bWasTriggered = bHasTriggered;
	const float PreviousTriggerTime = LastTriggerTime;

	bHasTriggered = true;
	LastTriggerTime = World->GetTimeSeconds();
	bWaitingForOurScene = true;

	OnStoryTriggered.Broadcast();

	Director->QueueScene(Request);

	// The director drops a request outright when it can resolve no widget class or fails to
	// create the widget, and it does so without a finish - so nothing would ever clear
	// bWaitingForOurScene and this trigger would be dead for the rest of the session, even with
	// bTriggerOnce off. Still waiting while the director holds neither a scene nor a queue means
	// exactly that: the request went nowhere. A scene that finished synchronously already
	// cleared the flag and is not affected.
	if (bWaitingForOurScene && !Director->IsSceneActive() && Director->GetQueueLength() == 0)
	{
		UE_LOG(LogStory, Warning, TEXT("%s: the story director did not accept scene '%s'; the trigger stays armed."),
			*GetName(), *SceneId.ToString());

		bWaitingForOurScene = false;
		bHasTriggered = bWasTriggered;
		LastTriggerTime = PreviousTriggerTime;

		// Listeners have already seen Triggered; leaving that pair open would hang anything
		// that waits on the finish before handing control back.
		OnStoryFinished.Broadcast(SceneId);
	}
}

void AStoryDialogueTriggerActor::HandleDirectorSceneFinished(FName InSceneId)
{
	// The director is shared, so most of these belong to somebody else's trigger.
	if (!bWaitingForOurScene || InSceneId != SceneId)
	{
		return;
	}

	bWaitingForOurScene = false;
	OnStoryFinished.Broadcast(InSceneId);
}
