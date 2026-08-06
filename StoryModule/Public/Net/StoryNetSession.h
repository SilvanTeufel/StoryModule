// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Engine/TimerHandle.h"
#include "GameFramework/Actor.h"
#include "Data/StoryTypes.h"
#include "StoryNetSession.generated.h"

class UDataTable;
class UStoryDialogueWidget;
class APlayerController;

/**
 * Everything a client needs to show the same moment of the conversation as everybody else.
 * Deliberately tiny - the text itself is already on every machine, in the DataTable.
 */
USTRUCT(BlueprintType)
struct STORYMODULE_API FStoryNetState
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "Story|Net")
	FName SceneId;

	/** Row the scene is on. None before the first line. */
	UPROPERTY(BlueprintReadOnly, Category = "Story|Net")
	FName CurrentRow;

	/**
	 * Bumped every time a line is (re)entered. Without it a scene that jumps back to a row it
	 * already played would replicate an unchanged CurrentRow and no client would notice.
	 */
	UPROPERTY(BlueprintReadOnly, Category = "Story|Net")
	int32 LineSerial = 0;

	/** The server considers the current line fully revealed; clients stop typing. */
	UPROPERTY(BlueprintReadOnly, Category = "Story|Net")
	bool bLineRevealed = false;

	UPROPERTY(BlueprintReadOnly, Category = "Story|Net")
	bool bFinished = false;

	/** Story flags set so far, so a late joiner and the HUD see the same world state. */
	UPROPERTY(BlueprintReadOnly, Category = "Story|Net")
	TArray<FName> Flags;
};

DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(FOnStoryNetStateChanged, const FStoryNetState&, NewState);

/**
 * Server-authoritative owner of one shared conversation.
 *
 * Spawned by the trigger (or by BP) on the authority when a scene runs in EStorySyncMode::Shared,
 * replicated to everyone, destroyed when the scene ends. It walks the scene using
 * StoryProgression, so its idea of "the next line" is identical to the one a widget would
 * compute on its own in local mode.
 *
 * Input arrives through UStoryPlayerComponent, which is what gives a client the ownership it
 * needs to reach the server at all. Whoever gets there first wins: the first advance moves the
 * line for everybody, the first choice picked is the choice, the first minigame result counts.
 */
UCLASS()
class STORYMODULE_API AStoryNetSession : public AActor
{
	GENERATED_BODY()

public:
	AStoryNetSession();

	virtual void GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const override;
	virtual void BeginPlay() override;
	virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;

	/** The session currently running in this world, or null. */
	UFUNCTION(BlueprintPure, Category = "Story|Net", meta = (WorldContext = "WorldContextObject"))
	static AStoryNetSession* GetActive(const UObject* WorldContextObject);

	/**
	 * Authority only. Spawns nothing itself - call on a freshly spawned session to load the
	 * scene and start the first line. Fails loudly and destroys the actor when the scene is empty.
	 */
	void BeginScene(const FStoryScenePlayRequest& Request);

	// -- Input from a player, already validated as authority-side ------------------------------
	//
	// ForLineSerial is the line the sender was looking at. Anything that does not match the line
	// the scene is on now is stale and is dropped: with two players it is entirely normal for a
	// second report to arrive after the first has already moved the scene, and applying it would
	// silently consume the line that just started.

	/** Reveal the current line if it is still typing, otherwise move on. */
	void HandleAdvance(APlayerController* From, int32 ForLineSerial);

	void HandlePickChoice(APlayerController* From, int32 VisibleChoiceIndex, int32 ForLineSerial);

	/** First result reported wins; later ones, and ones for a line already left, are dropped. */
	void HandleMinigameResult(APlayerController* From, bool bSuccess, float Score, int32 ForLineSerial);

	/** Abandon the scene for everyone. */
	void HandleClose(APlayerController* From);

	// -- Replicated state ----------------------------------------------------------------------

	UPROPERTY(ReplicatedUsing = OnRep_State, BlueprintReadOnly, Category = "Story|Net")
	FStoryNetState State;

	/** Scene setup. Replicated so a late joiner can build the widget without asking anyone. */
	UPROPERTY(Replicated, BlueprintReadOnly, Category = "Story|Net")
	TObjectPtr<UDataTable> CharacterTable = nullptr;

	UPROPERTY(Replicated, BlueprintReadOnly, Category = "Story|Net")
	TObjectPtr<UDataTable> DialogueTable = nullptr;

	UPROPERTY(Replicated, BlueprintReadOnly, Category = "Story|Net")
	TSubclassOf<UStoryDialogueWidget> WidgetClass;

	UPROPERTY(Replicated, BlueprintReadOnly, Category = "Story|Net")
	bool bTakeUIInput = true;

	/** Replicated for the same reason as the camera: every machine holds its own player still. */
	UPROPERTY(Replicated, BlueprintReadOnly, Category = "Story|Net")
	bool bBlockPlayerMovement = true;

	/** Each machine restores its own input mode, so this has to travel with the scene. */
	UPROPERTY(Replicated, BlueprintReadOnly, Category = "Story|Net")
	EStoryRestoreInputMode RestoreInputMode = EStoryRestoreInputMode::Auto;

	UPROPERTY(Replicated, BlueprintReadOnly, Category = "Story|Net")
	int32 ZOrder = 100;

	/**
	 * The scene's camera setup, replicated because every machine frames the conversation for itself:
	 * the avatars stand in the same places on all of them, but the camera is a local view and there
	 * is nothing to replicate about where it ends up. Without these two a designer's cinematic scene
	 * would play on the listen server and nowhere else.
	 */
	UPROPERTY(Replicated, BlueprintReadOnly, Category = "Story|Net")
	bool bOverrideCameraSettings = false;

	UPROPERTY(Replicated, BlueprintReadOnly, Category = "Story|Net")
	FStoryCameraSettings CameraSettings;

	/** Fires on every machine whenever the replicated state moves. */
	UPROPERTY(BlueprintAssignable, Category = "Story|Net")
	FOnStoryNetStateChanged OnStateChanged;

	UFUNCTION(BlueprintPure, Category = "Story|Net")
	const FStoryNetState& GetState() const { return State; }

protected:
	UFUNCTION()
	void OnRep_State();

private:
	/**
	 * Server-only: the scene, resolved once. Clients read their own copy from the table.
	 *
	 * A UPROPERTY even though it never replicates: the rows carry a VoiceOver and a MinigameClass,
	 * and outside a UPROPERTY the collector cannot see them. The DataTable usually keeps them
	 * alive by coincidence, which is exactly the kind of bug that only shows up once someone
	 * unloads the table mid-scene.
	 */
	UPROPERTY(Transient)
	TArray<FStoryResolvedLine> Lines;

	TSet<FName> ServerFlags;

	int32 CurrentIndex = INDEX_NONE;

	/** Guards against two players' RPCs landing in the same frame and double-advancing. */
	int32 ResolvedSerial = 0;

	/** Cleared when a line starts; set by the first accepted minigame result. */
	bool bMinigameResolvedForLine = false;

	FTimerHandle HoldTimer;

	/**
	 * True when an input still refers to the line the scene is on. INDEX_NONE is accepted so a
	 * caller with no session view (a Blueprint driving the session directly) is not locked out.
	 */
	bool IsForCurrentLine(int32 ForLineSerial, const TCHAR* What, const APlayerController* From) const;

	void ServerStartLine(int32 Index);
	void ServerRevealCurrentLine();
	void ServerContinueFrom(FName GotoRow);
	void ServerFinish();

	/** bWaitForInput = false lines are paced by the server so nobody runs ahead. */
	void OnHoldElapsed();

	void PublishState();
};
