// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#include "Net/StoryNetSession.h"

#include "Blueprint/StoryDialogueLibrary.h"
#include "Data/StoryProgression.h"
#include "Data/StoryTypes.h"
// Testing FStoryLineRow::MinigameClass against nullptr goes through TSubclassOf's UClass*
// conversion, which calls T::StaticClass() - a forward declaration is not enough here.
#include "Minigames/StoryMinigameWidgetBase.h"
#include "Net/StoryPlayerComponent.h"
#include "Settings/StoryModuleSettings.h"
#include "StoryLog.h"
#include "System/StoryDirectorSubsystem.h"
#include "Widgets/StoryDialogueWidget.h"

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Engine/DataTable.h"
#include "Engine/Engine.h"
#include "Engine/EngineBaseTypes.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "GameFramework/PlayerController.h"
#include "Math/UnrealMathUtility.h"
#include "Net/UnrealNetwork.h"
#include "Templates/SubclassOf.h"
#include "TimerManager.h"
#include "UObject/CoreNet.h"
#include "UObject/NameTypes.h"

namespace StoryNetSessionLocal
{
	/** Last-resort typing speed when neither the row, the character nor the project settings name one. */
	constexpr float FallbackCharactersPerSecond = 34.f;

	/**
	 * Every server-side wait goes through a timer, never a direct call, so the smallest one still
	 * has to be a real duration: SetTimer with a rate of zero clears the handle instead of firing it,
	 * which would strand a text-less beat row forever.
	 */
	constexpr float MinTimerSeconds = 0.01f;

	/** Nothing here should be dropping under a second of latency; 10 Hz is plenty for one FName. */
	constexpr float StateUpdateFrequency = 10.f;

	static FString DescribeController(const APlayerController* From)
	{
		return From ? From->GetName() : FString(TEXT("<unknown controller>"));
	}

	/** Same test the widget uses before LaunchMinigame: an explicit class wins, otherwise the kind. */
	static bool RowWantsMinigame(const FStoryLineRow& Row)
	{
		return Row.MinigameClass != nullptr || Row.Minigame != EStoryMinigameKind::None;
	}

	/**
	 * How long a client is expected to spend typing this row, resolving the speed the same way
	 * UStoryDialogueWidget::BeginTypingCurrentLine does: row, then character, then project setting.
	 *
	 * An estimate, and knowingly a slightly short one: it ignores the widget's punctuation pauses and
	 * the fact that an LLM row types text the table does not contain. Short is the harmless
	 * direction - the reveal that follows snaps a still-typing client to the end of the line, which
	 * is exactly what has to happen to a slow machine, whereas being long would leave every client
	 * finished and waiting on a server that thinks the words are still coming.
	 */
	static float EstimateTypingSeconds(const FStoryLineRow& Row, UDataTable* CharacterTable)
	{
		float EffectiveCPS = Row.CharactersPerSecond;

		if (EffectiveCPS <= 0.f && !Row.SpeakerId.IsNone())
		{
			FStoryCharacterRow CharacterRow;
			if (UStoryDialogueLibrary::FindCharacterRow(CharacterTable, Row.SpeakerId, CharacterRow))
			{
				EffectiveCPS = CharacterRow.CharactersPerSecond;
			}
		}

		if (EffectiveCPS <= 0.f)
		{
			const UStoryModuleSettings* Settings = UStoryModuleSettings::Get();
			EffectiveCPS = Settings ? Settings->DefaultCharactersPerSecond : FallbackCharactersPerSecond;
		}

		// The setting is clamped above zero in the editor, but a config file is not.
		if (EffectiveCPS <= 0.f)
		{
			EffectiveCPS = FallbackCharactersPerSecond;
		}

		return Row.Line.ToString().Len() / FMath::Max(1.f, EffectiveCPS);
	}
}

AStoryNetSession::AStoryNetSession()
{
	// Nothing here polls: the scene moves on player input or on a timer.
	PrimaryActorTick.bCanEverTick = false;
	PrimaryActorTick.bStartWithTickEnabled = false;

	bReplicates = true;

	// A conversation is a global event, and the actor has no meaningful location to be culled
	// against - it is spawned wherever the trigger happens to sit.
	bAlwaysRelevant = true;
	SetReplicateMovement(false);

	SetNetUpdateFrequency(StoryNetSessionLocal::StateUpdateFrequency);

	// NetDormancy is left at the default on purpose: a dormant actor needs FlushNetDormancy before
	// every single change, and PublishState is already explicit about pushing updates.
}

void AStoryNetSession::GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const
{
	Super::GetLifetimeReplicatedProps(OutLifetimeProps);

	DOREPLIFETIME(AStoryNetSession, State);
	DOREPLIFETIME(AStoryNetSession, CharacterTable);
	DOREPLIFETIME(AStoryNetSession, DialogueTable);
	DOREPLIFETIME(AStoryNetSession, WidgetClass);
	DOREPLIFETIME(AStoryNetSession, bTakeUIInput);
	DOREPLIFETIME(AStoryNetSession, bBlockPlayerMovement);
	DOREPLIFETIME(AStoryNetSession, RestoreInputMode);
	DOREPLIFETIME(AStoryNetSession, ZOrder);
	DOREPLIFETIME(AStoryNetSession, bOverrideCameraSettings);
	DOREPLIFETIME(AStoryNetSession, CameraSettings);
}

void AStoryNetSession::BeginPlay()
{
	Super::BeginPlay();

	// Clients only. Their initial property bunch has already been applied by the time BeginPlay
	// runs, so the scene id and tables are there to build a widget from.
	//
	// The authority is the opposite case: BeginPlay runs from inside SpawnActor, before the caller
	// has had a chance to call BeginScene, so there is nothing to attach to yet - it would build a
	// widget for scene 'None' and warn about a scene with no lines. BeginScene attaches instead,
	// once it actually knows what it is playing.
	//
	// A dedicated server does neither: it has no local player to show anything to.
	if (!HasAuthority() && GetNetMode() != NM_DedicatedServer)
	{
		if (UStoryDirectorSubsystem* Director = UStoryDirectorSubsystem::Get(this))
		{
			Director->AttachNetSession(this);
		}
	}

	if (HasAuthority())
	{
		// Without a component on their PlayerController a client has no owned actor to send a server
		// RPC through, so it could see the conversation but never advance it.
		UStoryPlayerComponent::EnsureOnAllPlayers(GetWorld());
	}
}

void AStoryNetSession::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
	// Unconditional: the director tears the local widget down and ignores a session it never
	// attached, and a client that is only now losing the actor still has a widget to remove.
	if (UStoryDirectorSubsystem* Director = UStoryDirectorSubsystem::Get(this))
	{
		Director->DetachNetSession(this);
	}

	if (const UWorld* World = GetWorld())
	{
		World->GetTimerManager().ClearTimer(HoldTimer);
	}
	HoldTimer.Invalidate();

	Super::EndPlay(EndPlayReason);
}

AStoryNetSession* AStoryNetSession::GetActive(const UObject* WorldContextObject)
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

	for (TActorIterator<AStoryNetSession> It(World); It; ++It)
	{
		AStoryNetSession* Session = *It;

		// A finished session lingers for half a second so its final state can replicate, and the
		// iterator still hands it out while it is being torn down.
		if (IsValid(Session))
		{
			return Session;
		}
	}

	return nullptr;
}

// ---------------------------------------------------------------------------------------------
// Scene setup
// ---------------------------------------------------------------------------------------------

void AStoryNetSession::BeginScene(const FStoryScenePlayRequest& Request)
{
	if (!HasAuthority())
	{
		UE_LOG(LogStory, Error,
			TEXT("StoryNetSession::BeginScene('%s') called without authority; only the server owns a shared scene."),
			*Request.SceneId.ToString());
		return;
	}

	// Replicated so a client - including one that joins mid-scene - can build its widget from the
	// session alone, without the trigger that started it ever reaching that machine.
	CharacterTable = Request.CharacterTable;
	DialogueTable = Request.DialogueTable;
	WidgetClass = Request.WidgetClass;
	bTakeUIInput = Request.bTakeUIInput;
	bBlockPlayerMovement = Request.bBlockPlayerMovement;
	RestoreInputMode = Request.RestoreInputMode;
	ZOrder = Request.ZOrder;
	bOverrideCameraSettings = Request.bOverrideCameraSettings;
	CameraSettings = Request.CameraSettings;

	Lines = UStoryDialogueLibrary::GetSceneLines(DialogueTable, Request.SceneId);

	// Branches taken in earlier scenes have to gate this one. On a listen server or in standalone
	// the director holds those durable flags; on a dedicated server it holds none and the scene
	// simply starts from an empty set.
	if (const UStoryDirectorSubsystem* Director = UStoryDirectorSubsystem::Get(this))
	{
		for (const FName& Flag : Director->GetStoryFlags())
		{
			if (!Flag.IsNone())
			{
				ServerFlags.Add(Flag);
			}
		}
	}

	if (Lines.Num() == 0)
	{
		UE_LOG(LogStory, Warning,
			TEXT("StoryNetSession: scene '%s' resolved to no lines; nothing to share."),
			*Request.SceneId.ToString());

		// Nobody has this actor yet - BeginScene runs on the frame it spawned - so there is no
		// final state anyone could be waiting for and it can go immediately.
		ServerFinish();
		Destroy();
		return;
	}

	State.SceneId = Request.SceneId;

	// The local attach has already happened, from BeginPlay inside SpawnActor - before this function
	// existed to name the scene. On a listen server or in standalone the host is therefore holding a
	// widget built for a session with no scene id and no tables, which resolved either no lines at
	// all or, with a project default table configured, every line in it. Now that the id has moved,
	// the guard in AttachNetSession lets that widget be rebuilt for the scene really starting. A
	// remote client needs none of this: its properties replicate in before its own BeginPlay.
	if (GetNetMode() != NM_DedicatedServer)
	{
		if (UStoryDirectorSubsystem* Director = UStoryDirectorSubsystem::Get(this))
		{
			Director->AttachNetSession(this);
		}
	}

	// Attaching broadcasts OnSceneStarted, and a listener there is allowed to close the scene again
	// before it has played a line.
	if (State.bFinished)
	{
		return;
	}

	// StoryProgression, not a local walk: this is the exact function the widget uses in local mode,
	// which is what keeps "the next line" from meaning two different things.
	ServerStartLine(StoryProgression::NextPlayableIndex(Lines, 0, ServerFlags));
}

// ---------------------------------------------------------------------------------------------
// Server-side line flow
// ---------------------------------------------------------------------------------------------

void AStoryNetSession::ServerStartLine(int32 Index)
{
	if (!Lines.IsValidIndex(Index))
	{
		ServerFinish();
		return;
	}

	CurrentIndex = Index;

	const FName RowName = Lines[Index].RowName;
	const FStoryLineRow& Row = Lines[Index].Row;

	if (!Row.SetFlag.IsNone())
	{
		ServerFlags.Add(Row.SetFlag);
	}

	// A new line has its own minigame, and the previous line's pacing timer must not survive into it.
	bMinigameResolvedForLine = false;

	if (const UWorld* World = GetWorld())
	{
		World->GetTimerManager().ClearTimer(HoldTimer);
	}

	State.CurrentRow = RowName;

	// Bumped even when the row name is unchanged: a scene that jumps back to a line it already
	// played would otherwise replicate an identical struct and no client would restart the line.
	++State.LineSerial;
	State.bLineRevealed = false;

	State.Flags.Reset(ServerFlags.Num());
	for (const FName& Flag : ServerFlags)
	{
		State.Flags.Add(Flag);
	}

	// The server runs no typewriter - it cannot know how long any particular client takes to type a
	// line, since fonts, frame rate and an LLM rewrite all change the length. What it can do is
	// estimate, and it has to: a row that waits for input still needs the reveal to land on its own.
	// Without it the server would still think the line was mid-typing long after every client had
	// finished, so the player's first press would spend itself revealing an already-complete line
	// and only the second one would advance. Arming this for every row costs one timer and buys the
	// same one-press-per-line feel the local path has.
	//
	// Two phases share one handle: this first shot covers the typing estimate, OnHoldElapsed turns
	// it into the reveal, and ServerRevealCurrentLine re-arms the handle for HoldSeconds - but only
	// for a row that does not wait for input. See OnHoldElapsed.
	if (UWorld* World = GetWorld())
	{
		const float TypingSeconds = StoryNetSessionLocal::EstimateTypingSeconds(Row, CharacterTable);

		World->GetTimerManager().SetTimer(HoldTimer, this, &AStoryNetSession::OnHoldElapsed,
			FMath::Max(TypingSeconds, StoryNetSessionLocal::MinTimerSeconds), false);
	}

	// Last: PublishState fans out into the local widget on a listen server, and a listener there is
	// allowed to close the scene. Everything this line owns is already set up by the time that runs.
	PublishState();
}

void AStoryNetSession::ServerRevealCurrentLine()
{
	if (!HasAuthority() || State.bLineRevealed || !Lines.IsValidIndex(CurrentIndex))
	{
		return;
	}

	// Copied and snapshotted before publishing: OnRep_State reaches the local widget, whose
	// listeners may end the scene, and Lines / CurrentIndex would then be gone from under us.
	const FStoryLineRow Row = Lines[CurrentIndex].Row;
	const int32 RevealedSerial = State.LineSerial;

	State.bLineRevealed = true;
	PublishState();

	if (State.bFinished || State.LineSerial != RevealedSerial)
	{
		return;
	}

	// A row that waits for input is finished waiting for the words, not for the player.
	if (Row.bWaitForInput)
	{
		return;
	}

	// Choices and the minigame own the line from the reveal onwards; a hold that fired underneath
	// them would skip the branch the player is being asked for.
	TArray<int32> VisibleChoices;
	StoryProgression::CollectVisibleChoices(Row, ServerFlags, VisibleChoices);
	if (VisibleChoices.Num() > 0)
	{
		return;
	}

	if (StoryNetSessionLocal::RowWantsMinigame(Row) && !bMinigameResolvedForLine)
	{
		return;
	}

	// The hold starts when the words are complete, mirroring the widget's Revealing -> Holding step.
	// Arming it here rather than in ServerStartLine is what gives a player who clicked through the
	// typewriter the full HoldSeconds instead of whatever was left of the estimate.
	if (UWorld* World = GetWorld())
	{
		World->GetTimerManager().SetTimer(HoldTimer, this, &AStoryNetSession::OnHoldElapsed,
			FMath::Max(Row.HoldSeconds, StoryNetSessionLocal::MinTimerSeconds), false);
	}
}

void AStoryNetSession::OnHoldElapsed()
{
	if (!HasAuthority() || State.bFinished || !Lines.IsValidIndex(CurrentIndex))
	{
		return;
	}

	// State.bLineRevealed is the phase flag for the shared handle. Phase one ends the typing estimate
	// and hands over to ServerRevealCurrentLine, which re-arms for HoldSeconds; phase two ends that
	// hold and moves the scene on. Reusing the replicated flag instead of a second bool keeps a
	// player who advanced early on exactly this path - their reveal arms the hold the same way, so
	// the line is never held twice and never skipped.
	if (!State.bLineRevealed)
	{
		ServerRevealCurrentLine();
		return;
	}

	const FStoryLineRow Row = Lines[CurrentIndex].Row;

	// ServerRevealCurrentLine refuses to arm the hold for these, but a flag set between the reveal
	// and now can make a choice visible after the fact.
	TArray<int32> VisibleChoices;
	StoryProgression::CollectVisibleChoices(Row, ServerFlags, VisibleChoices);
	if (VisibleChoices.Num() > 0)
	{
		return;
	}

	if (StoryNetSessionLocal::RowWantsMinigame(Row) && !bMinigameResolvedForLine)
	{
		return;
	}

	// The timer and a player's RPC can land in the same frame; whichever gets here first owns the
	// transition and the other sees its own serial already spent.
	if (ResolvedSerial == State.LineSerial)
	{
		return;
	}
	ResolvedSerial = State.LineSerial;

	ServerContinueFrom(Row.GotoRow);
}

void AStoryNetSession::ServerContinueFrom(FName GotoRow)
{
	if (!Lines.IsValidIndex(CurrentIndex))
	{
		ServerFinish();
		return;
	}

	if (Lines[CurrentIndex].Row.bEndScene)
	{
		ServerFinish();
		return;
	}

	// Everything that moves the line does so through a timer or an RPC, never by calling straight
	// back into ServerStartLine from inside it, so a goto cycle in the data spins one line per frame
	// instead of recursing until the stack runs out.
	ServerStartLine(StoryProgression::ResolveNextIndex(Lines, CurrentIndex, GotoRow, ServerFlags));
}

void AStoryNetSession::ServerFinish()
{
	if (!HasAuthority() || State.bFinished)
	{
		return;
	}

	if (const UWorld* World = GetWorld())
	{
		World->GetTimerManager().ClearTimer(HoldTimer);
	}

	State.bFinished = true;
	PublishState();

	// The durable flag set lives on the director, so a branch taken in a shared scene still gates
	// the next one. On a dedicated server this is the only place the flags land at all.
	if (UStoryDirectorSubsystem* Director = UStoryDirectorSubsystem::Get(this))
	{
		for (const FName& Flag : ServerFlags)
		{
			Director->SetStoryFlag(Flag, true);
		}
	}

	// Destroying right here is the classic mistake: the actor channel would close in the same frame
	// the final state was written, so bFinished would never reach a client and every one of them
	// would sit on the last line of a scene that is already over. A short life span lets the last
	// update go out first, and EndPlay still tells the local director to tear the widget down.
	SetLifeSpan(0.5f);
}

// ---------------------------------------------------------------------------------------------
// Player input
// ---------------------------------------------------------------------------------------------

bool AStoryNetSession::IsForCurrentLine(int32 ForLineSerial, const TCHAR* What, const APlayerController* From) const
{
	// INDEX_NONE means "the sender had no session view", which happens for a Blueprint that drives
	// the session directly. Those callers get the old behaviour rather than being silently ignored.
	if (ForLineSerial == INDEX_NONE || ForLineSerial == State.LineSerial)
	{
		return true;
	}

	// The ordinary case, not an error: two players acting within the same round trip means the
	// second one is answering a line the scene has already left.
	UE_LOG(LogStory, Verbose,
		TEXT("StoryNetSession: %s from %s was for line %d, the scene is on %d - dropped."),
		What, From ? *From->GetName() : TEXT("<none>"), ForLineSerial, State.LineSerial);
	return false;
}

void AStoryNetSession::HandleAdvance(APlayerController* From, int32 ForLineSerial)
{
	if (!HasAuthority())
	{
		UE_LOG(LogStory, Error, TEXT("StoryNetSession::HandleAdvance called without authority."));
		return;
	}

	if (State.bFinished || !Lines.IsValidIndex(CurrentIndex))
	{
		return;
	}

	if (!IsForCurrentLine(ForLineSerial, TEXT("advance"), From))
	{
		return;
	}

	// The first press reveals, the second advances - the same two-step the local widget gives a
	// player who clicks through a typewriter. Reveal is idempotent, so two players pressing in the
	// same frame need no serial guard here.
	if (!State.bLineRevealed)
	{
		ServerRevealCurrentLine();
		return;
	}

	const FStoryLineRow Row = Lines[CurrentIndex].Row;

	TArray<int32> VisibleChoices;
	StoryProgression::CollectVisibleChoices(Row, ServerFlags, VisibleChoices);
	if (VisibleChoices.Num() > 0)
	{
		// A branch has to be picked, not clicked past.
		UE_LOG(LogStory, Verbose,
			TEXT("StoryNetSession: advance from %s ignored, row '%s' is offering %d choice(s)."),
			*StoryNetSessionLocal::DescribeController(From), *State.CurrentRow.ToString(), VisibleChoices.Num());
		return;
	}

	if (StoryNetSessionLocal::RowWantsMinigame(Row) && !bMinigameResolvedForLine)
	{
		UE_LOG(LogStory, Verbose,
			TEXT("StoryNetSession: advance from %s ignored, row '%s' is waiting for a minigame result."),
			*StoryNetSessionLocal::DescribeController(From), *State.CurrentRow.ToString());
		return;
	}

	// Two players advancing in the same frame would otherwise move the scene two lines.
	if (ResolvedSerial == State.LineSerial)
	{
		UE_LOG(LogStory, Verbose,
			TEXT("StoryNetSession: advance from %s ignored, line serial %d has already been resolved."),
			*StoryNetSessionLocal::DescribeController(From), State.LineSerial);
		return;
	}
	ResolvedSerial = State.LineSerial;

	ServerContinueFrom(Row.GotoRow);
}

void AStoryNetSession::HandlePickChoice(APlayerController* From, int32 VisibleChoiceIndex, int32 ForLineSerial)
{
	if (!HasAuthority())
	{
		UE_LOG(LogStory, Error, TEXT("StoryNetSession::HandlePickChoice called without authority."));
		return;
	}

	if (State.bFinished || !Lines.IsValidIndex(CurrentIndex))
	{
		return;
	}

	if (!IsForCurrentLine(ForLineSerial, TEXT("choice"), From))
	{
		return;
	}

	// The buttons only exist once the line is complete, so a pick before that is a stale click from
	// a client that is a line behind.
	if (!State.bLineRevealed)
	{
		UE_LOG(LogStory, Verbose,
			TEXT("StoryNetSession: choice %d from %s ignored, row '%s' is not revealed yet."),
			VisibleChoiceIndex, *StoryNetSessionLocal::DescribeController(From), *State.CurrentRow.ToString());
		return;
	}

	const FStoryLineRow Row = Lines[CurrentIndex].Row;

	TArray<int32> VisibleChoices;
	StoryProgression::CollectVisibleChoices(Row, ServerFlags, VisibleChoices);
	if (VisibleChoices.Num() == 0)
	{
		UE_LOG(LogStory, Verbose,
			TEXT("StoryNetSession: choice %d from %s ignored, row '%s' offers none."),
			VisibleChoiceIndex, *StoryNetSessionLocal::DescribeController(From), *State.CurrentRow.ToString());
		return;
	}

	// The index is a position in the flag-filtered list, so a client whose flag set has drifted can
	// legitimately send one we do not have.
	if (!VisibleChoices.IsValidIndex(VisibleChoiceIndex))
	{
		UE_LOG(LogStory, Warning,
			TEXT("StoryNetSession: choice %d from %s is out of range on row '%s' (%d visible)."),
			VisibleChoiceIndex, *StoryNetSessionLocal::DescribeController(From), *State.CurrentRow.ToString(),
			VisibleChoices.Num());
		return;
	}

	const int32 RowChoiceIndex = VisibleChoices[VisibleChoiceIndex];
	if (!Row.Choices.IsValidIndex(RowChoiceIndex))
	{
		UE_LOG(LogStory, Warning,
			TEXT("StoryNetSession: choice %d from %s maps to row index %d, which row '%s' does not have."),
			VisibleChoiceIndex, *StoryNetSessionLocal::DescribeController(From), RowChoiceIndex,
			*State.CurrentRow.ToString());
		return;
	}

	// First pick wins; the second player's click lands on a line that has already moved.
	if (ResolvedSerial == State.LineSerial)
	{
		UE_LOG(LogStory, Verbose,
			TEXT("StoryNetSession: choice %d from %s ignored, line serial %d has already been resolved."),
			VisibleChoiceIndex, *StoryNetSessionLocal::DescribeController(From), State.LineSerial);
		return;
	}
	ResolvedSerial = State.LineSerial;

	const FStoryChoice Choice = Row.Choices[RowChoiceIndex];

	if (!Choice.SetFlag.IsNone())
	{
		ServerFlags.Add(Choice.SetFlag);
	}

	ServerContinueFrom(Choice.GotoRow);
}

void AStoryNetSession::HandleMinigameResult(APlayerController* From, bool bSuccess, float Score, int32 ForLineSerial)
{
	if (!HasAuthority())
	{
		UE_LOG(LogStory, Error, TEXT("StoryNetSession::HandleMinigameResult called without authority."));
		return;
	}

	if (State.bFinished || !Lines.IsValidIndex(CurrentIndex))
	{
		return;
	}

	if (!IsForCurrentLine(ForLineSerial, TEXT("minigame result"), From))
	{
		return;
	}

	// First result wins. Both players run their own copy of the minigame and both report, so the
	// second report is not an error - it is simply the slower player, and it must not be allowed to
	// overwrite the win flag or move the scene a second time.
	if (bMinigameResolvedForLine)
	{
		UE_LOG(LogStory, Verbose,
			TEXT("StoryNetSession: minigame result from %s dropped, row '%s' was already resolved."),
			*StoryNetSessionLocal::DescribeController(From), *State.CurrentRow.ToString());
		return;
	}

	if (ResolvedSerial == State.LineSerial)
	{
		return;
	}

	bMinigameResolvedForLine = true;
	ResolvedSerial = State.LineSerial;

	const FStoryLineRow Row = Lines[CurrentIndex].Row;

	const FName ResultFlag = bSuccess ? Row.MinigameWinFlag : Row.MinigameLoseFlag;
	if (!ResultFlag.IsNone())
	{
		ServerFlags.Add(ResultFlag);
	}

	UE_LOG(LogStory, Log, TEXT("StoryNetSession: row '%s' minigame %s (score %.2f), reported by %s."),
		*State.CurrentRow.ToString(), bSuccess ? TEXT("won") : TEXT("lost"), Score,
		*StoryNetSessionLocal::DescribeController(From));

	const FName ResultRow = bSuccess ? Row.MinigameWinRow : Row.MinigameLoseRow;

	if (ResultRow.IsNone())
	{
		// Nothing authored for this result, so the row's own flow decides - bEndScene first, then
		// GotoRow, then the next playable line. ResolveNextIndex(None) alone would skip both.
		ServerContinueFrom(Row.GotoRow);
		return;
	}

	// An authored result row is a plain jump, exactly like the widget's GotoRowOrNext(ResultRow):
	// it deliberately does not consult bEndScene or the row's own GotoRow.
	ServerStartLine(StoryProgression::ResolveNextIndex(Lines, CurrentIndex, ResultRow, ServerFlags));
}

void AStoryNetSession::HandleClose(APlayerController* From)
{
	if (!HasAuthority())
	{
		UE_LOG(LogStory, Error, TEXT("StoryNetSession::HandleClose called without authority."));
		return;
	}

	UE_LOG(LogStory, Log, TEXT("StoryNetSession: scene '%s' closed by %s."),
		*State.SceneId.ToString(), *StoryNetSessionLocal::DescribeController(From));

	ServerFinish();
}

// ---------------------------------------------------------------------------------------------
// Replication
// ---------------------------------------------------------------------------------------------

void AStoryNetSession::PublishState()
{
	if (!HasAuthority())
	{
		return;
	}

	// The default 10 Hz consideration window would otherwise sit on a line change for up to a tenth
	// of a second, which reads as input lag on the client that pressed the key.
	ForceNetUpdate();

	// A listen server and a standalone game never receive their own replication, so OnRep_State
	// would never run there and the host's own widget would stay parked on the first line.
	if (GetNetMode() != NM_DedicatedServer)
	{
		OnRep_State();
	}
}

void AStoryNetSession::OnRep_State()
{
	OnStateChanged.Broadcast(State);

	if (UStoryDirectorSubsystem* Director = UStoryDirectorSubsystem::Get(this))
	{
		Director->OnNetSessionStateChanged(this);
	}
}
