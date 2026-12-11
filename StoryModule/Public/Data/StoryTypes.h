// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Data/StoryStageTypes.h"
#include "Engine/DataTable.h"
#include "Templates/SubclassOf.h"
#include "UObject/SoftObjectPtr.h"
#include "StoryTypes.generated.h"

class UMaterialInterface;
class UTexture2D;
class USoundBase;
class UMediaSource;
class UStoryMinigameWidgetBase;
class UStoryDialogueWidget;

/**
 * Everything in this file is prefixed so it never collides with the single-speaker
 * Story* types that already live in RTSUnitTemplate (FStoryWidgetTable, FStoryQueueItem,
 * EStoryCursorType, ...). Both plugins can be enabled in the same project.
 */

// ---------------------------------------------------------------------------------------------
// Enums
// ---------------------------------------------------------------------------------------------

/** Blinking caret appended to text while it is being typed out. */
UENUM(BlueprintType)
enum class EStoryCaretStyle : uint8
{
	None		UMETA(DisplayName = "None"),
	Bar			UMETA(DisplayName = "Bar (|)"),
	Block		UMETA(DisplayName = "Block"),
	Underscore	UMETA(DisplayName = "Underscore (_)")
};

/** Where a character portrait sits inside the dialogue widget. */
UENUM(BlueprintType)
enum class EStoryPortraitSide : uint8
{
	/** Placed in declaration order, filling left to right. */
	Auto	UMETA(DisplayName = "Auto"),
	Left	UMETA(DisplayName = "Left"),
	Center	UMETA(DisplayName = "Center"),
	Right	UMETA(DisplayName = "Right")
};

/** How the mouth-open value that drives the portrait material is produced. */
UENUM(BlueprintType)
enum class EStoryLipSyncMode : uint8
{
	/** Off. The Speaking parameter still toggles, MouthOpen stays at 0. */
	None			UMETA(DisplayName = "None"),
	/**
	 * Derived from the letter currently being revealed by the typewriter. Free, deterministic
	 * and always in sync with the visible text, so this is the default.
	 */
	TextDriven		UMETA(DisplayName = "Text Driven (visemes from letters)"),
	/**
	 * Amplitude envelope of the voice-over audio component. Needs the SoundWave to have
	 * amplitude envelope analysis baked in; falls back to Oscillator when no value arrives.
	 */
	AudioEnvelope	UMETA(DisplayName = "Audio Envelope"),
	/** Cheap noise-shaped oscillator. Use when there is no text cadence to follow. */
	Oscillator		UMETA(DisplayName = "Oscillator")
};

/**
 * Coarse viseme index written to the material so a portrait can swap mouth shapes from
 * a flipbook/atlas instead of only scaling one open value.
 * Preston-Blair-ish set; keep the numbering stable, materials reference it by index.
 */
UENUM(BlueprintType)
enum class EStoryViseme : uint8
{
	Closed	= 0	UMETA(DisplayName = "0 Closed / rest"),
	MBP		= 1	UMETA(DisplayName = "1 M B P (pressed lips)"),
	AI		= 2	UMETA(DisplayName = "2 A I (wide open)"),
	E		= 3	UMETA(DisplayName = "3 E (mid wide)"),
	O		= 4	UMETA(DisplayName = "4 O (round)"),
	U		= 5	UMETA(DisplayName = "5 U W Q (pursed)"),
	FV		= 6	UMETA(DisplayName = "6 F V (teeth on lip)"),
	L		= 7	UMETA(DisplayName = "7 L (tongue up)"),
	Etc		= 8	UMETA(DisplayName = "8 C D G K N R S Th Y Z")
};

/** What the playback loop is currently doing. Exposed so BP/HUD can react. */
UENUM(BlueprintType)
enum class EStoryPlaybackState : uint8
{
	Idle,
	/** Typewriter is still revealing characters. */
	Revealing,
	/** Fully revealed, counting down HoldSeconds before auto-advance. */
	Holding,
	/** Fully revealed, waiting for the player to click / press a key. */
	WaitingForInput,
	/** Choice buttons are up. */
	AwaitingChoice,
	/** A minigame widget owns the screen. */
	Minigame,
	/** Waiting on an async LLM reply. */
	GeneratingText,
	Finished
};

/** Where dialogue text comes from. */
UENUM(BlueprintType)
enum class EStoryTextSource : uint8
{
	/** DataTable rows only. No network calls. Default. */
	DataTable	UMETA(DisplayName = "DataTable only"),
	/** Google Gemini via HTTP. Falls back to the DataTable line on any failure. */
	GeminiFlash	UMETA(DisplayName = "Gemini (HTTP)"),
	/** OpenAI-compatible local endpoint (Ollama / LM Studio). Falls back to the DataTable line. */
	LocalLLM	UMETA(DisplayName = "Local LLM (OpenAI-compatible)")
};

/** Who owns the progress of a running conversation. */
UENUM(BlueprintType)
enum class EStorySyncMode : uint8
{
	/**
	 * Every machine runs its own copy. Two players in the same session read the conversation
	 * independently and advance it independently. Right for a pause-menu codex or a scene only
	 * one player can see.
	 */
	Local	UMETA(DisplayName = "Local (per client)"),
	/**
	 * The server owns the progress and replicates it; every client shows the same line, and any
	 * of them may advance it, pick the choice or finish the minigame. A client joining mid-scene
	 * picks up at the line that is currently playing.
	 */
	Shared	UMETA(DisplayName = "Shared (server-authoritative)")
};

/**
 * What the input mode goes back to when a scene that took it ends.
 *
 * A scene runs in GameAndUI with the cursor shown. Handing the game back a flat "game only" is right
 * for a first-person game that had no cursor to begin with, and wrong for anything with a permanent
 * HUD - an RTS handed GameOnly ends up with a visible cursor under a permanent capture, and every
 * HUD button it owns stops receiving mouse input for the rest of the level.
 */
UENUM(BlueprintType)
enum class EStoryRestoreInputMode : uint8
{
	/**
	 * Put back what the game looked like it was using: GameAndUI when the cursor was already visible
	 * before the scene, GameOnly when it was not. Right for both kinds of game without being told.
	 */
	Auto		UMETA(DisplayName = "Auto (match what the game had)"),

	GameOnly	UMETA(DisplayName = "Game only"),

	GameAndUI	UMETA(DisplayName = "Game and UI"),

	/**
	 * Do not touch the input mode at all. For a project that manages input modes itself and would
	 * rather the scene kept its hands off; the cursor visibility is still restored.
	 */
	LeaveAlone	UMETA(DisplayName = "Leave alone")
};

/**
 * What a line does to the story media player - the one film/video surface a scene can drive.
 *
 * There is exactly one player, deliberately: a conversation that could open a second clip on top
 * of the first would have two of them fading against each other on the same surface, and nothing
 * in a dialogue table says which one is meant to win. A Play on a line that is already showing a
 * clip replaces it.
 */
UENUM(BlueprintType)
enum class EStoryMediaAction : uint8
{
	/** Leave whatever is playing alone. The default, so an untouched row never disturbs a clip. */
	None	UMETA(DisplayName = "Nothing"),
	Play	UMETA(DisplayName = "Play (opens Media)"),
	/** Fade out and close. Frees the decoder. */
	Stop	UMETA(DisplayName = "Stop"),
	/** Freeze on the current frame, keeping it on screen. */
	Pause	UMETA(DisplayName = "Pause"),
	Resume	UMETA(DisplayName = "Resume")
};

/** When a line's media cue fires. */
UENUM(BlueprintType)
enum class EStoryMediaTrigger : uint8
{
	/**
	 * The moment the line starts, so the clip is already running while the line is being read.
	 * Right for a clip that is scenery behind a conversation.
	 */
	OnLineStart	UMETA(DisplayName = "When the line starts"),

	/**
	 * Once the line has been read and the player has advanced past it.
	 *
	 * Right for a clip the line is asking for - "show me your memory" and then the memory. The
	 * player gets to read the line first, and the clip is the answer to their click rather than
	 * something that started while they were still reading the question.
	 */
	AfterInput	UMETA(DisplayName = "After the player advances the line")
};

/** Which minigame shape a row asks for when it does not name an explicit widget class. */
UENUM(BlueprintType)
enum class EStoryMinigameKind : uint8
{
	None			UMETA(DisplayName = "None"),
	/** A lagging marker follows the mouse; park it on the blinking target and hold. */
	CursorChase		UMETA(DisplayName = "Cursor Chase (steady hand)"),
	/** A sweeping needle over a bar; click inside the sweet spot. */
	TimingBar		UMETA(DisplayName = "Timing Bar (QTE)"),
	/** Pads flash a growing sequence, repeat it back. */
	Simon			UMETA(DisplayName = "Simon (memory)"),
	/** Shuffled word tiles from the line, click them back into order. */
	WordOrder		UMETA(DisplayName = "Word Order (scramble)"),
	/** Rotating ring, stop it while the notch overlaps the marker. */
	LockRing		UMETA(DisplayName = "Lock Ring (alignment)"),
	// New kinds are appended, never inserted: a DataTable stores the enum by name, but a
	// reordered enum still breaks anything that saved it as an index.
	/** Drag along a winding corridor from start to end without touching the walls. */
	PathTrace		UMETA(DisplayName = "Path Trace (steady hand, continuous)"),
	/** Wait for the signal, then strike. Going early counts against you. */
	Reaction		UMETA(DisplayName = "Reaction (wait for the signal)"),
	/** One tile in the grid is not like the others. Find it. */
	HiddenSpot		UMETA(DisplayName = "Hidden Spot (find the odd one)"),
	/** A drifting needle you have to keep inside a band with the mouse. */
	Balance			UMETA(DisplayName = "Balance (hold the needle in the band)"),
	/** Flip tiles two at a time and clear the matching pairs. */
	MemoryPairs		UMETA(DisplayName = "Memory Pairs (match them up)")
};

// ---------------------------------------------------------------------------------------------
// Lip sync
// ---------------------------------------------------------------------------------------------

/**
 * Names of the material parameters the lip-sync driver writes, plus its response curve.
 * All parameter writes are optional: a name that the material does not declare is simply
 * ignored by the MID, so a portrait can implement as much or as little of this as it likes.
 */
USTRUCT(BlueprintType)
struct STORYMODULE_API FStoryLipSyncSettings
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Lip Sync")
	EStoryLipSyncMode Mode = EStoryLipSyncMode::TextDriven;

	/** Scalar, 1 while this character is talking and 0 otherwise. The on/off trigger. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Lip Sync|Parameters")
	FName SpeakingParam = TEXT("Speaking");

	/** Scalar 0..1, smoothed mouth aperture. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Lip Sync|Parameters")
	FName MouthOpenParam = TEXT("MouthOpen");

	/** Scalar, current EStoryViseme as a float index (0..8) for atlas/flipbook mouths. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Lip Sync|Parameters")
	FName VisemeParam = TEXT("Viseme");

	/** Scalar, seconds since this character started the current line. Good for idle motion. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Lip Sync|Parameters")
	FName SpeakTimeParam = TEXT("SpeakTime");

	/** Scalar, 1 while this character is the active speaker (stays 1 during pauses). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Lip Sync|Parameters")
	FName ActiveParam = TEXT("Active");

	/** Scalar, the row's Emotion resolved to a float (see FStoryLineRow::EmotionValue). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Lip Sync|Parameters")
	FName EmotionParam = TEXT("Emotion");

	/** Vector, tint applied to the portrait (dimmed while another character speaks). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Lip Sync|Parameters")
	FName TintParam = TEXT("Tint");

	/** Multiplies the mouth aperture. Raise for cartoonier motion. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Lip Sync|Response", meta = (ClampMin = "0.0", ClampMax = "4.0"))
	float OpenGain = 1.f;

	/** Interp speed towards a wider mouth. Higher snaps open faster. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Lip Sync|Response", meta = (ClampMin = "1.0", ClampMax = "60.0"))
	float AttackSpeed = 26.f;

	/** Interp speed towards a closed mouth. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Lip Sync|Response", meta = (ClampMin = "1.0", ClampMax = "60.0"))
	float ReleaseSpeed = 14.f;

	/** 0..1 random flutter added on top so repeated letters do not look mechanical. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Lip Sync|Response", meta = (ClampMin = "0.0", ClampMax = "1.0"))
	float Jitter = 0.12f;

	/** Oscillator / audio-fallback rate in mouth flaps per second. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Lip Sync|Response", meta = (ClampMin = "0.5", ClampMax = "30.0"))
	float OscillatorHz = 7.f;
};

// ---------------------------------------------------------------------------------------------
// Characters
// ---------------------------------------------------------------------------------------------

/**
 * One participant of a conversation. Row name is the SpeakerId referenced by FStoryLineRow.
 * DataTable row struct: use for DT_StoryCharacters.
 */
USTRUCT(BlueprintType)
struct STORYMODULE_API FStoryCharacterRow : public FTableRowBase
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Character")
	FText DisplayName;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Character")
	FLinearColor NameColor = FLinearColor::White;

	/**
	 * Portrait material carrying the mouth. This is what the lip-sync driver animates:
	 * a dynamic instance is made per slot and its parameters are written every frame while
	 * the character speaks. Takes precedence over PortraitTexture.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Character|Portrait")
	TObjectPtr<UMaterialInterface> PortraitMaterial = nullptr;

	/** Static fallback when there is no material. No lip motion, obviously. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Character|Portrait")
	TObjectPtr<UTexture2D> PortraitTexture = nullptr;

	/** Soft variants win over the hard refs above. Use them to keep the cook small. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Character|Portrait")
	TSoftObjectPtr<UMaterialInterface> PortraitMaterialSoft;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Character|Portrait")
	TSoftObjectPtr<UTexture2D> PortraitTextureSoft;

	/** Preferred position in the widget. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Character|Portrait")
	EStoryPortraitSide Side = EStoryPortraitSide::Auto;

	/** Explicit slot index; -1 means "assign in order of first appearance". */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Character|Portrait", meta = (ClampMin = "-1"))
	int32 SlotIndex = -1;

	/** Multiplied into the portrait tint while somebody else is talking. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Character|Portrait")
	FLinearColor InactiveTint = FLinearColor(0.45f, 0.45f, 0.5f, 1.f);

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Character|Portrait")
	FLinearColor ActiveTint = FLinearColor::White;

	/** Short blip retriggered every few revealed letters. Classic VN voice. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Character|Voice")
	TObjectPtr<USoundBase> VoiceBlip = nullptr;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Character|Voice", meta = (ClampMin = "0.1", ClampMax = "4.0"))
	float VoiceBlipPitchMin = 0.94f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Character|Voice", meta = (ClampMin = "0.1", ClampMax = "4.0"))
	float VoiceBlipPitchMax = 1.08f;

	/** Play the blip every Nth revealed letter. 0 disables blips for this character. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Character|Voice", meta = (ClampMin = "0", ClampMax = "16"))
	int32 VoiceBlipEveryNChars = 3;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Character|Voice", meta = (ClampMin = "0.0", ClampMax = "2.0"))
	float VoiceBlipVolume = 0.6f;

	/** Per-character typing speed. 0 falls through to the widget's CharactersPerSecond. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Character", meta = (ClampMin = "0.0", ClampMax = "400.0"))
	float CharactersPerSecond = 0.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Character")
	FStoryLipSyncSettings LipSync;

	/**
	 * Voice/personality description handed to the LLM when EStoryTextSource is not DataTable.
	 * Unused otherwise. Keep it short - it is prepended to every request.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Character|LLM", meta = (MultiLine = true))
	FString Persona;
};

// ---------------------------------------------------------------------------------------------
// Minigames
// ---------------------------------------------------------------------------------------------

/**
 * Tuning handed to a minigame when a line spawns one. Not every field applies to every
 * minigame; each one documents which of these it reads.
 */
USTRUCT(BlueprintType)
struct STORYMODULE_API FStoryMinigameConfig
{
	GENERATED_BODY()

	/** Shown above the play area. Empty uses the minigame's built-in hint. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Minigame")
	FText Prompt;

	/** Hard time limit. <= 0 means untimed. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Minigame", meta = (ClampMin = "0.0"))
	float DurationSeconds = 20.f;

	/** 0 = gentle, 1 = mean. Scales speed, tolerances and target sizes. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Minigame", meta = (ClampMin = "0.0", ClampMax = "1.0"))
	float Difficulty = 0.4f;

	/** How many targets / beats / tumblers / sequence steps to clear. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Minigame", meta = (ClampMin = "1", ClampMax = "20"))
	int32 Rounds = 3;

	/** CursorChase: seconds the marker must stay inside the target. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Minigame", meta = (ClampMin = "0.0", ClampMax = "10.0"))
	float HoldSeconds = 0.9f;

	/** Mistakes tolerated before the run fails. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Minigame", meta = (ClampMin = "0", ClampMax = "20"))
	int32 AllowedMistakes = 2;

	/** Running out of time fails instead of scoring what was achieved. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Minigame")
	bool bFailOnTimeout = true;

	/** Extra motion multiplier on top of Difficulty. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Minigame", meta = (ClampMin = "0.1", ClampMax = "5.0"))
	float SpeedScale = 1.f;

	/** WordOrder: the sentence to rebuild. Empty falls back to the speaking line's text. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Minigame")
	FText Sentence;

	/** Deterministic layout/sequence when non-zero. Handy for scripted set pieces. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Minigame")
	int32 RandomSeed = 0;

	/** Tinting for the programmatic fallback UI. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Minigame|Style")
	FLinearColor AccentColor = FLinearColor(0.15f, 0.85f, 1.f, 1.f);

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Minigame|Style")
	FLinearColor SuccessColor = FLinearColor(0.25f, 1.f, 0.35f, 1.f);

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Minigame|Style")
	FLinearColor FailColor = FLinearColor(1.f, 0.3f, 0.25f, 1.f);
};

// ---------------------------------------------------------------------------------------------
// Media
// ---------------------------------------------------------------------------------------------

/**
 * What one line asks of the story media player.
 *
 * The plugin owns the playback and nothing else: it opens the clip, paces the fade and reports
 * when it is over. Where the picture ends up is the project's business - a MediaTexture bound to
 * the configured MediaPlayer, sampled by whatever material it likes - because a plugin that
 * decided that would have to know what the scene looks like.
 *
 * The one thing it does reach into is a Material Parameter Collection: the fade has to be readable
 * from a material that no C++ here has a handle on, and a collection is the only channel that
 * works without one. Both the collection and the parameter names live in Project Settings ->
 * Plugins -> Story Module; leaving them empty simply skips that write.
 */
USTRUCT(BlueprintType)
struct STORYMODULE_API FStoryMediaCue
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Media")
	EStoryMediaAction Action = EStoryMediaAction::None;

	/** When the cue fires. See EStoryMediaTrigger. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Media", meta = (EditCondition = "Action != EStoryMediaAction::None", EditConditionHides))
	EStoryMediaTrigger Trigger = EStoryMediaTrigger::OnLineStart;

	/**
	 * The clip. Soft on purpose - a table full of video rows would otherwise pull every clip in it
	 * into memory the moment the DataTable loads.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Media", meta = (EditCondition = "Action == EStoryMediaAction::Play", EditConditionHides))
	TSoftObjectPtr<UMediaSource> Media;

	/**
	 * Overrides the widget's "skip" prompt while this clip is holding the scene.
	 *
	 * The prompt names what is being skipped, and that is a property of the clip rather than of
	 * the conversation: the same dialogue widget shows a memory in one scene and a recording in
	 * the next. Empty keeps whatever the widget itself is set to.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Media", meta = (EditCondition = "Action == EStoryMediaAction::Play", EditConditionHides))
	FText SkipHintText;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Media", meta = (EditCondition = "Action == EStoryMediaAction::Play", EditConditionHides))
	bool bLoop = false;

	/** Start this far into the clip. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Media", meta = (ClampMin = "0.0", EditCondition = "Action == EStoryMediaAction::Play", EditConditionHides))
	float StartSeconds = 0.f;

	/** Playback rate. 1 is normal; not every decoder supports anything else. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Media", meta = (ClampMin = "0.1", ClampMax = "4.0", EditCondition = "Action == EStoryMediaAction::Play", EditConditionHides))
	float Rate = 1.f;

	/** 0..1 the opacity parameter settles at while this clip runs. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Media", meta = (ClampMin = "0.0", ClampMax = "1.0", EditCondition = "Action == EStoryMediaAction::Play", EditConditionHides))
	float Opacity = 1.f;

	/** Seconds spent fading up to Opacity. 0 cuts. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Media", meta = (ClampMin = "0.0", ClampMax = "20.0"))
	float FadeInSeconds = 0.6f;

	/** Seconds spent fading back to nothing when the clip ends or is stopped. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Media", meta = (ClampMin = "0.0", ClampMax = "20.0"))
	float FadeOutSeconds = 0.8f;

	/** Volume of the clip's own audio track. 0 keeps it silent under the dialogue. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Media", meta = (ClampMin = "0.0", ClampMax = "1.0", EditCondition = "Action == EStoryMediaAction::Play", EditConditionHides))
	float Volume = 1.f;

	/**
	 * Hold this line until the clip is over instead of advancing on the row's own terms.
	 *
	 * Overrides bWaitForInput and HoldSeconds for as long as the clip runs - a line that waited for
	 * a click and one that waited for a video would both be waiting, and only one of them can
	 * decide when the scene moves on. Clicking still skips ahead, and a looping clip is ignored
	 * here because it would never release the line.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Media", meta = (EditCondition = "Action == EStoryMediaAction::Play", EditConditionHides))
	bool bHoldLineUntilFinished = false;

	/** Stop the clip when the scene ends. Off leaves it running into whatever comes next. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Media")
	bool bStopWhenSceneEnds = true;

	/**
	 * Actor tag the story camera frames for as long as the clip runs, instead of the speaker.
	 *
	 * A clip playing on something in the level is only worth playing if the camera is looking at
	 * it, and the camera's own answer - frame whoever is talking - is the wrong one here. Place an
	 * actor where the shot should end up, tag it, and name the tag: the rig turns to it and dollies
	 * towards it exactly as it would towards a speaker, which is what carries the camera past the
	 * characters rather than cutting around them. The speaker gets the framing back when the clip
	 * ends, is skipped, or the scene does.
	 *
	 * Empty leaves the camera where it was, which is right for a clip on a surface the shot is
	 * already pointed at.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Media", meta = (EditCondition = "Action == EStoryMediaAction::Play", EditConditionHides))
	FName CameraFocusTag;

	/**
	 * Actor tag whose audio is faded down while the clip plays - the level's music, normally.
	 *
	 * Every UAudioComponent on an actor carrying the tag has its volume taken to DuckVolume in
	 * lockstep with the clip fading up, and handed straight back as the clip fades out. Same curve,
	 * same seconds, so the music leaves exactly as the picture arrives instead of on a timer of its
	 * own that has to be kept in sync by hand.
	 *
	 * Volume only. Stopping the music is not something a plugin can do to an actor it knows nothing
	 * about - a component stopped from outside fires OnAudioFinished, and a music player listening
	 * for that to pick the next track would answer by starting one. Hang that off OnMediaStarted /
	 * OnMediaEnded, which is what they are for.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Media", meta = (EditCondition = "Action == EStoryMediaAction::Play", EditConditionHides))
	FName DuckAudioTag;

	/** What the ducked audio is taken down to. 0 is silence. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Media", meta = (ClampMin = "0.0", ClampMax = "1.0", EditCondition = "Action == EStoryMediaAction::Play", EditConditionHides))
	float DuckVolume = 0.f;

	/**
	 * Pause the ducked audio once it has faded all the way down, and let it carry on when the clip
	 * is over.
	 *
	 * Paused rather than stopped, deliberately. Stopping a component from outside fires its
	 * OnAudioFinished, and a music player listening for that to pick the next track would answer a
	 * stop by starting one - so the "silence" would be a new song at full volume. Pausing fires
	 * nothing, and the track picks up where the video interrupted it instead of restarting.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Media", meta = (EditCondition = "Action == EStoryMediaAction::Play", EditConditionHides))
	bool bPauseDuckedAudio = true;
};

// ---------------------------------------------------------------------------------------------
// Lines
// ---------------------------------------------------------------------------------------------

/** One clickable branch offered at the end of a line. */
USTRUCT(BlueprintType)
struct STORYMODULE_API FStoryChoice
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Choice")
	FText Text;

	/** Row name to jump to. None continues with the next line in the scene. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Choice")
	FName GotoRow;

	/** Only offered when the director already holds this flag. None = always offered. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Choice")
	FName RequiredFlag;

	/** Hidden entirely when the director holds this flag. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Choice")
	FName ForbiddenFlag;

	/** Set on the director when picked. Lets later rows/choices gate on this answer. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Choice")
	FName SetFlag;
};

/**
 * One spoken line. Row struct for DT_StoryDialogue.
 *
 * Flow inside a scene: rows sharing a SceneId are sorted by Order and played in sequence.
 * GotoRow, Choices and the minigame result rows override that for branching.
 */
USTRUCT(BlueprintType)
struct STORYMODULE_API FStoryLineRow : public FTableRowBase
{
	GENERATED_BODY()

	/** Groups rows into a conversation. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Line")
	FName SceneId;

	/** Sort key within the scene. Leave gaps (10, 20, 30) so lines can be inserted later. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Line")
	int32 Order = 0;

	/** Row name in the character table. None renders as an unattributed narrator line. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Line")
	FName SpeakerId;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Line", meta = (MultiLine = true))
	FText Line;

	/** 0 uses the speaker's, then the widget's, typing speed. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Line", meta = (ClampMin = "0.0", ClampMax = "400.0"))
	float CharactersPerSecond = 0.f;

	/** Optional full voice-over. Drives lip sync when the speaker uses AudioEnvelope mode. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Line")
	TObjectPtr<USoundBase> VoiceOver = nullptr;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Line")
	TSoftObjectPtr<USoundBase> VoiceOverSoft;

	/** Free-form mood tag, forwarded to BP and to the LLM prompt. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Line")
	FName Emotion;

	/** Written to the portrait material's Emotion scalar while this line plays. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Line")
	float EmotionValue = 0.f;

	/** Wait for a click / key instead of auto-advancing. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Line|Flow")
	bool bWaitForInput = true;

	/** When not waiting for input: pause after the last letter before moving on. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Line|Flow", meta = (ClampMin = "0.0", ClampMax = "30.0"))
	float HoldSeconds = 1.2f;

	/** Jump target instead of the next Order. Ignored when Choices is non-empty. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Line|Flow")
	FName GotoRow;

	/** End the scene after this line, whatever comes next in Order. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Line|Flow")
	bool bEndScene = false;

	/** Only played when the director holds this flag. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Line|Flow")
	FName RequiredFlag;

	/** Skipped when the director holds this flag. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Line|Flow")
	FName ForbiddenFlag;

	/** Set on the director when this line starts. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Line|Flow")
	FName SetFlag;

	/** Branches offered once the line is fully revealed. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Line|Flow")
	TArray<FStoryChoice> Choices;

	// -- Minigame -------------------------------------------------------------------------

	/** Built-in minigame to run after this line. Ignored when MinigameClass is set. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Line|Minigame")
	EStoryMinigameKind Minigame = EStoryMinigameKind::None;

	/** Explicit widget class, for custom minigames. Wins over Minigame. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Line|Minigame")
	TSubclassOf<UStoryMinigameWidgetBase> MinigameClass;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Line|Minigame")
	FStoryMinigameConfig MinigameConfig;

	/** Row to continue at when the minigame is won. None continues normally. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Line|Minigame")
	FName MinigameWinRow;

	/** Row to continue at when the minigame is lost. None continues normally. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Line|Minigame")
	FName MinigameLoseRow;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Line|Minigame")
	FName MinigameWinFlag;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Line|Minigame")
	FName MinigameLoseFlag;

	// -- Media / events -------------------------------------------------------------------

	/**
	 * Film cue fired when this line starts. See FStoryMediaCue; Action = Nothing (the default)
	 * leaves whatever is playing exactly as it is.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Line|Media")
	FStoryMediaCue Media;

	/**
	 * Broadcast through UStoryDirectorSubsystem::OnStageEvent when this line starts.
	 *
	 * The escape hatch for everything the table cannot describe: a light change, a door, a shake.
	 * A level BP binds the delegate once and switches on the name. Costs nothing when left empty.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Line|Event")
	FName StageEvent;

	// -- LLM ------------------------------------------------------------------------------

	/**
	 * Ask the LLM to rewrite/replace this line at runtime. Requires the project setting
	 * TextSource to be something other than DataTable. On any failure the authored Line is
	 * used, so a row is always playable offline.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Line|LLM")
	bool bGenerateWithLLM = false;

	/** Extra direction for the generator, e.g. "she is lying and knows he can tell". */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Line|LLM", meta = (MultiLine = true))
	FString LLMInstruction;

	/** Identity for TArray::Find and friends; deliberately ignores the presentation fields. */
	bool operator==(const FStoryLineRow& Other) const
	{
		return SceneId == Other.SceneId && Order == Other.Order && SpeakerId == Other.SpeakerId
			&& Line.EqualTo(Other.Line);
	}
};

/**
 * A resolved line: the row plus the row name it came from. The playback loop works on
 * these because branching needs the row name and DataTables do not store it in the struct.
 */
USTRUCT(BlueprintType)
struct STORYMODULE_API FStoryResolvedLine
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "Line")
	FName RowName;

	UPROPERTY(BlueprintReadOnly, Category = "Line")
	FStoryLineRow Row;

	FStoryResolvedLine() = default;
	FStoryResolvedLine(FName InRowName, const FStoryLineRow& InRow)
		: RowName(InRowName), Row(InRow) {}
};

// ---------------------------------------------------------------------------------------------
// Playback request
// ---------------------------------------------------------------------------------------------

/** Everything the director needs to put one conversation on screen. */
USTRUCT(BlueprintType)
struct STORYMODULE_API FStoryScenePlayRequest
{
	GENERATED_BODY()

	/** BP subclass of UStoryDialogueWidget. Required. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story")
	TSubclassOf<UStoryDialogueWidget> WidgetClass;

	/** Row struct FStoryCharacterRow. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story")
	TObjectPtr<UDataTable> CharacterTable = nullptr;

	/** Row struct FStoryLineRow. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story")
	TObjectPtr<UDataTable> DialogueTable = nullptr;

	/** Which SceneId to play. None plays every row in the table, sorted by SceneId then Order. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story")
	FName SceneId;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story")
	int32 ZOrder = 100;

	/**
	 * Local runs the scene on this machine only. Shared hands it to the server, which replicates
	 * one conversation to everybody and lets any of them advance it.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story")
	EStorySyncMode SyncMode = EStorySyncMode::Local;

	/** Switch to UI+Game input and show the cursor while the scene runs, then restore. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story")
	bool bTakeUIInput = true;

	/** What the input mode goes back to afterwards. Only read when bTakeUIInput is set. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story", meta = (EditCondition = "bTakeUIInput"))
	EStoryRestoreInputMode RestoreInputMode = EStoryRestoreInputMode::Auto;

	/**
	 * Hold the player still for the duration of the scene.
	 *
	 * The input mode above is deliberately GameAndUI so the conversation is not modal, which also
	 * means the pawn can still be driven around underneath it - and a camera that is busy framing a
	 * speaker while the player walks away is not a conversation, it is a tug of war. This gates
	 * movement and look input on the controller and gives both back when the scene ends.
	 *
	 * It does not touch anything else: clicks and keys still reach the dialogue widget.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story")
	bool bBlockPlayerMovement = true;

	/** Pause the game (SetGamePaused) for the duration. Minigames still tick - widgets do. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story")
	bool bPauseGame = false;

	/** Hard cap; the widget is torn down after this many seconds. <= 0 means no cap. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story", meta = (ClampMin = "0.0"))
	float MaxLifetimeSeconds = 0.f;

	/** Optional one-shot when the scene opens. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story")
	TObjectPtr<USoundBase> OpeningSound = nullptr;

	/**
	 * Use CameraSettings below instead of the project default. Off means "whatever Project Settings
	 * -> Plugins -> Story Module says", which is what keeps a BP that only fills in a SceneId from
	 * silently disabling a camera the project set up.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Camera")
	bool bOverrideCameraSettings = false;

	/** Only read when bOverrideCameraSettings is set. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Camera", meta = (EditCondition = "bOverrideCameraSettings"))
	FStoryCameraSettings CameraSettings;

	/** Who asked for this. Purely informational, forwarded to the finished delegate. */
	UPROPERTY(BlueprintReadWrite, Category = "Story")
	TWeakObjectPtr<UObject> Instigator = nullptr;
};
