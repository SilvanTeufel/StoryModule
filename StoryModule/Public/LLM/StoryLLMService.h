// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Subsystems/GameInstanceSubsystem.h"
#include "Data/StoryTypes.h"
#include "Interfaces/IHttpRequest.h"
#include "StoryLLMService.generated.h"

/** One turn of the conversation so far, handed to the model as history. */
USTRUCT(BlueprintType)
struct STORYMODULE_API FStoryLLMTurn
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadWrite, Category = "Story|LLM")
	FString SpeakerName;

	UPROPERTY(BlueprintReadWrite, Category = "Story|LLM")
	FString Text;

	FStoryLLMTurn() = default;
	FStoryLLMTurn(const FString& InSpeaker, const FString& InText)
		: SpeakerName(InSpeaker), Text(InText) {}
};

/** Everything the model needs to write one line. */
USTRUCT(BlueprintType)
struct STORYMODULE_API FStoryLLMLineContext
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadWrite, Category = "Story|LLM")
	FString SpeakerName;

	UPROPERTY(BlueprintReadWrite, Category = "Story|LLM")
	FString SpeakerPersona;

	/** Personas of everyone else in the scene, so the model knows who is listening. */
	UPROPERTY(BlueprintReadWrite, Category = "Story|LLM")
	TArray<FString> OtherParticipants;

	/** The authored line. Doubles as the intent brief and as the fallback. */
	UPROPERTY(BlueprintReadWrite, Category = "Story|LLM")
	FString AuthoredLine;

	UPROPERTY(BlueprintReadWrite, Category = "Story|LLM")
	FString Instruction;

	UPROPERTY(BlueprintReadWrite, Category = "Story|LLM")
	FString Emotion;

	UPROPERTY(BlueprintReadWrite, Category = "Story|LLM")
	FString SceneId;

	UPROPERTY(BlueprintReadWrite, Category = "Story|LLM")
	TArray<FStoryLLMTurn> History;

	/** Story flags already set, so the model can acknowledge earlier choices. */
	UPROPERTY(BlueprintReadWrite, Category = "Story|LLM")
	TArray<FString> Flags;
};

/**
 * bSuccess = false means the caller got the authored fallback rather than a model reply.
 * Either way Text is non-empty and safe to display.
 */
DECLARE_DELEGATE_TwoParams(FOnStoryLineGenerated, bool /*bSuccess*/, const FString& /*Text*/);

/**
 * Optional dialogue generation. Step two of the module: with the default settings this class
 * never makes a network call and every line comes straight from the DataTable.
 *
 * Dispatches on UStoryModuleSettings::TextSource:
 *   DataTable   -> returns the authored line immediately
 *   GeminiFlash -> HTTP to generativelanguage.googleapis.com
 *   LocalLLM    -> HTTP to an OpenAI-compatible endpoint (Ollama / LM Studio)
 *
 * Every failure path - no key, timeout, malformed reply, empty reply - ends at the authored
 * line, so a scene is always playable offline.
 */
UCLASS()
class STORYMODULE_API UStoryLLMService : public UGameInstanceSubsystem
{
	GENERATED_BODY()

public:
	/** True when the settings would actually produce a request. */
	UFUNCTION(BlueprintPure, Category = "Story|LLM")
	bool IsGenerationEnabled() const;

	/** OnReady always fires exactly once, possibly synchronously with the fallback. */
	void GenerateLine(const FStoryLLMLineContext& Context, FOnStoryLineGenerated OnReady);

	/**
	 * Generate a whole scene from a premise. Returns speaker/line pairs; speaker names that do
	 * not match a known character are dropped by the caller.
	 */
	void GenerateConversation(const FString& Premise, const TArray<FStoryLLMTurn>& Cast,
		int32 NumLines, TFunction<void(bool, const TArray<FStoryLLMTurn>&)> OnReady);

	static UStoryLLMService* Get(const UObject* WorldContext);

	/** Trim to the settings' character budget at a sentence boundary where possible. */
	static FString SanitizeGeneratedLine(const FString& Raw, int32 MaxCharacters);

	/** Build the user prompt for a single line. Public so it can be inspected/logged. */
	static FString BuildLinePrompt(const FStoryLLMLineContext& Context);

	/** Parse "Name: text" lines or a JSON array of {speaker, line} into turns. */
	static bool ParseConversation(const FString& Raw, TArray<FStoryLLMTurn>& OutTurns);

private:
	void RequestGemini(const FString& SystemPrompt, const FString& UserPrompt,
		TFunction<void(bool, const FString&)> OnComplete);

	void RequestLocal(const FString& SystemPrompt, const FString& UserPrompt,
		TFunction<void(bool, const FString&)> OnComplete);

	/** Routes to Gemini or the local endpoint according to the settings. */
	void Request(const FString& SystemPrompt, const FString& UserPrompt,
		TFunction<void(bool, const FString&)> OnComplete);

	static bool ExtractGeminiText(const FString& Json, FString& Out);
	static bool ExtractOpenAIText(const FString& Json, FString& Out);
};
