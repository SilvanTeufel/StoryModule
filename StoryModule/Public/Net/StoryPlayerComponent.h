// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Components/ActorComponent.h"
#include "StoryPlayerComponent.generated.h"

class AStoryNetSession;
class APlayerController;

/**
 * A client's hand on the shared conversation.
 *
 * It exists for one structural reason: a client may only send a server RPC through an actor it
 * owns, and nobody owns the session actor. A PlayerController is owned by exactly one client, so
 * the RPCs live on a component of it and forward to the session on the far side.
 *
 * The server adds one to every PlayerController when a shared scene opens, so no project has to
 * change its PlayerController blueprint. Adding it there by hand is fine too - the automatic path
 * skips controllers that already have one.
 */
UCLASS(ClassGroup = (Story), meta = (BlueprintSpawnableComponent))
class STORYMODULE_API UStoryPlayerComponent : public UActorComponent
{
	GENERATED_BODY()

public:
	UStoryPlayerComponent();

	/** The component belonging to this machine's own player, or null. */
	UFUNCTION(BlueprintPure, Category = "Story|Net", meta = (WorldContext = "WorldContextObject"))
	static UStoryPlayerComponent* GetLocal(const UObject* WorldContextObject);

	/**
	 * Authority only. Gives every current PlayerController a component, and remembers to do the
	 * same for anyone who joins later. Safe to call repeatedly.
	 */
	static void EnsureOnAllPlayers(UWorld* World);

	// -- Client -> server ----------------------------------------------------------------------
	//
	// Every one of these carries the line serial the player was actually looking at. Without it the
	// server can only ask "is a line current", which is not the same question: two players finishing
	// the same minigame a few milliseconds apart send two reports, the first moves the scene on, and
	// the second lands on the line that just started and ends it before anyone has seen it. Measured,
	// not theorised - a two-player run cleared ten minigames in half the expected time that way.

	/** Reveal the line if it is still typing, otherwise move the whole party to the next one. */
	UFUNCTION(Server, Reliable, BlueprintCallable, Category = "Story|Net")
	void ServerAdvance(int32 ForLineSerial);

	UFUNCTION(Server, Reliable, BlueprintCallable, Category = "Story|Net")
	void ServerPickChoice(int32 VisibleChoiceIndex, int32 ForLineSerial);

	UFUNCTION(Server, Reliable, BlueprintCallable, Category = "Story|Net")
	void ServerReportMinigame(bool bSuccess, float Score, int32 ForLineSerial);

	UFUNCTION(Server, Reliable, BlueprintCallable, Category = "Story|Net")
	void ServerCloseScene();

	// -- Local widget plumbing -------------------------------------------------------------------
	// The director binds the local widget's request delegates to these, which is the whole reason
	// they are UFUNCTIONs with these exact signatures.

	UFUNCTION()
	void HandleAdvanceRequested();

	UFUNCTION()
	void HandleChoiceRequested(int32 VisibleChoiceIndex);

	UFUNCTION()
	void HandleMinigameReported(bool bSuccess, float Score);

private:
	APlayerController* GetOwningController() const;

	/** Null on a client that has not received the session actor yet. */
	AStoryNetSession* FindSession() const;

	/** The line this machine is currently showing, or INDEX_NONE when there is no session. */
	int32 GetLocalLineSerial() const;
};
