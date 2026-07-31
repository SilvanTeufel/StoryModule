// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#include "LLM/StoryLLMService.h"

#include "Settings/StoryModuleSettings.h"
#include "HttpModule.h"
#include "Interfaces/IHttpRequest.h"
#include "Interfaces/IHttpResponse.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"
#include "Engine/World.h"
#include "Engine/GameInstance.h"
#include "Templates/Function.h"
#include "Misc/Char.h"
#include "Math/UnrealMathUtility.h"
#include "StoryLog.h"

namespace StoryLLMText
{
	/** Longest run of characters we are still willing to believe is a speaker label. */
	static constexpr int32 MaxSpeakerPrefixLength = 40;

	static bool IsQuoteChar(const TCHAR C)
	{
		return C == TEXT('"') || C == TEXT('\'')
			|| C == TCHAR(0x2018) || C == TCHAR(0x2019)   // ' '
			|| C == TCHAR(0x201C) || C == TCHAR(0x201D)   // " "
			|| C == TCHAR(0x00AB) || C == TCHAR(0x00BB);  // << >>
	}

	static bool IsOpeningQuoteFor(const TCHAR Open, const TCHAR Close)
	{
		if (!IsQuoteChar(Open) || !IsQuoteChar(Close)) { return false; }
		if (Open == TEXT('"') || Open == TEXT('\'')) { return Close == Open; }
		if (Open == TCHAR(0x2018)) { return Close == TCHAR(0x2019); }
		if (Open == TCHAR(0x201C)) { return Close == TCHAR(0x201D); }
		if (Open == TCHAR(0x00AB)) { return Close == TCHAR(0x00BB); }
		return false;
	}

	/** Models love to hand back the line already quoted, sometimes twice over. */
	static void StripSurroundingQuotes(FString& S)
	{
		while (S.Len() >= 2 && IsOpeningQuoteFor(S[0], S[S.Len() - 1]))
		{
			S.MidInline(1, S.Len() - 2);
			S.TrimStartAndEndInline();
		}
	}

	/** Removes markdown emphasis/heading characters that would otherwise be read out loud. */
	static void StripDecoration(FString& S)
	{
		while (!S.IsEmpty() && (S[0] == TEXT('*') || S[0] == TEXT('#') || S[0] == TEXT('_') || S[0] == TEXT('>')))
		{
			S.MidInline(1, S.Len() - 1);
		}
		while (!S.IsEmpty() && (S[S.Len() - 1] == TEXT('*') || S[S.Len() - 1] == TEXT('_')))
		{
			S.LeftInline(S.Len() - 1);
		}
		S.TrimStartAndEndInline();
	}

	/** "- ", "* ", "1. ", "2) " and friends at the head of a list item. */
	static void StripListMarker(FString& S)
	{
		S.TrimStartInline();
		if (S.Len() >= 2 && (S[0] == TEXT('-') || S[0] == TEXT('*') || S[0] == TCHAR(0x2022)) && FChar::IsWhitespace(S[1]))
		{
			S.MidInline(2, S.Len() - 2);
			S.TrimStartInline();
			return;
		}

		int32 Digits = 0;
		while (Digits < S.Len() && FChar::IsDigit(S[Digits]))
		{
			++Digits;
		}
		if (Digits > 0 && Digits + 1 < S.Len() && (S[Digits] == TEXT('.') || S[Digits] == TEXT(')')) && FChar::IsWhitespace(S[Digits + 1]))
		{
			S.MidInline(Digits + 2, S.Len() - Digits - 2);
			S.TrimStartInline();
		}
	}

	/**
	 * Decides whether the text before a ':' is a speaker label rather than part of the sentence.
	 * Short, free of sentence punctuation and free of structural characters, which is enough to
	 * keep "Marla: get down" apart from "One rule: stay quiet, alright?".
	 */
	static bool IsSpeakerPrefix(const FString& Candidate)
	{
		if (Candidate.IsEmpty() || Candidate.Len() > MaxSpeakerPrefixLength)
		{
			return false;
		}
		for (int32 i = 0; i < Candidate.Len(); ++i)
		{
			const TCHAR C = Candidate[i];
			if (C == TEXT('.') || C == TEXT('!') || C == TEXT('?') || C == TEXT(',') || C == TEXT(';')
				|| C == TEXT('{') || C == TEXT('}') || C == TEXT('[') || C == TEXT(']')
				|| C == TEXT('<') || C == TEXT('>') || C == TEXT('\\'))
			{
				return false;
			}
		}
		return true;
	}

	/** Newlines are display-hostile in a one-line dialogue box, so everything becomes one space. */
	static FString CollapseWhitespace(const FString& In)
	{
		FString Out;
		Out.Reserve(In.Len());
		bool bPendingSpace = false;
		for (int32 i = 0; i < In.Len(); ++i)
		{
			const TCHAR C = In[i];
			if (FChar::IsWhitespace(C))
			{
				bPendingSpace = !Out.IsEmpty();
				continue;
			}
			if (bPendingSpace)
			{
				Out.AppendChar(TEXT(' '));
				bPendingSpace = false;
			}
			Out.AppendChar(C);
		}
		return Out;
	}

	/** Structural leftovers from a half-parsed JSON reply; never dialogue. */
	static bool IsStructuralNoise(const FString& TrimmedLine)
	{
		if (TrimmedLine.IsEmpty() || TrimmedLine.StartsWith(TEXT("```")))
		{
			return true;
		}
		return TrimmedLine == TEXT("[") || TrimmedLine == TEXT("]")
			|| TrimmedLine == TEXT("{") || TrimmedLine == TEXT("}")
			|| TrimmedLine == TEXT(",") || TrimmedLine == TEXT("},") || TrimmedLine == TEXT("],");
	}

	/**
	 * Widest [..] / {..} span in the reply. Models wrap JSON in prose or a ```json fence even
	 * when told not to, and the reader chokes on anything before the opening bracket.
	 */
	static FString ExtractJsonPayload(const FString& In)
	{
		const int32 FirstArray = In.Find(TEXT("["));
		const int32 FirstObject = In.Find(TEXT("{"));

		int32 Start = INDEX_NONE;
		TCHAR Closer = TEXT('\0');
		if (FirstArray != INDEX_NONE && (FirstObject == INDEX_NONE || FirstArray < FirstObject))
		{
			Start = FirstArray;
			Closer = TEXT(']');
		}
		else if (FirstObject != INDEX_NONE)
		{
			Start = FirstObject;
			Closer = TEXT('}');
		}
		if (Start == INDEX_NONE)
		{
			return FString();
		}

		for (int32 i = In.Len() - 1; i > Start; --i)
		{
			if (In[i] == Closer)
			{
				return In.Mid(Start, i - Start + 1);
			}
		}
		return FString();
	}

	/** Cut at the last sentence end that still fits, else the last word break, else hard. */
	static FString TrimToBudget(const FString& In, const int32 MaxCharacters)
	{
		if (MaxCharacters <= 0 || In.Len() <= MaxCharacters)
		{
			return In;
		}

		const FString Head = In.Left(MaxCharacters);
		for (int32 i = Head.Len() - 1; i >= 0; --i)
		{
			const TCHAR C = Head[i];
			if (C == TEXT('.') || C == TEXT('!') || C == TEXT('?') || C == TCHAR(0x2026))
			{
				return Head.Left(i + 1);
			}
		}
		for (int32 i = Head.Len() - 1; i > 0; --i)
		{
			if (FChar::IsWhitespace(Head[i]))
			{
				return Head.Left(i);
			}
		}
		return Head;
	}

	static FString SafeName(const FString& In)
	{
		return In.IsEmpty() ? FString(TEXT("Narrator")) : In;
	}
}

UStoryLLMService* UStoryLLMService::Get(const UObject* WorldContext)
{
	if (!WorldContext)
	{
		return nullptr;
	}
	const UWorld* World = WorldContext->GetWorld();
	const UGameInstance* GameInstance = World ? World->GetGameInstance() : nullptr;
	return GameInstance ? GameInstance->GetSubsystem<UStoryLLMService>() : nullptr;
}

bool UStoryLLMService::IsGenerationEnabled() const
{
	const UStoryModuleSettings* Settings = UStoryModuleSettings::Get();
	if (!Settings)
	{
		return false;
	}

	// A mode without its credential is treated as "off" rather than as an error: the project
	// still plays, it just plays the authored lines.
	switch (Settings->TextSource)
	{
	case EStoryTextSource::GeminiFlash:
		return !Settings->GeminiApiKey.IsEmpty();
	case EStoryTextSource::LocalLLM:
		return !Settings->LocalLLMEndpoint.IsEmpty();
	case EStoryTextSource::DataTable:
	default:
		return false;
	}
}

FString UStoryLLMService::BuildLinePrompt(const FStoryLLMLineContext& Context)
{
	const UStoryModuleSettings* Settings = UStoryModuleSettings::Get();
	const int32 MaxChars = Settings ? FMath::Max(40, Settings->MaxGeneratedCharacters) : 320;
	const int32 HistoryLimit = Settings ? FMath::Max(0, Settings->HistoryLines) : 8;

	// Deterministic by construction - no time, no randomness, no pointer values - so a caller can
	// use the prompt itself as a cache key.
	const FString Speaker = StoryLLMText::SafeName(Context.SpeakerName);

	FString Prompt;
	Prompt.Reserve(1024);

	if (!Context.SceneId.IsEmpty())
	{
		Prompt += FString::Printf(TEXT("Scene: %s\n"), *Context.SceneId);
	}

	Prompt += FString::Printf(TEXT("You are writing the next spoken line for: %s\n"), *Speaker);
	if (!Context.SpeakerPersona.IsEmpty())
	{
		Prompt += FString::Printf(TEXT("Who they are: %s\n"), *Context.SpeakerPersona);
	}

	if (Context.OtherParticipants.Num() > 0)
	{
		Prompt += FString::Printf(TEXT("Also present: %s\n"), *FString::Join(Context.OtherParticipants, TEXT(" | ")));
	}

	if (Context.Flags.Num() > 0)
	{
		Prompt += FString::Printf(TEXT("Already established: %s\n"), *FString::Join(Context.Flags, TEXT(", ")));
	}

	if (HistoryLimit > 0 && Context.History.Num() > 0)
	{
		const int32 First = FMath::Max(0, Context.History.Num() - HistoryLimit);
		Prompt += TEXT("Conversation so far:\n");
		for (int32 i = First; i < Context.History.Num(); ++i)
		{
			const FStoryLLMTurn& Turn = Context.History[i];
			if (Turn.Text.IsEmpty())
			{
				continue;
			}
			Prompt += FString::Printf(TEXT("%s: %s\n"), *StoryLLMText::SafeName(Turn.SpeakerName), *Turn.Text);
		}
	}

	if (!Context.Emotion.IsEmpty())
	{
		Prompt += FString::Printf(TEXT("Emotion: %s\n"), *Context.Emotion);
	}

	// The authored line is both the brief and the fallback: the rewrite has to land on the same
	// story beat or branching downstream of it stops making sense.
	Prompt += FString::Printf(TEXT("Beat to hit (say this, in character, in your own words): %s\n"), *Context.AuthoredLine);

	if (!Context.Instruction.IsEmpty())
	{
		Prompt += FString::Printf(TEXT("Direction: %s\n"), *Context.Instruction);
	}

	Prompt += FString::Printf(
		TEXT("Reply with what %s says next and nothing else: no speaker prefix, no quotation marks, no stage directions, at most %d characters."),
		*Speaker, MaxChars);

	return Prompt;
}

FString UStoryLLMService::SanitizeGeneratedLine(const FString& Raw, const int32 MaxCharacters)
{
	if (Raw.IsEmpty())
	{
		return FString();
	}

	// Fence and bullet removal happens per source line, because both only ever appear at the head
	// of one; after that the reply is flattened into the single line a dialogue box can show.
	TArray<FString> SourceLines;
	Raw.ParseIntoArrayLines(SourceLines, /*InCullEmpty=*/false);

	FString Joined;
	Joined.Reserve(Raw.Len());
	for (FString Line : SourceLines)
	{
		Line.TrimStartAndEndInline();
		if (Line.IsEmpty() || Line.StartsWith(TEXT("```")))
		{
			continue;
		}
		StoryLLMText::StripListMarker(Line);
		StoryLLMText::StripDecoration(Line);
		if (Line.IsEmpty())
		{
			continue;
		}
		if (!Joined.IsEmpty())
		{
			Joined.AppendChar(TEXT(' '));
		}
		Joined += Line;
	}

	FString Result = StoryLLMText::CollapseWhitespace(Joined);
	StoryLLMText::StripSurroundingQuotes(Result);

	// Some models re-add the speaker prefix no matter how the system prompt is worded.
	int32 ColonIndex = INDEX_NONE;
	if (Result.FindChar(TEXT(':'), ColonIndex))
	{
		const FString Before = Result.Left(ColonIndex).TrimStartAndEnd();
		const FString After = Result.Mid(ColonIndex + 1).TrimStartAndEnd();
		// "http://" and friends also match the short-prefix test, hence the scheme check.
		if (!After.IsEmpty() && !After.StartsWith(TEXT("//")) && StoryLLMText::IsSpeakerPrefix(Before))
		{
			Result = After;
		}
	}

	// A prefix outside the quotes leaves a second pair behind: Marla: "get down".
	StoryLLMText::StripSurroundingQuotes(Result);

	Result = StoryLLMText::TrimToBudget(Result, MaxCharacters);
	return Result.TrimStartAndEnd();
}

bool UStoryLLMService::ParseConversation(const FString& Raw, TArray<FStoryLLMTurn>& OutTurns)
{
	const int32 StartNum = OutTurns.Num();
	if (Raw.IsEmpty())
	{
		return false;
	}

	auto AddPlainLine = [&OutTurns](const FString& InLine) -> bool
	{
		FString Line = InLine;
		Line.TrimStartAndEndInline();
		StoryLLMText::StripListMarker(Line);
		if (StoryLLMText::IsStructuralNoise(Line))
		{
			return false;
		}

		FString Speaker;
		FString Text;

		int32 ColonIndex = INDEX_NONE;
		if (Line.FindChar(TEXT(':'), ColonIndex))
		{
			FString Before = Line.Left(ColonIndex).TrimStartAndEnd();
			const FString After = Line.Mid(ColonIndex + 1).TrimStartAndEnd();
			StoryLLMText::StripDecoration(Before);
			StoryLLMText::StripSurroundingQuotes(Before);
			if (!After.IsEmpty() && !After.StartsWith(TEXT("//")) && StoryLLMText::IsSpeakerPrefix(Before))
			{
				Speaker = Before;
				Text = After;
			}
			else if (After.IsEmpty() && StoryLLMText::IsSpeakerPrefix(Before))
			{
				// A bare "Marla:" heading with the line on the row below - nothing to keep here.
				return false;
			}
		}

		if (Text.IsEmpty())
		{
			Text = Line;
		}
		StoryLLMText::StripDecoration(Text);
		StoryLLMText::StripSurroundingQuotes(Text);
		Text.TrimStartAndEndInline();
		if (Text.IsEmpty())
		{
			return false;
		}

		OutTurns.Emplace(Speaker, Text);
		return true;
	};

	auto AddJsonObject = [&OutTurns, &AddPlainLine](const TSharedPtr<FJsonObject>& Obj) -> bool
	{
		if (!Obj.IsValid())
		{
			return false;
		}

		static const TCHAR* SpeakerKeys[] = { TEXT("speaker"), TEXT("name"), TEXT("character") };
		static const TCHAR* LineKeys[] = { TEXT("line"), TEXT("text"), TEXT("content") };

		FString Speaker;
		for (const TCHAR* Key : SpeakerKeys)
		{
			if (Obj->TryGetStringField(Key, Speaker) && !Speaker.IsEmpty())
			{
				break;
			}
		}

		FString Text;
		for (const TCHAR* Key : LineKeys)
		{
			if (Obj->TryGetStringField(Key, Text) && !Text.IsEmpty())
			{
				break;
			}
		}

		Speaker.TrimStartAndEndInline();
		Text.TrimStartAndEndInline();
		if (Text.IsEmpty())
		{
			return false;
		}

		// An object that only carries the text still often carries "Name: line" inside it.
		if (Speaker.IsEmpty())
		{
			return AddPlainLine(Text);
		}

		StoryLLMText::StripSurroundingQuotes(Text);
		OutTurns.Emplace(Speaker, Text);
		return true;
	};

	const FString Payload = StoryLLMText::ExtractJsonPayload(Raw);
	if (!Payload.IsEmpty())
	{
		// Bare array: [{"speaker": "...", "line": "..."}, ...]
		{
			TArray<TSharedPtr<FJsonValue>> Values;
			const TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(Payload);
			if (FJsonSerializer::Deserialize(Reader, Values) && Values.Num() > 0)
			{
				for (const TSharedPtr<FJsonValue>& Value : Values)
				{
					if (!Value.IsValid())
					{
						continue;
					}
					if (Value->Type == EJson::Object)
					{
						AddJsonObject(Value->AsObject());
					}
					else if (Value->Type == EJson::String)
					{
						AddPlainLine(Value->AsString());
					}
				}
				if (OutTurns.Num() > StartNum)
				{
					return true;
				}
			}
		}

		// Wrapper object: {"lines": [...]}
		{
			TSharedPtr<FJsonObject> Root;
			const TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(Payload);
			if (FJsonSerializer::Deserialize(Reader, Root) && Root.IsValid())
			{
				static const TCHAR* ArrayKeys[] = { TEXT("lines"), TEXT("dialogue"), TEXT("conversation") };
				for (const TCHAR* Key : ArrayKeys)
				{
					const TArray<TSharedPtr<FJsonValue>>* Values = nullptr;
					if (!Root->TryGetArrayField(Key, Values) || !Values)
					{
						continue;
					}
					for (const TSharedPtr<FJsonValue>& Value : *Values)
					{
						if (!Value.IsValid())
						{
							continue;
						}
						if (Value->Type == EJson::Object)
						{
							AddJsonObject(Value->AsObject());
						}
						else if (Value->Type == EJson::String)
						{
							AddPlainLine(Value->AsString());
						}
					}
					if (OutTurns.Num() > StartNum)
					{
						return true;
					}
				}
			}
		}
	}

	// No usable JSON: fall back to reading it as a screenplay.
	TArray<FString> Lines;
	Raw.ParseIntoArrayLines(Lines, /*InCullEmpty=*/true);
	for (const FString& Line : Lines)
	{
		AddPlainLine(Line);
	}

	return OutTurns.Num() > StartNum;
}

void UStoryLLMService::GenerateLine(const FStoryLLMLineContext& Context, FOnStoryLineGenerated OnReady)
{
	// Copied up front: the context reference belongs to the caller and may be gone by the time
	// the HTTP reply lands.
	const FString Fallback = Context.AuthoredLine;

	if (!IsGenerationEnabled())
	{
		OnReady.ExecuteIfBound(false, Fallback);
		return;
	}

	const UStoryModuleSettings* Settings = UStoryModuleSettings::Get();
	const FString SystemPrompt = Settings ? Settings->SystemPrompt : FString();
	const int32 MaxChars = Settings ? FMath::Max(40, Settings->MaxGeneratedCharacters) : 320;

	Request(SystemPrompt, BuildLinePrompt(Context), [OnReady, Fallback, MaxChars](bool bSuccess, const FString& Reply)
	{
		if (!bSuccess || Reply.IsEmpty())
		{
			OnReady.ExecuteIfBound(false, Fallback);
			return;
		}

		const FString Clean = SanitizeGeneratedLine(Reply, MaxChars);
		if (Clean.IsEmpty())
		{
			// A reply made entirely of markdown/stage directions sanitizes down to nothing.
			UE_LOG(LogStory, Warning, TEXT("LLM reply sanitized to an empty line - using the authored line."));
			OnReady.ExecuteIfBound(false, Fallback);
			return;
		}

		OnReady.ExecuteIfBound(true, Clean);
	});
}

void UStoryLLMService::GenerateConversation(const FString& Premise, const TArray<FStoryLLMTurn>& Cast,
	int32 NumLines, TFunction<void(bool, const TArray<FStoryLLMTurn>&)> OnReady)
{
	const TArray<FStoryLLMTurn> NoTurns;

	if (!IsGenerationEnabled())
	{
		if (OnReady)
		{
			OnReady(false, NoTurns);
		}
		return;
	}

	const UStoryModuleSettings* Settings = UStoryModuleSettings::Get();
	const FString SystemPrompt = Settings ? Settings->SystemPrompt : FString();
	const int32 MaxChars = Settings ? FMath::Max(40, Settings->MaxGeneratedCharacters) : 320;
	const int32 WantedLines = FMath::Max(1, NumLines);

	FString Prompt;
	Prompt.Reserve(1024);
	if (!Premise.IsEmpty())
	{
		Prompt += FString::Printf(TEXT("Premise: %s\n"), *Premise);
	}

	Prompt += TEXT("Cast:\n");
	int32 NamedCast = 0;
	for (const FStoryLLMTurn& Member : Cast)
	{
		if (Member.SpeakerName.IsEmpty())
		{
			continue;
		}
		++NamedCast;
		// FStoryLLMTurn doubles as a cast entry here: SpeakerName is the name, Text the persona.
		if (Member.Text.IsEmpty())
		{
			Prompt += FString::Printf(TEXT("- %s\n"), *Member.SpeakerName);
		}
		else
		{
			Prompt += FString::Printf(TEXT("- %s: %s\n"), *Member.SpeakerName, *Member.Text);
		}
	}
	if (NamedCast == 0)
	{
		Prompt += TEXT("- Narrator\n");
	}

	Prompt += FString::Printf(TEXT("Write exactly %d lines of dialogue between these characters, in the order they are spoken.\n"), WantedLines);
	Prompt += TEXT("Reply with a JSON array and nothing else, shaped like [{\"speaker\":\"Name\",\"line\":\"...\"}].\n");
	Prompt += TEXT("Use only the cast names above for \"speaker\".\n");
	Prompt += FString::Printf(TEXT("Keep every line under %d characters. No markdown, no commentary, no stage directions."), MaxChars);

	Request(SystemPrompt, Prompt, [OnReady](bool bSuccess, const FString& Reply)
	{
		TArray<FStoryLLMTurn> Turns;
		if (bSuccess && !Reply.IsEmpty() && ParseConversation(Reply, Turns) && Turns.Num() > 0)
		{
			if (OnReady)
			{
				OnReady(true, Turns);
			}
			return;
		}

		UE_LOG(LogStory, Warning, TEXT("LLM conversation reply could not be parsed into turns."));
		Turns.Reset();
		if (OnReady)
		{
			OnReady(false, Turns);
		}
	});
}

void UStoryLLMService::Request(const FString& SystemPrompt, const FString& UserPrompt,
	TFunction<void(bool, const FString&)> OnComplete)
{
	const UStoryModuleSettings* Settings = UStoryModuleSettings::Get();
	if (!Settings)
	{
		if (OnComplete)
		{
			OnComplete(false, FString());
		}
		return;
	}

	switch (Settings->TextSource)
	{
	case EStoryTextSource::GeminiFlash:
		RequestGemini(SystemPrompt, UserPrompt, MoveTemp(OnComplete));
		return;
	case EStoryTextSource::LocalLLM:
		RequestLocal(SystemPrompt, UserPrompt, MoveTemp(OnComplete));
		return;
	case EStoryTextSource::DataTable:
	default:
		// The default configuration must never reach the network.
		if (OnComplete)
		{
			OnComplete(false, FString());
		}
		return;
	}
}

void UStoryLLMService::RequestGemini(const FString& SystemPrompt, const FString& UserPrompt,
	TFunction<void(bool, const FString&)> OnComplete)
{
	const UStoryModuleSettings* Settings = UStoryModuleSettings::Get();
	if (!Settings || Settings->GeminiApiKey.IsEmpty())
	{
		if (OnComplete)
		{
			OnComplete(false, FString());
		}
		return;
	}

	const FString Model = Settings->GeminiModel.IsEmpty() ? FString(TEXT("gemini-flash-latest")) : Settings->GeminiModel;

	// Gemini has no separate system role on this endpoint, so the system prompt is prepended.
	const FString Combined = SystemPrompt.IsEmpty() ? UserPrompt : (SystemPrompt + TEXT("\n\n") + UserPrompt);

	const TSharedRef<FJsonObject> Part = MakeShared<FJsonObject>();
	Part->SetStringField(TEXT("text"), Combined);
	TArray<TSharedPtr<FJsonValue>> Parts;
	Parts.Add(MakeShared<FJsonValueObject>(Part));

	const TSharedRef<FJsonObject> Content = MakeShared<FJsonObject>();
	Content->SetArrayField(TEXT("parts"), Parts);
	TArray<TSharedPtr<FJsonValue>> Contents;
	Contents.Add(MakeShared<FJsonValueObject>(Content));

	const TSharedRef<FJsonObject> GenerationConfig = MakeShared<FJsonObject>();
	GenerationConfig->SetNumberField(TEXT("temperature"), FMath::Clamp(Settings->Temperature, 0.f, 2.f));

	const TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();
	Root->SetArrayField(TEXT("contents"), Contents);
	Root->SetObjectField(TEXT("generationConfig"), GenerationConfig);

	FString Body;
	const TSharedRef<TJsonWriter<>> Writer = TJsonWriterFactory<>::Create(&Body);
	FJsonSerializer::Serialize(Root, Writer);

	const FString Url = FString::Printf(
		TEXT("https://generativelanguage.googleapis.com/v1beta/models/%s:generateContent?key=%s"),
		*Model, *Settings->GeminiApiKey);

	const TSharedRef<IHttpRequest, ESPMode::ThreadSafe> HttpRequest = FHttpModule::Get().CreateRequest();
	HttpRequest->SetURL(Url);
	HttpRequest->SetVerb(TEXT("POST"));
	HttpRequest->SetHeader(TEXT("Content-Type"), TEXT("application/json"));
	HttpRequest->SetHeader(TEXT("Accept"), TEXT("application/json"));
	HttpRequest->SetContentAsString(Body);
	HttpRequest->SetTimeout(Settings->RequestTimeoutSeconds);

	// OnComplete is self-contained and captured by value: the caller's delegate has to fire even
	// if this subsystem is torn down while the request is in flight, so nothing here is gated on
	// a weak pointer to `this`. The extractor is static for the same reason.
	HttpRequest->OnProcessRequestComplete().BindLambda(
		[OnComplete](FHttpRequestPtr /*Req*/, FHttpResponsePtr Response, bool bConnectedOk)
		{
			const int32 Code = Response.IsValid() ? Response->GetResponseCode() : 0;

			FString Text;
			if (bConnectedOk && Response.IsValid() && Code >= 200 && Code < 300
				&& ExtractGeminiText(Response->GetContentAsString(), Text))
			{
				if (OnComplete)
				{
					OnComplete(true, Text);
				}
				return;
			}

			UE_LOG(LogStory, Warning, TEXT("Gemini request failed (code %d) - falling back to authored text."), Code);
			if (OnComplete)
			{
				OnComplete(false, FString());
			}
		});

	HttpRequest->ProcessRequest();
}

void UStoryLLMService::RequestLocal(const FString& SystemPrompt, const FString& UserPrompt,
	TFunction<void(bool, const FString&)> OnComplete)
{
	const UStoryModuleSettings* Settings = UStoryModuleSettings::Get();
	if (!Settings || Settings->LocalLLMEndpoint.IsEmpty())
	{
		if (OnComplete)
		{
			OnComplete(false, FString());
		}
		return;
	}

	TArray<TSharedPtr<FJsonValue>> Messages;
	if (!SystemPrompt.IsEmpty())
	{
		const TSharedRef<FJsonObject> SystemMessage = MakeShared<FJsonObject>();
		SystemMessage->SetStringField(TEXT("role"), TEXT("system"));
		SystemMessage->SetStringField(TEXT("content"), SystemPrompt);
		Messages.Add(MakeShared<FJsonValueObject>(SystemMessage));
	}
	const TSharedRef<FJsonObject> UserMessage = MakeShared<FJsonObject>();
	UserMessage->SetStringField(TEXT("role"), TEXT("user"));
	UserMessage->SetStringField(TEXT("content"), UserPrompt);
	Messages.Add(MakeShared<FJsonValueObject>(UserMessage));

	const TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();
	Root->SetStringField(TEXT("model"), Settings->LocalLLMModel);
	Root->SetArrayField(TEXT("messages"), Messages);
	// Streaming would arrive as server-sent events, which this one-shot parser cannot read.
	Root->SetBoolField(TEXT("stream"), false);
	Root->SetNumberField(TEXT("temperature"), FMath::Clamp(Settings->Temperature, 0.f, 2.f));

	FString Body;
	const TSharedRef<TJsonWriter<>> Writer = TJsonWriterFactory<>::Create(&Body);
	FJsonSerializer::Serialize(Root, Writer);

	const TSharedRef<IHttpRequest, ESPMode::ThreadSafe> HttpRequest = FHttpModule::Get().CreateRequest();
	HttpRequest->SetURL(Settings->LocalLLMEndpoint);
	HttpRequest->SetVerb(TEXT("POST"));
	HttpRequest->SetHeader(TEXT("Content-Type"), TEXT("application/json"));
	HttpRequest->SetHeader(TEXT("Accept"), TEXT("application/json"));
	if (!Settings->LocalLLMApiKey.IsEmpty())
	{
		HttpRequest->SetHeader(TEXT("Authorization"), FString::Printf(TEXT("Bearer %s"), *Settings->LocalLLMApiKey));
	}
	HttpRequest->SetContentAsString(Body);
	HttpRequest->SetTimeout(Settings->RequestTimeoutSeconds);

	// See RequestGemini: the completion handler deliberately holds no reference to this object.
	HttpRequest->OnProcessRequestComplete().BindLambda(
		[OnComplete](FHttpRequestPtr /*Req*/, FHttpResponsePtr Response, bool bConnectedOk)
		{
			const int32 Code = Response.IsValid() ? Response->GetResponseCode() : 0;

			FString Text;
			if (bConnectedOk && Response.IsValid() && Code >= 200 && Code < 300
				&& ExtractOpenAIText(Response->GetContentAsString(), Text))
			{
				if (OnComplete)
				{
					OnComplete(true, Text);
				}
				return;
			}

			UE_LOG(LogStory, Warning, TEXT("Local LLM request failed (code %d) - falling back to authored text."), Code);
			if (OnComplete)
			{
				OnComplete(false, FString());
			}
		});

	HttpRequest->ProcessRequest();
}

bool UStoryLLMService::ExtractGeminiText(const FString& Json, FString& Out)
{
	const TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(Json);
	TSharedPtr<FJsonObject> Root;
	if (!FJsonSerializer::Deserialize(Reader, Root) || !Root.IsValid())
	{
		return false;
	}

	const TArray<TSharedPtr<FJsonValue>>* Candidates = nullptr;
	if (!Root->TryGetArrayField(TEXT("candidates"), Candidates) || !Candidates || Candidates->Num() == 0)
	{
		return false;
	}

	const TSharedPtr<FJsonObject> Candidate = (*Candidates)[0].IsValid() ? (*Candidates)[0]->AsObject() : nullptr;
	if (!Candidate.IsValid())
	{
		return false;
	}

	// TryGet* throughout: a safety-blocked candidate comes back without a content object at all.
	const TSharedPtr<FJsonObject>* Content = nullptr;
	if (!Candidate->TryGetObjectField(TEXT("content"), Content) || !Content || !Content->IsValid())
	{
		return false;
	}

	const TArray<TSharedPtr<FJsonValue>>* Parts = nullptr;
	if (!(*Content)->TryGetArrayField(TEXT("parts"), Parts) || !Parts || Parts->Num() == 0)
	{
		return false;
	}

	const TSharedPtr<FJsonObject> FirstPart = (*Parts)[0].IsValid() ? (*Parts)[0]->AsObject() : nullptr;
	return FirstPart.IsValid() && FirstPart->TryGetStringField(TEXT("text"), Out) && !Out.IsEmpty();
}

bool UStoryLLMService::ExtractOpenAIText(const FString& Json, FString& Out)
{
	const TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(Json);
	TSharedPtr<FJsonObject> Root;
	if (!FJsonSerializer::Deserialize(Reader, Root) || !Root.IsValid())
	{
		return false;
	}

	const TArray<TSharedPtr<FJsonValue>>* Choices = nullptr;
	if (!Root->TryGetArrayField(TEXT("choices"), Choices) || !Choices || Choices->Num() == 0)
	{
		return false;
	}

	const TSharedPtr<FJsonObject> FirstChoice = (*Choices)[0].IsValid() ? (*Choices)[0]->AsObject() : nullptr;
	if (!FirstChoice.IsValid())
	{
		return false;
	}

	const TSharedPtr<FJsonObject>* Message = nullptr;
	if (FirstChoice->TryGetObjectField(TEXT("message"), Message) && Message && Message->IsValid()
		&& (*Message)->TryGetStringField(TEXT("content"), Out) && !Out.IsEmpty())
	{
		return true;
	}

	// Older completion-style endpoints answer with choices[0].text instead.
	return FirstChoice->TryGetStringField(TEXT("text"), Out) && !Out.IsEmpty();
}
