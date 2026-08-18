// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#include "System/StoryDirectorSubsystem.h"

#include "Widgets/StoryDialogueWidget.h"
#include "Blueprint/StoryDialogueLibrary.h"
#include "Net/StoryNetSession.h"
#include "Net/StoryPlayerComponent.h"
#include "Settings/StoryModuleSettings.h"
#include "StoryLog.h"
#include "System/StoryStageSubsystem.h"

#include "Blueprint/UserWidget.h"
#include "Containers/Ticker.h"
#include "Engine/DataTable.h"
#include "Engine/Engine.h"
#include "Engine/GameInstance.h"
#include "Engine/World.h"
#include "GameFramework/PlayerController.h"
#include "Kismet/GameplayStatics.h"
#include "Sound/SoundBase.h"
#include "Templates/SubclassOf.h"
#include "TimerManager.h"
#include "UObject/Class.h"
#include "Widgets/SWidget.h"

namespace
{
	/**
	 * Widgets, input modes and 2D sounds are all meaningless without a local player, so the
	 * director simply idles on a headless server instead of half-running a scene nobody sees.
	 */
	bool IsHeadlessWorld(const UWorld* World)
	{
		return World == nullptr || World->GetNetMode() == NM_DedicatedServer;
	}

	/**
	 * Deliberately not UGameplayStatics::GetPlayerController: that one logs a Kismet error
	 * when the world has already gone, and teardown runs during game-instance shutdown.
	 */
	APlayerController* GetLocalPlayerController(UWorld* World)
	{
		return World ? World->GetFirstPlayerController() : nullptr;
	}

	/**
	 * Preferred class, then the project default, then the built-in one. Shared by local requests and
	 * replicated sessions so both end up in the same widget - a client showing a different dialogue
	 * class than the server assumed is a support case nobody can reproduce.
	 */
	TSubclassOf<UStoryDialogueWidget> ResolveDialogueWidgetClass(TSubclassOf<UStoryDialogueWidget> Preferred, FName SceneId)
	{
		TSubclassOf<UStoryDialogueWidget> WidgetClass = Preferred;

		if (!WidgetClass)
		{
			if (const UStoryModuleSettings* Settings = UStoryModuleSettings::Get())
			{
				// TSoftClassPtr::LoadSynchronous hands back the UClass, not the widget type.
				if (UClass* DefaultClass = Settings->DefaultDialogueWidgetClass.LoadSynchronous())
				{
					if (DefaultClass->IsChildOf(UStoryDialogueWidget::StaticClass()))
					{
						WidgetClass = DefaultClass;
					}
					else
					{
						UE_LOG(LogStory, Warning, TEXT("DefaultDialogueWidgetClass '%s' is not a UStoryDialogueWidget."),
							*DefaultClass->GetName());
					}
				}
			}
		}

		if (!WidgetClass)
		{
			// UStoryDialogueWidget is a concrete UUserWidget that builds its own layout for every
			// binding a BP left out, so the module still plays a scene in a project that ships none
			// of the optional assets. No reason to drop the request, let alone the queue behind it.
			WidgetClass = UStoryDialogueWidget::StaticClass();
			UE_LOG(LogStory, Log,
				TEXT("Scene '%s' has no dialogue widget class (request had none and Project Settings -> Plugins -> Story Module has no DefaultDialogueWidgetClass); using the built-in UStoryDialogueWidget."),
				*SceneId.ToString());
		}

		return WidgetClass;
	}

	/**
	 * Hands the widget's request delegates to the only object that may talk to the server.
	 * False means the component is not on this machine's controller yet, which is normal for a
	 * client that received the session actor before the component replicated.
	 */
	bool BindWidgetToPlayer(UStoryDialogueWidget* Widget, UStoryPlayerComponent* Player)
	{
		if (!Widget || !Player)
		{
			return false;
		}

		// Unique rather than plain adds: the retry below runs until it succeeds, and a first attempt
		// that half-succeeded must not leave a second copy of any binding behind.
		Widget->OnAdvanceRequested.AddUniqueDynamic(Player, &UStoryPlayerComponent::HandleAdvanceRequested);
		Widget->OnChoiceRequested.AddUniqueDynamic(Player, &UStoryPlayerComponent::HandleChoiceRequested);
		Widget->OnMinigameReported.AddUniqueDynamic(Player, &UStoryPlayerComponent::HandleMinigameReported);

		return true;
	}

	void UnbindWidgetFromPlayer(UStoryDialogueWidget* Widget, UStoryPlayerComponent* Player)
	{
		if (!Widget || !Player)
		{
			return;
		}

		Widget->OnAdvanceRequested.RemoveDynamic(Player, &UStoryPlayerComponent::HandleAdvanceRequested);
		Widget->OnChoiceRequested.RemoveDynamic(Player, &UStoryPlayerComponent::HandleChoiceRequested);
		Widget->OnMinigameReported.RemoveDynamic(Player, &UStoryPlayerComponent::HandleMinigameReported);
	}

	/** How often a missing UStoryPlayerComponent is looked for again, in seconds. */
	constexpr float PlayerComponentRetrySeconds = 0.25f;

	/** Retries before the wait is called out as a real problem rather than replication latency. */
	constexpr int32 PlayerComponentRetriesBeforeWarning = 20;
}

UStoryDirectorSubsystem* UStoryDirectorSubsystem::Get(const UObject* WorldContext)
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

	UGameInstance* GameInstance = World->GetGameInstance();
	if (!GameInstance)
	{
		return nullptr;
	}

	return GameInstance->GetSubsystem<UStoryDirectorSubsystem>();
}

void UStoryDirectorSubsystem::Deinitialize()
{
	// The game instance is going away; anything we still hold would leak into the next world.
	ClearAll();

	Super::Deinitialize();
}

void UStoryDirectorSubsystem::QueueScene(const FStoryScenePlayRequest& Request)
{
	if (IsHeadlessWorld(GetWorld()))
	{
		UE_LOG(LogStory, Verbose, TEXT("QueueScene('%s') ignored on a dedicated server."), *Request.SceneId.ToString());
		return;
	}

	// Only start straight away when the queue really is empty; otherwise a late request would
	// jump ahead of scenes that have been waiting. A shared scene counts as busy for the same
	// reason, and it is not this machine's to end early.
	if (ActiveWidget == nullptr && AttachedSession == nullptr && Pending.Num() == 0)
	{
		StartRequest(Request);
	}
	else
	{
		Pending.Add(Request);
		UE_LOG(LogStory, Verbose, TEXT("Queued scene '%s' behind %d pending request(s)."),
			*Request.SceneId.ToString(), Pending.Num() - 1);
	}
}

void UStoryDirectorSubsystem::PlaySceneNow(const FStoryScenePlayRequest& Request)
{
	if (IsHeadlessWorld(GetWorld()))
	{
		UE_LOG(LogStory, Verbose, TEXT("PlaySceneNow('%s') ignored on a dedicated server."), *Request.SceneId.ToString());
		return;
	}

	// The hard cut below is a local privilege. A replicated conversation belongs to everyone in the
	// session, so this machine queues behind it instead of cutting the other players off; the scene
	// still plays, just when the shared one is done.
	if (AttachedSession)
	{
		UE_LOG(LogStory, Verbose, TEXT("PlaySceneNow('%s') queued behind the shared scene that is on screen."),
			*Request.SceneId.ToString());
		Pending.Add(Request);
		return;
	}

	// Deliberately does not fire OnSceneFinished for what was on screen: this is a hard cut,
	// not a completed conversation, and listeners should not treat it as one.
	TearDownActive();
	StartRequest(Request);
}

void UStoryDirectorSubsystem::CloseActiveScene()
{
	// A replicated conversation belongs to everyone in the session, so it ends where it is run.
	// Closing it through the local widget would only stop this machine's copy: the shared path
	// never binds HandleSceneFinished, so nothing would take the widget off screen, and the
	// Finished state it is left in swallows every further line the session pushes at it.
	// The bFinished that comes back from the server is what detaches all of us, in step.
	if (AttachedSession)
	{
		if (UStoryPlayerComponent* Player = UStoryPlayerComponent::GetLocal(this))
		{
			Player->ServerCloseScene();
		}
		else
		{
			// The same missing route the shared attach warns about; called out again because a
			// close that goes nowhere looks like the scene simply ignoring the player.
			UE_LOG(LogStory, Warning,
				TEXT("CloseActiveScene: shared scene '%s' has no UStoryPlayerComponent on this machine, so the close cannot reach the server."),
				*ActiveRequest.SceneId.ToString());
		}

		return;
	}

	if (ActiveWidget)
	{
		// Route through the widget so its own listeners still see a proper finish; the
		// resulting OnSceneFinished lands in HandleSceneFinished and drains the queue.
		ActiveWidget->StopScene();
		return;
	}

	PlayNextQueued();
}

void UStoryDirectorSubsystem::ClearAll()
{
	// First, because it owns the widget while it is attached: TearDownActive would remove that
	// widget from under it and leave AttachedSession pointing at a scene with no picture, which on
	// a game-instance shutdown means a session actor still calling into a dead subsystem.
	// Emptying the queue afterwards makes the PlayNextQueued it schedules a no-op.
	if (AttachedSession)
	{
		DetachNetSession(AttachedSession);
	}

	Pending.Empty();
	TearDownActive();
}

void UStoryDirectorSubsystem::StartRequest(const FStoryScenePlayRequest& Request)
{
	UWorld* World = GetWorld();
	if (IsHeadlessWorld(World))
	{
		UE_LOG(LogStory, Verbose, TEXT("StartRequest('%s') ignored on a dedicated server."), *Request.SceneId.ToString());
		return;
	}

	// A replicated conversation is the one the other players are already in; a local request that
	// tore it down would leave them talking to a machine that walked out. Queued rather than
	// dropped, so it still plays once the shared scene is over.
	if (AttachedSession)
	{
		UE_LOG(LogStory, Verbose, TEXT("StartRequest('%s') queued behind the shared scene that is on screen."),
			*Request.SceneId.ToString());
		Pending.Add(Request);
		return;
	}

	const UStoryModuleSettings* Settings = UStoryModuleSettings::Get();

	const TSubclassOf<UStoryDialogueWidget> WidgetClass = ResolveDialogueWidgetClass(Request.WidgetClass, Request.SceneId);

	UDataTable* CharacterTable = Request.CharacterTable;
	if (!CharacterTable && Settings)
	{
		CharacterTable = Settings->DefaultCharacterTable.LoadSynchronous();
	}

	UDataTable* DialogueTable = Request.DialogueTable;
	if (!DialogueTable && Settings)
	{
		DialogueTable = Settings->DefaultDialogueTable.LoadSynchronous();
	}

	APlayerController* PC = GetLocalPlayerController(World);

	// A player controller makes the widget follow that player's viewport; the game instance is
	// the fallback during seamless travel or before the controller exists.
	UStoryDialogueWidget* Widget = PC
		? CreateWidget<UStoryDialogueWidget>(PC, WidgetClass)
		: CreateWidget<UStoryDialogueWidget>(GetGameInstance(), WidgetClass);

	if (!Widget)
	{
		UE_LOG(LogStory, Warning, TEXT("CreateWidget failed for scene '%s' with class '%s'."),
			*Request.SceneId.ToString(), *WidgetClass->GetName());
		Pending.Empty();
		return;
	}

	ActiveWidget = Widget;
	ActiveRequest = Request;

	Widget->AddToViewport(Request.ZOrder);
	Widget->OnSceneFinished.AddDynamic(this, &UStoryDirectorSubsystem::HandleSceneFinished);

	// Before ApplyInputMode, which is what pauses the world: spawning an actor from inside a paused
	// frame trips a check in the tick task level, and the camera has to exist before the pause for
	// the blend to have anything to blend to.
	ApplySceneCamera(PC, Request);

	ApplyInputMode(PC, Request);

	if (Request.OpeningSound)
	{
		UGameplayStatics::PlaySound2D(this, Request.OpeningSound);
	}

	OnSceneStarted.Broadcast(Request.SceneId);

	if (Request.MaxLifetimeSeconds > 0.f)
	{
		if (Request.bPauseGame)
		{
			// ApplyInputMode just paused the world, and UWorld::Tick skips the timer manager
			// while it is paused - a world timer would never fire, so the one thing that can
			// rescue a stuck scene (a minigame that cannot finish, an LLM reply that never
			// arrives) would be exactly the thing the pause disables. The core ticker runs off
			// real time and does not care about the game pause.
			//
			// Only for scenes that pause themselves: when somebody else (a pause menu) pauses,
			// a stalled world timer is the wanted behaviour and this cap is not running anyway.
			TWeakObjectPtr<UStoryDirectorSubsystem> WeakThis(this);
			TWeakObjectPtr<UStoryDialogueWidget> WeakWidget(Widget);
			const float LifetimeCap = Request.MaxLifetimeSeconds;

			FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda(
				[WeakThis, WeakWidget, LifetimeCap, Elapsed = 0.f](float RealDeltaSeconds) mutable
				{
					UStoryDirectorSubsystem* Self = WeakThis.Get();
					UStoryDialogueWidget* GuardedWidget = WeakWidget.Get();

					// Unregistering itself as soon as the scene it was started for is no longer
					// the one on screen is what stands in for ClearTimer here; teardown does not
					// hold a handle for this path.
					if (!Self || !GuardedWidget || Self->ActiveWidget != GuardedWidget)
					{
						return false;
					}

					Elapsed += RealDeltaSeconds;
					if (Elapsed < LifetimeCap)
					{
						return true;
					}

					Self->OnLifetimeExpired();
					return false;
				}));
		}
		else if (World)
		{
			World->GetTimerManager().SetTimer(LifetimeTimer, this, &UStoryDirectorSubsystem::OnLifetimeExpired,
				Request.MaxLifetimeSeconds, false);
		}
	}

	UE_LOG(LogStory, Log, TEXT("Story scene '%s' started (widget '%s')."),
		*Request.SceneId.ToString(), *WidgetClass->GetName());

	// Last, and nothing may touch our members afterwards: an empty or fully-gated scene calls
	// back into HandleSceneFinished synchronously from inside this call, which tears the
	// widget down again. Reading ActiveWidget after this line would be reading the next scene's.
	Widget->PlayScene(CharacterTable, DialogueTable, Request.SceneId);
}

void UStoryDirectorSubsystem::HandleSceneFinished(FName InSceneId)
{
	// A whole-table playback reports NAME_None; recording that would make every unnamed scene
	// look "already played" to triggers using bSkipIfAlreadyPlayed.
	if (!InSceneId.IsNone())
	{
		MarkScenePlayed(InSceneId);
	}

	OnSceneFinished.Broadcast(InSceneId);

	TearDownActive();

	// Deferred by one tick on purpose: the broadcast above runs inside the widget's own
	// StopScene, and starting the next scene from in there would re-enter StartRequest while
	// the finished widget is still unwinding its stack.
	if (UWorld* World = GetWorld())
	{
		World->GetTimerManager().SetTimerForNextTick(this, &UStoryDirectorSubsystem::PlayNextQueued);
	}
	else
	{
		PlayNextQueued();
	}
}

void UStoryDirectorSubsystem::TearDownActive()
{
	UWorld* World = GetWorld();
	if (World)
	{
		World->GetTimerManager().ClearTimer(LifetimeTimer);
	}
	LifetimeTimer.Invalidate();
	// The paused variant of the lifetime cap is a core ticker instead; it sees ActiveWidget go
	// away below and unregisters itself on its next tick.

	if (ActiveWidget)
	{
		// Unbind first: RemoveFromParent can end up destructing the widget, and a surviving
		// binding would then fire from a half-dead object.
		ActiveWidget->OnSceneFinished.RemoveDynamic(this, &UStoryDirectorSubsystem::HandleSceneFinished);
		ActiveWidget->RemoveFromParent();
		ActiveWidget = nullptr;
	}

	RestoreInputMode(GetLocalPlayerController(World));

	// After the input mode, because that is what un-pauses the world and the hand-back rides on a
	// timer. This and the matching call in DetachNetSession are the only two points every way a
	// scene can end passes through - a restore hung off OnSceneFinished would miss the hard cut in
	// PlaySceneNow, ClearAll, Deinitialize and the shared-scene preempt, and each of those would
	// leave the player looking through a cinematic camera with no way back.
	RestoreSceneCamera();
}

void UStoryDirectorSubsystem::PlayNextQueued()
{
	if (ActiveWidget || Pending.Num() == 0)
	{
		return;
	}

	// Copy before removing: StartRequest keeps a reference to the request while it works.
	const FStoryScenePlayRequest Next = Pending[0];
	Pending.RemoveAt(0);

	StartRequest(Next);
}

void UStoryDirectorSubsystem::ApplyInputMode(APlayerController* PC, const FStoryScenePlayRequest& Request)
{
	if (Request.bTakeUIInput && PC && ActiveWidget)
	{
		bRestoreShowCursor = PC->bShowMouseCursor;
		PC->bShowMouseCursor = true;

		// Decided here rather than at teardown: by then the request may already have been replaced
		// by the next scene's, and "what did the game look like before this one" is only knowable
		// now. Auto reads the cursor the game had, which is the one reliable tell between a
		// first-person game (no cursor, GameOnly) and anything with a permanent HUD.
		PendingRestoreInputMode = Request.RestoreInputMode;
		if (PendingRestoreInputMode == EStoryRestoreInputMode::Auto)
		{
			PendingRestoreInputMode = bRestoreShowCursor
				? EStoryRestoreInputMode::GameAndUI
				: EStoryRestoreInputMode::GameOnly;
		}

		// GameAndUI rather than UIOnly so gameplay input (camera, movement) keeps working
		// behind a conversation that is not meant to be modal.
		FInputModeGameAndUI InputMode;
		InputMode.SetWidgetToFocus(ActiveWidget->TakeWidget());
		InputMode.SetLockMouseToViewportBehavior(EMouseLockMode::DoNotLock);
		PC->SetInputMode(InputMode);

		bInputModeChanged = true;
		ScenePlayerController = PC;
	}

	if (Request.bBlockPlayerMovement && PC && !bMovementBlockedByUs)
	{
		// These are reference counts on the controller, not flags: every +1 has to be paired with
		// exactly one -1, an unmatched +1 freezes the player permanently, and the count is shared
		// with whatever else may be holding movement (cinematic mode, Sequencer). Hence both the
		// guard against a double apply and the weak pointer - the restore has to land on the same
		// controller, and the one we get at teardown can be null or a different one entirely.
		//
		// Look goes with move: a player who cannot walk but can still spin the view would be
		// fighting the story camera for the whole scene.
		PC->SetIgnoreMoveInput(true);
		PC->SetIgnoreLookInput(true);

		// A key held down when the scene opened would otherwise stay latched for its whole length
		// and fire the moment control comes back.
		PC->FlushPressedKeys();

		ScenePlayerController = PC;
		bMovementBlockedByUs = true;

		OnSceneInputBlocked.Broadcast(true);
	}

	if (Request.bPauseGame && GetWorld())
	{
		UGameplayStatics::SetGamePaused(this, true);
		bPausedByUs = true;
	}
}

void UStoryDirectorSubsystem::ApplySceneCamera(APlayerController* PC, const FStoryScenePlayRequest& Request)
{
	const UStoryModuleSettings* Settings = UStoryModuleSettings::Get();

	// Per-scene wins, otherwise the project default. A request that never touched the camera must
	// not be able to switch off one the project turned on.
	const FStoryCameraSettings CameraSettings = Request.bOverrideCameraSettings
		? Request.CameraSettings
		: (Settings ? Settings->DefaultCameraSettings : FStoryCameraSettings());

	if (!CameraSettings.bEnabled)
	{
		return;
	}

	if (UStoryStageSubsystem* Stage = UStoryStageSubsystem::Get(this))
	{
		Stage->BeginStoryCamera(this, CameraSettings, PC);
	}
}

void UStoryDirectorSubsystem::RestoreSceneCamera()
{
	// Unconditional and idempotent: the settings that started it may already have been overwritten
	// by the next scene's request, so "did this scene enable the camera" is not a question that can
	// be answered here. The subsystem ignores an end for a camera it does not have.
	if (UStoryStageSubsystem* Stage = UStoryStageSubsystem::Get(this))
	{
		Stage->EndStoryCamera(this);
	}
}

void UStoryDirectorSubsystem::RestoreInputMode(APlayerController* FallbackPC)
{
	// The controller the scene actually took, not whichever one the caller happened to find: this
	// runs from teardown paths where the world is already going away and GetFirstPlayerController
	// hands back null, and every restore below has to land on the same controller that was changed.
	APlayerController* PC = ScenePlayerController.IsValid() ? ScenePlayerController.Get() : FallbackPC;

	// Both halves are guarded by what we actually changed: a scene that never took input must
	// not reset an input mode somebody else (a pause menu, an inventory) owns right now.
	if (bInputModeChanged)
	{
		if (PC)
		{
			PC->bShowMouseCursor = bRestoreShowCursor;

			// GameOnly is only right for a game that had no cursor to begin with. Handing it to one
			// with a permanent HUD leaves a visible cursor under a permanent capture, and every HUD
			// button in the project stops receiving mouse input for the rest of the level.
			switch (PendingRestoreInputMode)
			{
			case EStoryRestoreInputMode::GameAndUI:
			{
				FInputModeGameAndUI InputMode;
				InputMode.SetLockMouseToViewportBehavior(EMouseLockMode::DoNotLock);
				PC->SetInputMode(InputMode);
				break;
			}

			case EStoryRestoreInputMode::LeaveAlone:
				// The project manages its own input modes; the cursor above is all we put back.
				break;

			case EStoryRestoreInputMode::GameOnly:
			default:
				PC->SetInputMode(FInputModeGameOnly());
				break;
			}

			// Which mode a scene handed back is the first thing anyone asks when the HUD stops
			// taking clicks afterwards, and it is not readable from the outside.
			UE_LOG(LogStory, Verbose, TEXT("Story scene restored the input mode to %s (cursor %s)."),
				PendingRestoreInputMode == EStoryRestoreInputMode::GameAndUI ? TEXT("GameAndUI")
					: (PendingRestoreInputMode == EStoryRestoreInputMode::LeaveAlone ? TEXT("LeaveAlone") : TEXT("GameOnly")),
				bRestoreShowCursor ? TEXT("shown") : TEXT("hidden"));
		}

		bInputModeChanged = false;
		bRestoreShowCursor = false;
		PendingRestoreInputMode = EStoryRestoreInputMode::GameOnly;
	}

	if (bMovementBlockedByUs)
	{
		// Exactly one decrement, on the controller that got the increment: an unmatched one is a
		// player frozen for good, and the counter is shared with whatever else may be holding
		// movement (cinematic mode, Sequencer).
		if (PC)
		{
			PC->SetIgnoreMoveInput(false);
			PC->SetIgnoreLookInput(false);
		}

		bMovementBlockedByUs = false;

		OnSceneInputBlocked.Broadcast(false);
	}

	ScenePlayerController = nullptr;

	if (bPausedByUs)
	{
		// The world is already gone when this runs from Deinitialize; un-pausing then is both
		// pointless and noisy, and the pause state dies with the world anyway.
		if (GetWorld())
		{
			UGameplayStatics::SetGamePaused(this, false);
		}
		bPausedByUs = false;
	}
}

void UStoryDirectorSubsystem::OnLifetimeExpired()
{
	UE_LOG(LogStory, Warning, TEXT("Story scene '%s' hit its MaxLifetimeSeconds (%.1fs) and is being closed."),
		*ActiveRequest.SceneId.ToString(), ActiveRequest.MaxLifetimeSeconds);

	CloseActiveScene();
}

// -------------------------------------------------------------------------------------------
// Shared scenes
// -------------------------------------------------------------------------------------------

void UStoryDirectorSubsystem::AttachNetSession(AStoryNetSession* Session)
{
	UWorld* World = GetWorld();

	// The authority of a dedicated server runs the conversation without ever seeing it; there is
	// no local player to build a widget for, and no input to take.
	if (!Session || IsHeadlessWorld(World))
	{
		return;
	}

	// Repeated calls for the session already on screen are normal: BeginPlay and a first OnRep both
	// route here. A repeat whose scene id has moved is not - on the authority BeginPlay runs from
	// inside SpawnActor, before BeginScene has told the session which scene it is - so that one
	// rebuilds rather than showing a widget loaded for a scene the session has since left.
	if (AttachedSession == Session && ActiveWidget && ActiveRequest.SceneId == Session->State.SceneId)
	{
		return;
	}

	// A replicated scene wins over anything this machine started for itself: the other players are
	// already reading it, and two dialogue widgets stacked on each other is nobody's scene.
	TearDownActive();

	const TSubclassOf<UStoryDialogueWidget> WidgetClass =
		ResolveDialogueWidgetClass(Session->WidgetClass, Session->State.SceneId);

	// The authority normally replicates tables it already resolved, and then these fallbacks do
	// nothing. They matter for a session started straight from BP with the project defaults left
	// implicit: every machine resolves the same project setting, so the scene still matches.
	const UStoryModuleSettings* Settings = UStoryModuleSettings::Get();

	UDataTable* CharacterTable = Session->CharacterTable;
	if (!CharacterTable && Settings)
	{
		CharacterTable = Settings->DefaultCharacterTable.LoadSynchronous();
	}

	UDataTable* DialogueTable = Session->DialogueTable;
	if (!DialogueTable && Settings)
	{
		DialogueTable = Settings->DefaultDialogueTable.LoadSynchronous();
	}

	APlayerController* PC = GetLocalPlayerController(World);

	UStoryDialogueWidget* Widget = PC
		? CreateWidget<UStoryDialogueWidget>(PC, WidgetClass)
		: CreateWidget<UStoryDialogueWidget>(GetGameInstance(), WidgetClass);

	if (!Widget)
	{
		UE_LOG(LogStory, Warning, TEXT("CreateWidget failed for shared scene '%s' with class '%s'."),
			*Session->State.SceneId.ToString(), *WidgetClass->GetName());
		return;
	}

	ActiveWidget = Widget;
	AttachedSession = Session;

	// The state push at the end of this function has to be applied whatever serial it carries -
	// including serial 0, and including a serial this machine already saw for the previous session.
	LastAppliedSerial = -1;

	// Not a local request, but the input-mode bookkeeping and the finished broadcast are both keyed
	// off one, so the session's setup is folded into the shape they expect.
	FStoryScenePlayRequest SharedRequest;
	SharedRequest.WidgetClass = Session->WidgetClass;
	SharedRequest.CharacterTable = CharacterTable;
	SharedRequest.DialogueTable = DialogueTable;
	SharedRequest.SceneId = Session->State.SceneId;
	SharedRequest.ZOrder = Session->ZOrder;
	SharedRequest.bTakeUIInput = Session->bTakeUIInput;
	SharedRequest.bBlockPlayerMovement = Session->bBlockPlayerMovement;
	SharedRequest.RestoreInputMode = Session->RestoreInputMode;
	SharedRequest.bOverrideCameraSettings = Session->bOverrideCameraSettings;
	SharedRequest.CameraSettings = Session->CameraSettings;
	SharedRequest.SyncMode = EStorySyncMode::Shared;
	SharedRequest.Instigator = Session;
	ActiveRequest = SharedRequest;

	Widget->AddToViewport(Session->ZOrder);

	// Before the scene is loaded: the widget must not pace a single line of its own, and the very
	// first thing PlayResolvedLines does is start one.
	Widget->SetExternallyDriven(true);

	// The component is the only object on this machine that may reach the server - a client can
	// only send an RPC through an actor it owns, and the session actor is owned by nobody. A widget
	// whose requests go nowhere is a conversation that draws but never answers, so a component that
	// has not replicated in yet is waited for rather than shrugged off.
	if (!BindWidgetToPlayer(Widget, UStoryPlayerComponent::GetLocal(this)))
	{
		UE_LOG(LogStory, Verbose,
			TEXT("Shared scene '%s': no UStoryPlayerComponent on this machine yet, retrying the binding."),
			*Session->State.SceneId.ToString());

		// A core ticker rather than a world timer, for the same reason the lifetime cap uses one:
		// a shared scene may run over a paused world, where the timer manager never ticks.
		TWeakObjectPtr<UStoryDirectorSubsystem> WeakThis(this);
		TWeakObjectPtr<UStoryDialogueWidget> WeakWidget(Widget);
		TWeakObjectPtr<AStoryNetSession> WeakSession(Session);

		FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda(
			[WeakThis, WeakWidget, WeakSession, Attempts = 0](float /*RealDeltaSeconds*/) mutable
			{
				UStoryDirectorSubsystem* Self = WeakThis.Get();
				UStoryDialogueWidget* GuardedWidget = WeakWidget.Get();
				AStoryNetSession* GuardedSession = WeakSession.Get();

				// Unregistering as soon as the scene this was started for is no longer the one on
				// screen is what stands in for ClearTimer here; nothing holds a handle for it.
				if (!Self || !GuardedWidget || !GuardedSession
					|| Self->AttachedSession != GuardedSession || Self->ActiveWidget != GuardedWidget)
				{
					return false;
				}

				if (BindWidgetToPlayer(GuardedWidget, UStoryPlayerComponent::GetLocal(Self)))
				{
					UE_LOG(LogStory, Verbose, TEXT("Shared scene '%s': player component found, requests are wired."),
						*GuardedSession->State.SceneId.ToString());
					return false;
				}

				// Past this point it is no longer replication latency. Kept running anyway - the
				// component may still arrive - but it stops being a silent wait.
				if (++Attempts == PlayerComponentRetriesBeforeWarning)
				{
					UE_LOG(LogStory, Warning,
						TEXT("Shared scene '%s': still no UStoryPlayerComponent after %.1fs; this player cannot advance the conversation."),
						*GuardedSession->State.SceneId.ToString(),
						PlayerComponentRetriesBeforeWarning * PlayerComponentRetrySeconds);
				}

				return true;
			}), PlayerComponentRetrySeconds);
	}

	// Same order as the local path, and for the same reason: the camera is spawned before anything
	// can pause the world.
	ApplySceneCamera(PC, SharedRequest);

	ApplyInputMode(PC, SharedRequest);

	OnSceneStarted.Broadcast(SharedRequest.SceneId);

	UE_LOG(LogStory, Log, TEXT("Shared story scene '%s' attached (widget '%s')."),
		*SharedRequest.SceneId.ToString(), *WidgetClass->GetName());

	// PlayScene would resolve the table and then start line 0 locally, which is exactly the
	// decision a driven widget is not allowed to make. The lines are handed over already resolved
	// so the widget has the scene without walking into it, and the state push right below moves it
	// to whatever line the session is really on.
	Widget->PlayResolvedLines(CharacterTable,
		UStoryDialogueLibrary::GetSceneLines(DialogueTable, Session->State.SceneId),
		Session->State.SceneId);

	// Guarded because an empty scene finishes inside PlayResolvedLines, and a BP listener on the
	// way through is free to have torn all of this down again.
	if (AttachedSession == Session && ActiveWidget == Widget)
	{
		OnNetSessionStateChanged(Session);
	}
}

void UStoryDirectorSubsystem::DetachNetSession(AStoryNetSession* Session)
{
	// Sessions from an earlier scene can still be unwinding; only the one on screen may end it.
	if (!Session || AttachedSession != Session)
	{
		return;
	}

	UWorld* World = GetWorld();

	// The session's own id wins where it has one: the authority attaches from BeginPlay, which runs
	// from inside SpawnActor and therefore before BeginScene names the scene, so ActiveRequest can
	// be holding the None it was built with. Whoever waits on the finish is waiting for that name.
	const FName FinishedSceneId = Session->State.SceneId.IsNone() ? ActiveRequest.SceneId : Session->State.SceneId;

	if (ActiveWidget)
	{
		// Unbind first: RemoveFromParent can end up destructing the widget, and a surviving
		// binding would then fire from a half-dead object.
		UnbindWidgetFromPlayer(ActiveWidget, UStoryPlayerComponent::GetLocal(this));
		ActiveWidget->RemoveFromParent();
		ActiveWidget = nullptr;
	}

	RestoreInputMode(GetLocalPlayerController(World));

	// This path deliberately does not go through TearDownActive - it inlines its own teardown - so
	// the camera hand-back has to be repeated here. Both calls are idempotent.
	RestoreSceneCamera();

	AttachedSession = nullptr;
	LastAppliedSerial = -1;

	// The same bookkeeping HandleSceneFinished does for a local scene, so a trigger with
	// bSkipIfAlreadyPlayed behaves the same either side of the network.
	if (!FinishedSceneId.IsNone())
	{
		MarkScenePlayed(FinishedSceneId);
	}

	OnSceneFinished.Broadcast(FinishedSceneId);

	// Deferred by one tick for the reason HandleSceneFinished defers: this usually runs from the
	// session's EndPlay or from inside a replication callback, and building the next widget from
	// in there would re-enter StartRequest while the shared scene is still unwinding.
	if (World)
	{
		World->GetTimerManager().SetTimerForNextTick(this, &UStoryDirectorSubsystem::PlayNextQueued);
	}
	else
	{
		PlayNextQueued();
	}
}

void UStoryDirectorSubsystem::OnNetSessionStateChanged(AStoryNetSession* Session)
{
	// State can arrive before the widget exists (the actor's first OnRep beats its BeginPlay on a
	// client) and after it is gone (a last push while the actor tears down).
	if (!Session || AttachedSession != Session || !ActiveWidget)
	{
		return;
	}

	const FStoryNetState& NetState = Session->State;

	// Flags first: they decide which rows are playable and which choices are offered, so the line
	// below has to be laid on top of the owner's world state, not the previous one.
	ActiveWidget->SetStoryFlags(NetState.Flags);

	if (NetState.bFinished)
	{
		ActiveWidget->FinishExternalScene();
		DetachNetSession(Session);
		return;
	}

	// The serial, not the row name, is what says "this is a new line". A scene that loops back to a
	// row it already played replicates an unchanged CurrentRow, and no client would notice; the
	// other way round, a push that only carried a flag or the reveal bit would restart the
	// typewriter on the line already on screen if the row name were the whole test.
	if (NetState.LineSerial != LastAppliedSerial && !NetState.CurrentRow.IsNone())
	{
		LastAppliedSerial = NetState.LineSerial;
		ActiveWidget->ShowExternalLine(NetState.CurrentRow, NetState.bLineRevealed);
	}
	else if (NetState.bLineRevealed)
	{
		// Same line, and the owner has since decided it is fully revealed - somebody clicked
		// through the typewriter on another machine.
		ActiveWidget->ApplyExternalReveal();
	}
}

// -------------------------------------------------------------------------------------------
// Flags
// -------------------------------------------------------------------------------------------

void UStoryDirectorSubsystem::BroadcastStageEvent(FName EventId, FName RowName)
{
	if (EventId.IsNone())
	{
		return;
	}

	UE_LOG(LogStory, Verbose, TEXT("StoryDirector: stage event '%s' from row '%s'."),
		*EventId.ToString(), *RowName.ToString());

	OnStageEvent.Broadcast(EventId, RowName);
}

void UStoryDirectorSubsystem::SetStoryFlag(FName Flag, bool bSet)
{
	if (Flag.IsNone())
	{
		return;
	}

	if (bSet)
	{
		StoryFlags.Add(Flag);
	}
	else
	{
		StoryFlags.Remove(Flag);
	}
}

bool UStoryDirectorSubsystem::HasStoryFlag(FName Flag) const
{
	return !Flag.IsNone() && StoryFlags.Contains(Flag);
}

void UStoryDirectorSubsystem::ClearStoryFlags()
{
	StoryFlags.Empty();
}

TArray<FName> UStoryDirectorSubsystem::GetStoryFlags() const
{
	TArray<FName> Out;
	Out.Reserve(StoryFlags.Num());
	for (const FName& Flag : StoryFlags)
	{
		Out.Add(Flag);
	}
	return Out;
}

void UStoryDirectorSubsystem::RestoreStoryFlags(const TArray<FName>& Flags)
{
	StoryFlags.Empty(Flags.Num());
	for (const FName& Flag : Flags)
	{
		if (!Flag.IsNone())
		{
			StoryFlags.Add(Flag);
		}
	}
}

bool UStoryDirectorSubsystem::HasPlayedScene(FName InSceneId) const
{
	return !InSceneId.IsNone() && PlayedScenes.Contains(InSceneId);
}

void UStoryDirectorSubsystem::MarkScenePlayed(FName InSceneId)
{
	if (!InSceneId.IsNone())
	{
		PlayedScenes.Add(InSceneId);
	}
}

TArray<FName> UStoryDirectorSubsystem::GetPlayedScenes() const
{
	TArray<FName> Out;
	Out.Reserve(PlayedScenes.Num());
	for (const FName& Scene : PlayedScenes)
	{
		Out.Add(Scene);
	}
	return Out;
}

void UStoryDirectorSubsystem::RestorePlayedScenes(const TArray<FName>& Scenes)
{
	PlayedScenes.Empty(Scenes.Num());
	for (const FName& Scene : Scenes)
	{
		if (!Scene.IsNone())
		{
			PlayedScenes.Add(Scene);
		}
	}
}
