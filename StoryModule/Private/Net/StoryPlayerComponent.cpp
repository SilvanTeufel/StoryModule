// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#include "Net/StoryPlayerComponent.h"

#include "Net/StoryNetSession.h"
#include "StoryLog.h"

#include "Engine/Engine.h"
#include "Engine/EngineBaseTypes.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "GameFramework/GameModeBase.h"
#include "GameFramework/PlayerController.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/WeakObjectPtrTemplates.h"

namespace StoryPlayerComponentLocal
{
	/** Gives one controller its component, if it does not already carry one. */
	static void AttachTo(APlayerController* PC)
	{
		if (!PC)
		{
			return;
		}

		// A project is free to put one on its PlayerController blueprint; that one wins and this
		// leaves it alone.
		if (PC->FindComponentByClass<UStoryPlayerComponent>())
		{
			return;
		}

		UStoryPlayerComponent* Component = NewObject<UStoryPlayerComponent>(PC);
		if (!Component)
		{
			UE_LOG(LogStory, Error, TEXT("StoryPlayerComponent: could not create a component for '%s'."), *PC->GetName());
			return;
		}

		// Order matters. RegisterComponent is what hands the component to the replication system,
		// and it reads the replicated flag as it does so - marking it afterwards leaves a component
		// that exists on the server only, so the client never gets an object to send RPCs from.
		Component->SetIsReplicated(true);
		Component->RegisterComponent();

		UE_LOG(LogStory, Verbose, TEXT("StoryPlayerComponent: attached to '%s'."), *PC->GetName());
	}

	/** Late joiners get exactly what the sweep hands out; PostLogin only ever runs on the authority. */
	static void OnPostLogin(AGameModeBase* /*GameMode*/, APlayerController* NewPlayer)
	{
		AttachTo(NewPlayer);
	}

	/**
	 * Bound once for the world that opens a scene, not once per scene, because the event is a single
	 * global object: rebinding it per session would stack duplicate hooks that all race to add the
	 * same component.
	 */
	static FDelegateHandle PostLoginHandle;
	static FDelegateHandle WorldCleanupHandle;
	static TWeakObjectPtr<UWorld> HookedWorld;

	/**
	 * Both events are engine globals that outlive the game, and what they hold is a plain function
	 * pointer into this module. Left bound, the hook would go on attaching components to the next
	 * session this process starts, and it would call into this module's code once that has been
	 * unloaded - which recompiling the plugin from the editor does while the process keeps running.
	 * Removing a handler from inside its own broadcast is explicitly allowed.
	 */
	static void OnHookedWorldCleanup(UWorld* World, bool /*bSessionEnded*/, bool /*bCleanupResources*/)
	{
		if (!World || World != HookedWorld.Get())
		{
			return;
		}

		FGameModeEvents::GameModePostLoginEvent.Remove(PostLoginHandle);
		FWorldDelegates::OnWorldCleanup.Remove(WorldCleanupHandle);

		PostLoginHandle.Reset();
		WorldCleanupHandle.Reset();
		HookedWorld.Reset();
	}
}

UStoryPlayerComponent::UStoryPlayerComponent()
{
	// Pure message plumbing: every entry point is an RPC or a delegate, nothing polls.
	PrimaryComponentTick.bCanEverTick = false;
	PrimaryComponentTick.bStartWithTickEnabled = false;

	// The whole point of this component is being a replicated, client-owned route to the server;
	// without this the Server RPCs below are silently dropped.
	SetIsReplicatedByDefault(true);
}

UStoryPlayerComponent* UStoryPlayerComponent::GetLocal(const UObject* WorldContextObject)
{
	if (!WorldContextObject || !GEngine)
	{
		return nullptr;
	}

	// ReturnNull rather than the asserting variants: BP can hand us a CDO or a stale object.
	UWorld* World = GEngine->GetWorldFromContextObject(WorldContextObject, EGetWorldErrorMode::ReturnNull);
	if (!World)
	{
		return nullptr;
	}

	// GetFirstLocalPlayerController, not GetFirstPlayerController: on a listen server the latter can
	// hand back a remote client's controller, which this machine may not send RPCs through.
	APlayerController* PC = GEngine->GetFirstLocalPlayerController(World);
	if (!PC)
	{
		return nullptr;
	}

	return PC->FindComponentByClass<UStoryPlayerComponent>();
}

void UStoryPlayerComponent::EnsureOnAllPlayers(UWorld* World)
{
	// Adding a component on a client would produce one that exists nowhere else and whose RPCs go
	// to a server object that was never created.
	if (!World || World->GetNetMode() == NM_Client)
	{
		return;
	}

	for (FConstPlayerControllerIterator It = World->GetPlayerControllerIterator(); It; ++It)
	{
		StoryPlayerComponentLocal::AttachTo(It->Get());
	}

	// The sweep above only sees the players who are here right now. Somebody who connects while the
	// scene is running receives the session actor and builds the widget from it, but without a
	// component of their own they own no actor to send a Server RPC through - they could read the
	// conversation for the rest of the scene without ever being able to advance it.
	if (!StoryPlayerComponentLocal::PostLoginHandle.IsValid())
	{
		StoryPlayerComponentLocal::HookedWorld = World;

		StoryPlayerComponentLocal::PostLoginHandle =
			FGameModeEvents::GameModePostLoginEvent.AddStatic(&StoryPlayerComponentLocal::OnPostLogin);

		// The hook belongs to this world and dies with it; a later one re-arms it from here.
		StoryPlayerComponentLocal::WorldCleanupHandle =
			FWorldDelegates::OnWorldCleanup.AddStatic(&StoryPlayerComponentLocal::OnHookedWorldCleanup);
	}
}

// ---------------------------------------------------------------------------------------------
// Client -> server
// ---------------------------------------------------------------------------------------------

void UStoryPlayerComponent::ServerAdvance_Implementation(int32 ForLineSerial)
{
	AStoryNetSession* Session = FindSession();
	if (!Session)
	{
		// Normal on the tail of a scene: the session is destroyed the moment it finishes, and an
		// in-flight advance from either player arrives after that.
		UE_LOG(LogStory, Verbose, TEXT("StoryPlayerComponent: ServerAdvance dropped, no session is running."));
		return;
	}

	Session->HandleAdvance(GetOwningController(), ForLineSerial);
}

void UStoryPlayerComponent::ServerPickChoice_Implementation(int32 VisibleChoiceIndex, int32 ForLineSerial)
{
	AStoryNetSession* Session = FindSession();
	if (!Session)
	{
		UE_LOG(LogStory, Verbose, TEXT("StoryPlayerComponent: ServerPickChoice(%d) dropped, no session is running."),
			VisibleChoiceIndex);
		return;
	}

	Session->HandlePickChoice(GetOwningController(), VisibleChoiceIndex, ForLineSerial);
}

void UStoryPlayerComponent::ServerReportMinigame_Implementation(bool bSuccess, float Score, int32 ForLineSerial)
{
	AStoryNetSession* Session = FindSession();
	if (!Session)
	{
		UE_LOG(LogStory, Verbose, TEXT("StoryPlayerComponent: ServerReportMinigame dropped, no session is running."));
		return;
	}

	Session->HandleMinigameResult(GetOwningController(), bSuccess, Score, ForLineSerial);
}

void UStoryPlayerComponent::ServerCloseScene_Implementation()
{
	AStoryNetSession* Session = FindSession();
	if (!Session)
	{
		UE_LOG(LogStory, Verbose, TEXT("StoryPlayerComponent: ServerCloseScene dropped, no session is running."));
		return;
	}

	Session->HandleClose(GetOwningController());
}

// ---------------------------------------------------------------------------------------------
// Local widget plumbing
// ---------------------------------------------------------------------------------------------
// Deliberately not special-cased for a listen server: a Server RPC invoked on the authority simply
// runs its _Implementation locally, so the host takes the identical path a remote client does.

// The serial is read here, at the moment the player acted, rather than being passed down from the
// widget: this is the last point that still knows what THIS machine was showing. By the time the
// RPC lands the server may already be a line further on, and that difference is the whole signal.

void UStoryPlayerComponent::HandleAdvanceRequested()
{
	ServerAdvance(GetLocalLineSerial());
}

void UStoryPlayerComponent::HandleChoiceRequested(int32 VisibleChoiceIndex)
{
	ServerPickChoice(VisibleChoiceIndex, GetLocalLineSerial());
}

void UStoryPlayerComponent::HandleMinigameReported(bool bSuccess, float Score)
{
	ServerReportMinigame(bSuccess, Score, GetLocalLineSerial());
}

int32 UStoryPlayerComponent::GetLocalLineSerial() const
{
	const AStoryNetSession* Session = FindSession();
	return Session ? Session->GetState().LineSerial : INDEX_NONE;
}

// ---------------------------------------------------------------------------------------------
// Internals
// ---------------------------------------------------------------------------------------------

APlayerController* UStoryPlayerComponent::GetOwningController() const
{
	return Cast<APlayerController>(GetOwner());
}

AStoryNetSession* UStoryPlayerComponent::FindSession() const
{
	return AStoryNetSession::GetActive(this);
}
