// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Blueprint/UserWidget.h"
#include "Data/StoryTypes.h"
#include "StoryDialogueWidget.generated.h"

class AStoryAvatarActor;
class UDataTable;
class UTextBlock;
class UBorder;
class UPanelWidget;
class UStoryCharacterSlotWidget;
class UStoryChoiceEntryWidget;
class UStoryMinigameWidgetBase;

DECLARE_DYNAMIC_MULTICAST_DELEGATE_TwoParams(FOnStoryLineStarted, FName, RowName, FName, SpeakerId);
DECLARE_DYNAMIC_MULTICAST_DELEGATE_TwoParams(FOnStoryLineFinished, FName, RowName, FName, SpeakerId);
DECLARE_DYNAMIC_MULTICAST_DELEGATE_TwoParams(FOnStoryChoicePicked, int32, ChoiceIndex, FName, GotoRow);
DECLARE_DYNAMIC_MULTICAST_DELEGATE_ThreeParams(FOnStoryMinigameResult, EStoryMinigameKind, Kind, bool, bSuccess, float, Score);
DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(FOnStorySceneFinished, FName, SceneId);

// Raised instead of acting, while the widget is externally driven. Something else - normally
// UStoryPlayerComponent - turns these into a request to whoever owns the progress.
DECLARE_DYNAMIC_MULTICAST_DELEGATE(FOnStoryAdvanceRequested);
DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(FOnStoryChoiceRequested, int32, VisibleChoiceIndex);
DECLARE_DYNAMIC_MULTICAST_DELEGATE_TwoParams(FOnStoryMinigameReported, bool, bSuccess, float, Score);

/**
 * A conversation between several characters inside a single widget.
 *
 * The widget owns one slot per participant found in the scene. Exactly one of them speaks at
 * a time: that slot gets BeginSpeaking, which starts the lip-sync driver writing to the
 * portrait's material, and EndSpeaking when the line is over. Everything else - typewriter,
 * branching, minigames, optional LLM rewrites - hangs off that loop.
 *
 * Optional BP bindings. Anything missing is built programmatically, so the class is usable
 * with an empty widget tree:
 *   UBorder      DialogueBorder
 *   UPanelWidget SlotsPanel        character slots are added here
 *   UTextBlock   SpeakerNameText
 *   UTextBlock   DialogueText
 *   UTextBlock   ContinueHint
 *   UPanelWidget ChoicesPanel      choice entries are added here
 *   UPanelWidget MinigameHost      the minigame widget is added here
 */
UCLASS(BlueprintType, Blueprintable)
class STORYMODULE_API UStoryDialogueWidget : public UUserWidget
{
	GENERATED_BODY()

public:
	UStoryDialogueWidget(const FObjectInitializer& ObjectInitializer);

	/**
	 * The programmatic layout has to be built here, not in NativeConstruct.
	 * UUserWidget::RebuildWidget() snapshots WidgetTree->RootWidget exactly once and substitutes
	 * an SSpacer when it is still null; NativeConstruct only runs after that snapshot, so a tree
	 * built there is orphaned and never renders.
	 */
	virtual bool Initialize() override;

	virtual void NativeConstruct() override;
	virtual void NativeDestruct() override;
	virtual void NativeTick(const FGeometry& MyGeometry, float InDeltaTime) override;
	virtual FReply NativeOnMouseButtonDown(const FGeometry& InGeometry, const FPointerEvent& InMouseEvent) override;
	virtual FReply NativeOnKeyDown(const FGeometry& InGeometry, const FKeyEvent& InKeyEvent) override;

	// -- Playback ---------------------------------------------------------------------------

	/**
	 * Load a scene from DataTables and start it.
	 * SceneId None plays every row of the table, ordered by SceneId then Order.
	 */
	UFUNCTION(BlueprintCallable, Category = "Story")
	void PlayScene(UDataTable* InCharacterTable, UDataTable* InDialogueTable, FName InSceneId);

	/** Start a scene assembled in code/BP instead of coming from a dialogue table. */
	UFUNCTION(BlueprintCallable, Category = "Story")
	void PlayResolvedLines(UDataTable* InCharacterTable, const TArray<FStoryResolvedLine>& InLines, FName InSceneId);

	/**
	 * One click's worth of progress: finish the reveal if still typing, otherwise move on.
	 * No-op while a minigame or a choice prompt owns the screen.
	 */
	UFUNCTION(BlueprintCallable, Category = "Story")
	void Advance();

	/** Reveal the rest of the current line at once. */
	UFUNCTION(BlueprintCallable, Category = "Story")
	void RevealAll();

	/** Abandon the scene. Fires OnSceneFinished. */
	UFUNCTION(BlueprintCallable, Category = "Story")
	void StopScene();

	/** Clear text, stop timers, close mouths. Keeps the loaded scene so it can be replayed. */
	UFUNCTION(BlueprintCallable, Category = "Story")
	void ResetScene();

	UFUNCTION(BlueprintPure, Category = "Story")
	EStoryPlaybackState GetPlaybackState() const { return PlaybackState; }

	UFUNCTION(BlueprintPure, Category = "Story")
	FName GetCurrentSceneId() const { return SceneId; }

	UFUNCTION(BlueprintPure, Category = "Story")
	FName GetCurrentRowName() const;

	UFUNCTION(BlueprintPure, Category = "Story")
	FName GetCurrentSpeakerId() const;

	/** The slot showing a given character, or null. */
	UFUNCTION(BlueprintPure, Category = "Story")
	UStoryCharacterSlotWidget* GetSlotForSpeaker(FName InSpeakerId) const;

	// -- Choices / minigame ------------------------------------------------------------------

	/** Pick choice N of the current line. Index refers to the visible (flag-filtered) list. */
	UFUNCTION(BlueprintCallable, Category = "Story")
	void PickChoice(int32 VisibleChoiceIndex);

	/** Called by the hosted minigame. Safe to call from BP to force a result. */
	UFUNCTION(BlueprintCallable, Category = "Story")
	void FinishMinigame(bool bSuccess, float Score);

	// -- External control (shared/replicated scenes) -------------------------------------------

	/**
	 * Hand the progress to somebody else.
	 *
	 * A driven widget still types, still shows choices and still runs minigames - all of that is
	 * presentation and input, and has to stay local to feel responsive. What it stops doing is
	 * deciding: it never picks the next line, never applies a choice, never routes a minigame
	 * result. Those become OnAdvanceRequested / OnChoiceRequested / OnMinigameReported, and the
	 * scene only moves when ShowExternalLine is called back.
	 */
	UFUNCTION(BlueprintCallable, Category = "Story|Net")
	void SetExternallyDriven(bool bDriven);

	UFUNCTION(BlueprintPure, Category = "Story|Net")
	bool IsExternallyDriven() const { return bExternallyDriven; }

	/**
	 * Play this row now. Only meaningful while externally driven.
	 * bAlreadyRevealed skips the typewriter, which is what a client joining mid-line needs.
	 */
	UFUNCTION(BlueprintCallable, Category = "Story|Net")
	void ShowExternalLine(FName RowName, bool bAlreadyRevealed);

	/** The owner says the current line is fully revealed. */
	UFUNCTION(BlueprintCallable, Category = "Story|Net")
	void ApplyExternalReveal();

	/** The owner says the scene is over. Fires OnSceneFinished like a local end would. */
	UFUNCTION(BlueprintCallable, Category = "Story|Net")
	void FinishExternalScene();

	/** Replace the flag set wholesale, so a driven widget matches the owner's world state. */
	UFUNCTION(BlueprintCallable, Category = "Story|Net")
	void SetStoryFlags(const TArray<FName>& Flags);

	UPROPERTY(BlueprintAssignable, Category = "Story|Net")
	FOnStoryAdvanceRequested OnAdvanceRequested;

	UPROPERTY(BlueprintAssignable, Category = "Story|Net")
	FOnStoryChoiceRequested OnChoiceRequested;

	UPROPERTY(BlueprintAssignable, Category = "Story|Net")
	FOnStoryMinigameReported OnMinigameReported;

	// -- Story flags -------------------------------------------------------------------------

	/**
	 * Flags gate lines and choices. The widget keeps its own set and mirrors it into the
	 * director subsystem when one exists, so branches survive between scenes.
	 */
	UFUNCTION(BlueprintCallable, Category = "Story|Flags")
	void SetStoryFlag(FName Flag, bool bSet = true);

	UFUNCTION(BlueprintPure, Category = "Story|Flags")
	bool HasStoryFlag(FName Flag) const;

	// -- Delegates ---------------------------------------------------------------------------

	UPROPERTY(BlueprintAssignable, Category = "Story|Events")
	FOnStoryLineStarted OnLineStarted;

	UPROPERTY(BlueprintAssignable, Category = "Story|Events")
	FOnStoryLineFinished OnLineFinished;

	UPROPERTY(BlueprintAssignable, Category = "Story|Events")
	FOnStoryChoicePicked OnChoicePicked;

	UPROPERTY(BlueprintAssignable, Category = "Story|Events")
	FOnStoryMinigameResult OnMinigameResult;

	UPROPERTY(BlueprintAssignable, Category = "Story|Events")
	FOnStorySceneFinished OnSceneFinished;

	// -- Configuration -----------------------------------------------------------------------

	/** Fallback typing speed when neither the row nor the character overrides it. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Text", meta = (ClampMin = "1.0", ClampMax = "400.0"))
	float CharactersPerSecond = 34.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Text")
	EStoryCaretStyle CaretStyle = EStoryCaretStyle::Bar;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Text", meta = (ClampMin = "0.5", ClampMax = "12.0"))
	float CaretBlinkHz = 3.f;

	/** Put "Name: " in front of the line inside DialogueText. Off when a name label is bound. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Text")
	bool bPrefixSpeakerNameInLine = false;

	/** Extra mid-line pause after sentence punctuation, in seconds. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Text", meta = (ClampMin = "0.0", ClampMax = "2.0"))
	float PunctuationPause = 0.16f;

	/**
	 * When a line's text finishes typing, its voice-over keeps playing instead of being cut on the
	 * same frame (only the mouth stops with the words). For a line that waits for input the voice
	 * simply rings out until the player advances; for an auto-advancing line the hold is extended to
	 * at least this long while a voice is still playing, so the audio is not chopped at the end.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Text", meta = (ClampMin = "0.0", ClampMax = "10.0"))
	float VoiceTailSeconds = 2.5f;

	// -- Media ---------------------------------------------------------------------------------

	/**
	 * Shown instead of the continue hint while a line is waiting out a video clip.
	 *
	 * Skipping is deliberately two clicks, not one. A clip runs with the same click-to-advance the
	 * rest of the conversation uses, and a player tapping through dialogue would otherwise throw
	 * the video away with the click they meant for the previous line - so the first click only
	 * arms the skip, and says so.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Media")
	FText MediaSkipHintText = NSLOCTEXT("StoryModule", "MediaSkipHint", "Skip Video");

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Media")
	FText MediaSkipConfirmText = NSLOCTEXT("StoryModule", "MediaSkipConfirm", "Sure you want to skip?");

	/** Seconds the armed skip stays armed before it goes back to asking. 0 keeps it armed. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Media", meta = (ClampMin = "0.0", ClampMax = "30.0"))
	float MediaSkipArmSeconds = 5.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Text")
	FText ContinueHintText;

	/**
	 * Groesse des Dialogkastens, solange ein Clip die Szene haelt.
	 *
	 * Waehrend eines Video-Beats steht nur der Skip-Hinweis darin - der Kasten in voller
	 * Groesse verdeckt dabei einen guten Teil des Films. Null laesst ihn unveraendert.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Media")
	FVector2D MediaHoldBoxSize = FVector2D(360.f, 64.f);

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Input")
	bool bClickAdvances = true;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Input")
	bool bAnyKeyAdvances = true;

	/** Class used for each portrait. Defaults to UStoryCharacterSlotWidget. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Slots")
	TSubclassOf<UStoryCharacterSlotWidget> CharacterSlotClass;

	/**
	 * Pixel size of one on-screen portrait. Deliberately small: a character presented here is the
	 * one *without* a body in the level, and it should read as an inset next to the conversation
	 * rather than compete with the characters standing in the room.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Slots")
	FVector2D ScreenPortraitSize = FVector2D(112.f, 112.f);

	/** Which corner the on-screen portraits cluster in. Top-left by default. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Slots")
	TEnumAsByte<EHorizontalAlignment> ScreenPortraitHAlign = HAlign_Left;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Slots")
	TEnumAsByte<EVerticalAlignment> ScreenPortraitVAlign = VAlign_Top;

	/** Distance of the portrait cluster from the edges of the screen. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Slots")
	FMargin ScreenPortraitMargin = FMargin(24.f, 24.f, 0.f, 0.f);

	/** Hard cap on simultaneous portraits. Participants beyond it get no slot and are logged. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Slots", meta = (ClampMin = "1", ClampMax = "8"))
	int32 MaxCharacterSlots = 4;

	/**
	 * Present a character on its AStoryAvatarActor when the level has one for it, instead of giving
	 * it a portrait in this widget. Characters without an avatar keep their on-screen portrait, so a
	 * scene can put one speaker on a screen and stand the next one in the room.
	 *
	 * The text, the choices and the minigames stay here either way - only the face moves.
	 * Turning this off keeps everything on screen without touching the level.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Slots")
	bool bUseWorldAvatars = true;

	/** Class used for each branch button. Defaults to UStoryChoiceEntryWidget. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Choices")
	TSubclassOf<UStoryChoiceEntryWidget> ChoiceEntryClass;

	/**
	 * Size of the frame a hosted minigame is given, centred on screen. A minigame is a panel the
	 * player works inside; stretched across the whole width it reads as the UI having changed
	 * rather than as something opening inside the conversation.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Minigame")
	FVector2D MinigameFrameSize = FVector2D(680.f, 420.f);

	/** Nudges the minigame frame off dead centre. The default lifts it clear of the dialogue box. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Minigame")
	FMargin MinigameFrameMargin = FMargin(0.f, 0.f, 0.f, 140.f);

	/** Portraits every participant keeps, ordered as the slots panel lays them out. */
	UPROPERTY(BlueprintReadOnly, Transient, Category = "Story|Slots")
	TArray<TObjectPtr<UStoryCharacterSlotWidget>> CharacterSlots;

	// -- BP hooks ----------------------------------------------------------------------------

	UFUNCTION(BlueprintImplementableEvent, Category = "Story|Events")
	void OnSceneStartedBP(FName InSceneId);

	UFUNCTION(BlueprintImplementableEvent, Category = "Story|Events")
	void OnPlaybackStateChanged(EStoryPlaybackState NewState);

	UFUNCTION(BlueprintImplementableEvent, Category = "Story|Events")
	void OnChoicesShown(int32 NumChoices);

protected:
	UPROPERTY(meta = (BindWidgetOptional))
	TObjectPtr<UBorder> DialogueBorder;

	UPROPERTY(meta = (BindWidgetOptional))
	TObjectPtr<UPanelWidget> SlotsPanel;

	UPROPERTY(meta = (BindWidgetOptional))
	TObjectPtr<UTextBlock> SpeakerNameText;

	UPROPERTY(meta = (BindWidgetOptional))
	TObjectPtr<UTextBlock> DialogueText;

	UPROPERTY(meta = (BindWidgetOptional))
	TObjectPtr<UTextBlock> ContinueHint;

	UPROPERTY(meta = (BindWidgetOptional))
	TObjectPtr<UPanelWidget> ChoicesPanel;

	UPROPERTY(meta = (BindWidgetOptional))
	TObjectPtr<UPanelWidget> MinigameHost;

	/** Builds a usable layout for whichever bindings the BP left out. */
	void BuildFallbackLayout();

	/**
	 * Pushes the frame sizes onto whatever Size Box wraps the bound host, so the settings work for a
	 * designer's own widget tree and not only for the built-in layout.
	 */
	void ApplyFrameSizes();

	/** Bound to every choice entry; routes the index into PickChoice. */
	UFUNCTION()
	void HandleChoiceClicked(int32 ChoiceIndex);

private:
	// -- Scene data --------------------------------------------------------------------------

	UPROPERTY(Transient)
	TObjectPtr<UDataTable> CharacterTable = nullptr;

	UPROPERTY(Transient)
	TObjectPtr<UDataTable> DialogueTable = nullptr;

	UPROPERTY(Transient)
	FName SceneId;

	/** Scene lines in play order. Branching moves the index around inside this array. */
	UPROPERTY(Transient)
	TArray<FStoryResolvedLine> Lines;

	UPROPERTY(Transient)
	TObjectPtr<UStoryMinigameWidgetBase> ActiveMinigame = nullptr;

	UPROPERTY(Transient)
	TArray<TObjectPtr<UStoryChoiceEntryWidget>> ChoiceEntries;

	/** Visible choice index -> index into the current row's Choices array. */
	TArray<int32> VisibleChoiceMap;

	TSet<FName> StoryFlags;

	// -- Playback state ----------------------------------------------------------------------

	EStoryPlaybackState PlaybackState = EStoryPlaybackState::Idle;

	int32 CurrentLineIndex = INDEX_NONE;

	/** Text being typed out, already resolved (LLM reply or authored line). */
	FString CurrentText;
	int32 RevealedCount = 0;

	/** Time budget carried between frames so the reveal rate is frame-rate independent. */
	float RevealAccumulator = 0.f;
	float SecondsPerCharacter = 0.03f;

	/** Extra one-shot delay owed to punctuation. */
	float PunctuationDebt = 0.f;

	/** Countdown in the Holding state. */
	float HoldRemaining = 0.f;

	/**
	 * Set while the current line is waiting out a video clip it started (FStoryMediaCue::
	 * bHoldLineUntilFinished). The Holding countdown does not run while it is up, so the line ends
	 * when the clip does rather than on its own HoldSeconds.
	 */
	bool bHoldingForMedia = false;

	/**
	 * The camera target a running cue asked for, held until the clip is actually playing.
	 *
	 * Swinging the camera the moment the cue is issued would move the shot off the characters
	 * while the line that triggers the clip is still being read and the sky is still empty - the
	 * player watches the scene leave for a video that has not started. The clip takes a moment to
	 * open; the camera waits for it.
	 */
	FName PendingMediaFocusTag;

	/**
	 * Set while the current line carries a cue that has not fired yet because it is waiting for
	 * the player (EStoryMediaTrigger::AfterInput). Cleared the moment it fires, so a line cannot
	 * start the same clip twice.
	 */
	bool bLineMediaCuePending = false;

	/** First click on a skippable clip arms it; the second one takes it. See MediaSkipHintText. */
	bool bMediaSkipArmed = false;

	/** Groesse des Dialogkastens vor dem Videohalt, um sie danach wiederherzustellen. */
	FVector2D DialogueBoxSizeBeforeHold = FVector2D::ZeroVector;

	/** Ob DialogueBoxSizeBeforeHold einen gueltigen Wert traegt. */
	bool bHasDialogueBoxSizeBeforeHold = false;

	/** Counts the armed skip back down to unarmed. */
	float MediaSkipArmRemaining = 0.f;

	/**
	 * The cue that started the clip this scene is showing, so teardown knows whether it was asked
	 * to stop with the scene and how long the fade out is. Only meaningful while a clip runs.
	 */
	FStoryMediaCue ActiveMediaCue;

	/** Guards against re-entrant advancing from inside a delegate. */
	bool bAdvancing = false;

	/** While true the widget presents and reports, but never decides. See SetExternallyDriven. */
	bool bExternallyDriven = false;

	/** Invalidated on every scene change so a late LLM reply cannot stomp a new scene. */
	int32 GenerationToken = 0;

	/** Row name -> generated text, so a revisited row does not pay for a second request. */
	TMap<FName, FString> GeneratedTextCache;

	// -- Internals ---------------------------------------------------------------------------

	void SetPlaybackState(EStoryPlaybackState NewState);

	/** Collect participants of the loaded scene and hand each one a slot - on screen or in the level. */
	void PrepareCharacterSlots();

	UStoryCharacterSlotWidget* AcquireSlot(int32 SlotIndex);

	/** The slot an avatar in the level is hosting for this speaker, or null. */
	UStoryCharacterSlotWidget* GetWorldSlotForSpeaker(FName InSpeakerId) const;

	/**
	 * Tell every avatar this scene engaged that it is over and forget them.
	 *
	 * Has to run on every path that ends a scene, and there are more of those than there are
	 * broadcasts of OnSceneFinished - a widget torn out of the viewport mid-line only gets
	 * NativeDestruct. An avatar left behind would keep a portrait lit and a voice-over playing in a
	 * level nobody is having a conversation in any more.
	 */
	void ReleaseWorldAvatars();

	/**
	 * Speakers this scene is presenting in the level. Weak on purpose: an avatar can be streamed
	 * out or destroyed mid-scene, and the only right answer to that is for the character to quietly
	 * stop having a face.
	 */
	TMap<FName, TWeakObjectPtr<AStoryAvatarActor>> WorldAvatars;

	bool LookupCharacter(FName InSpeakerId, FStoryCharacterRow& OutRow) const;

	/** Index into Lines for a row name, or INDEX_NONE. */
	int32 IndexOfRow(FName RowName) const;

	/** Skip forward over lines whose flag gates fail. Returns the next playable index. */
	int32 NextPlayableIndex(int32 FromIndex) const;

	void StartLineAtIndex(int32 Index);

	/** Fires the row's media cue and its stage event. Both are no-ops when the row leaves them empty. */
	void ApplyLineCues(const FStoryLineRow& Row, FName RowName);

	/** Runs one cue: opens/stops the clip and remembers what to clean up. */
	void RunMediaCue(const FStoryMediaCue& Cue);

	/**
	 * Fires the current line's deferred cue and parks the line on it. Returns true when the line
	 * is now waiting for the clip and the caller must not advance.
	 */
	bool FireDeferredMediaCue();

	/**
	 * Puts the line into the wait-for-the-clip state. Returns false when there is nothing to wait
	 * for - a cue that did not open, a looping clip, or a row that never asked.
	 */
	bool BeginMediaHold(const FStoryLineRow& Row);

	/** Stops a clip this scene started, if its cue asked to be stopped with the scene. */
	void StopSceneMedia();

	/**
	 * The click that lands on a line waiting out a clip. Returns true when it was spent on the skip
	 * prompt - arming it, or taking it - and the caller must not advance the line itself.
	 */
	bool HandleMediaSkipInput();

	/** Puts the right prompt on the continue hint while a clip is holding the line. */
	void UpdateMediaSkipHint();

	/** Schrumpft den Dialogkasten waehrend eines Videohalts und stellt ihn danach wieder her. */
	void ApplyMediaHoldBoxSize(bool bHolding);

	/** Ends the wait: releases the gate, hands the camera back and stops the clip. */
	void ReleaseMediaHold(bool bStopClip);
	void BeginTypingCurrentLine();
	void TickReveal(float DeltaSeconds);
	void OnLineFullyRevealed();

	/** Decide what comes after the current line: choices, minigame, goto, next, or end. */
	void ContinueAfterLine();

	/** Jump to GotoRow when set, otherwise the next playable line. */
	void GotoRowOrNext(FName GotoRow);

	void ShowChoices();
	void ClearChoices();

	void LaunchMinigame();
	void ClearMinigame();

	void UpdateDialogueTextDisplay(bool bForceFull);
	FString CaretGlyph() const;

	/** Stop the mouth of whoever is talking. */
	void SilenceAllSlots();

	/** Ask the LLM for this line's text; the authored text is used on any failure. */
	void RequestGeneratedLine(int32 LineIndex);
	void ApplyGeneratedLine(int32 LineIndex, int32 Token, const FString& GeneratedText);
};
