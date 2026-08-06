// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Engine/DeveloperSettings.h"
#include "Data/StoryTypes.h"
#include "StoryModuleSettings.generated.h"

class UDataTable;
class UStoryDialogueWidget;
class UStoryMinigameWidgetBase;

/**
 * Project Settings -> Plugins -> Story Module.
 *
 * Nothing here is required: with the defaults the module runs fully offline off DataTables.
 * The LLM section is opt-in and every failure path falls back to the authored line.
 */
UCLASS(config = Game, defaultconfig, meta = (DisplayName = "Story Module"))
class STORYMODULE_API UStoryModuleSettings : public UDeveloperSettings
{
	GENERATED_BODY()

public:
	virtual FName GetCategoryName() const override { return TEXT("Plugins"); }

	// ---- Defaults ---------------------------------------------------------------------------

	/** Used when a trigger/BP call does not name its own widget class. */
	UPROPERTY(config, EditAnywhere, Category = "Defaults")
	TSoftClassPtr<UStoryDialogueWidget> DefaultDialogueWidgetClass;

	/** Row struct FStoryCharacterRow. */
	UPROPERTY(config, EditAnywhere, Category = "Defaults", meta = (AllowedClasses = "/Script/Engine.DataTable"))
	TSoftObjectPtr<UDataTable> DefaultCharacterTable;

	/** Row struct FStoryLineRow. */
	UPROPERTY(config, EditAnywhere, Category = "Defaults", meta = (AllowedClasses = "/Script/Engine.DataTable"))
	TSoftObjectPtr<UDataTable> DefaultDialogueTable;

	UPROPERTY(config, EditAnywhere, Category = "Defaults", meta = (ClampMin = "1.0", ClampMax = "400.0"))
	float DefaultCharactersPerSecond = 34.f;

	// ---- Stage ------------------------------------------------------------------------------

	/**
	 * Camera behaviour for scenes that do not bring their own. Disabled out of the box: a scene
	 * only takes the view target once somebody asks it to.
	 */
	UPROPERTY(config, EditAnywhere, Category = "Stage")
	FStoryCameraSettings DefaultCameraSettings;

	/**
	 * Let a character standing in the level take over from the on-screen portrait when an
	 * AStoryAvatarActor is present for it. Turning this off keeps every conversation in the widget
	 * without touching the level, which is the fastest way to A/B the two presentations.
	 */
	UPROPERTY(config, EditAnywhere, Category = "Stage")
	bool bUseWorldAvatars = true;

	/** Portrait widget class used by an avatar that does not name its own. */
	UPROPERTY(config, EditAnywhere, Category = "Stage")
	TSoftClassPtr<class UStoryCharacterSlotWidget> DefaultAvatarSlotWidgetClass;

	// ---- Minigames --------------------------------------------------------------------------

	/**
	 * Widget class used for each built-in EStoryMinigameKind. Leave a slot empty to use the
	 * plugin's own C++ widget, which builds its own UI and works without any asset setup.
	 */
	UPROPERTY(config, EditAnywhere, Category = "Minigames")
	TMap<EStoryMinigameKind, TSoftClassPtr<UStoryMinigameWidgetBase>> MinigameWidgetOverrides;

	// ---- LLM (step 2, opt-in) ---------------------------------------------------------------

	/** DataTable keeps everything offline. The LLM modes rewrite rows that opt in. */
	UPROPERTY(config, EditAnywhere, Category = "LLM")
	EStoryTextSource TextSource = EStoryTextSource::DataTable;

	/** Prepended to every generation request. Sets tone, language and length limits. */
	UPROPERTY(config, EditAnywhere, Category = "LLM", meta = (MultiLine = true))
	FString SystemPrompt = TEXT("You write short, punchy in-game dialogue. Stay in character. Never break the fourth wall. Reply with the spoken words only - no quotes, no stage directions, no speaker prefix.");

	/** Hard ceiling on generated line length. Longer replies are trimmed at a sentence break. */
	UPROPERTY(config, EditAnywhere, Category = "LLM", meta = (ClampMin = "40", ClampMax = "2000"))
	int32 MaxGeneratedCharacters = 320;

	/** Seconds to wait before giving up and using the authored line. */
	UPROPERTY(config, EditAnywhere, Category = "LLM", meta = (ClampMin = "1.0", ClampMax = "60.0"))
	float RequestTimeoutSeconds = 8.f;

	/** How many previous lines of the scene are sent as conversation history. */
	UPROPERTY(config, EditAnywhere, Category = "LLM", meta = (ClampMin = "0", ClampMax = "40"))
	int32 HistoryLines = 8;

	UPROPERTY(config, EditAnywhere, Category = "LLM", meta = (ClampMin = "0.0", ClampMax = "2.0"))
	float Temperature = 0.9f;

	/** Reuse a reply for the same (row, flags) instead of paying for it twice per session. */
	UPROPERTY(config, EditAnywhere, Category = "LLM")
	bool bCacheGeneratedLines = true;

	// ---- LLM: Gemini ------------------------------------------------------------------------

	/** Leave empty to stay on the authored text even when TextSource says Gemini. */
	UPROPERTY(config, EditAnywhere, Category = "LLM|Gemini")
	FString GeminiApiKey;

	UPROPERTY(config, EditAnywhere, Category = "LLM|Gemini")
	FString GeminiModel = TEXT("gemini-flash-latest");

	// ---- LLM: local -------------------------------------------------------------------------

	/** OpenAI-compatible chat/completions URL, e.g. Ollama or LM Studio. */
	UPROPERTY(config, EditAnywhere, Category = "LLM|Local")
	FString LocalLLMEndpoint = TEXT("http://localhost:11434/v1/chat/completions");

	UPROPERTY(config, EditAnywhere, Category = "LLM|Local")
	FString LocalLLMModel = TEXT("llama3.1");

	/** Optional bearer token for endpoints that want one. */
	UPROPERTY(config, EditAnywhere, Category = "LLM|Local")
	FString LocalLLMApiKey;

	static const UStoryModuleSettings* Get() { return GetDefault<UStoryModuleSettings>(); }
};
