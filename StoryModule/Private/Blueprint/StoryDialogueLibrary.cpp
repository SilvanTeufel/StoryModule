// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#include "Blueprint/StoryDialogueLibrary.h"

#include "Actors/StoryAvatarActor.h"
#include "System/StoryDirectorSubsystem.h"
#include "System/StoryStageSubsystem.h"
#include "Settings/StoryModuleSettings.h"
#include "Widgets/StoryDialogueWidget.h"
#include "LipSync/StoryLipSyncDriver.h"
#include "Minigames/StoryMinigameWidgetBase.h"
#include "Minigames/StoryCursorChaseMinigame.h"
#include "Minigames/StoryTimingBarMinigame.h"
#include "Minigames/StorySimonMinigame.h"
#include "Minigames/StoryWordOrderMinigame.h"
#include "Minigames/StoryLockRingMinigame.h"
#include "Minigames/StoryPathTraceMinigame.h"
#include "Minigames/StoryReactionMinigame.h"
#include "Minigames/StoryHiddenSpotMinigame.h"
#include "Minigames/StoryBalanceMinigame.h"
#include "Minigames/StoryMemoryPairsMinigame.h"
#include "StoryLog.h"

#include "Engine/DataTable.h"
#include "UObject/Class.h"

namespace
{
	/** Context string handed to the DataTable accessors so their own errors name this module. */
	const TCHAR* StoryTableContext = TEXT("StoryModule");
}

void UStoryDialogueLibrary::PlayStoryScene(const UObject* WorldContextObject, UDataTable* CharacterTable,
	UDataTable* DialogueTable, FName SceneId, TSubclassOf<UStoryDialogueWidget> WidgetClass,
	bool bTakeUIInput, bool bPauseGame, int32 ZOrder)
{
	UStoryDirectorSubsystem* Director = UStoryDirectorSubsystem::Get(WorldContextObject);
	if (!Director)
	{
		UE_LOG(LogStory, Warning, TEXT("PlayStoryScene('%s'): no story director for this world context."),
			*SceneId.ToString());
		return;
	}

	// Null tables / widget class are left alone on purpose: the director falls back to the
	// project settings, so BP can call this with nothing but a SceneId.
	FStoryScenePlayRequest Request;
	Request.CharacterTable = CharacterTable;
	Request.DialogueTable = DialogueTable;
	Request.SceneId = SceneId;
	Request.WidgetClass = WidgetClass;
	Request.bTakeUIInput = bTakeUIInput;
	Request.bPauseGame = bPauseGame;
	Request.ZOrder = ZOrder;
	Request.Instigator = const_cast<UObject*>(WorldContextObject);

	Director->QueueScene(Request);
}

void UStoryDialogueLibrary::QueueStoryScene(const UObject* WorldContextObject, const FStoryScenePlayRequest& Request)
{
	if (UStoryDirectorSubsystem* Director = UStoryDirectorSubsystem::Get(WorldContextObject))
	{
		Director->QueueScene(Request);
	}
	else
	{
		UE_LOG(LogStory, Warning, TEXT("QueueStoryScene('%s'): no story director for this world context."),
			*Request.SceneId.ToString());
	}
}

void UStoryDialogueLibrary::CloseStoryScene(const UObject* WorldContextObject)
{
	if (UStoryDirectorSubsystem* Director = UStoryDirectorSubsystem::Get(WorldContextObject))
	{
		Director->CloseActiveScene();
	}
}

bool UStoryDialogueLibrary::IsStorySceneActive(const UObject* WorldContextObject)
{
	const UStoryDirectorSubsystem* Director = UStoryDirectorSubsystem::Get(WorldContextObject);
	return Director != nullptr && Director->IsSceneActive();
}

// -------------------------------------------------------------------------------------------
// Table helpers
// -------------------------------------------------------------------------------------------

TArray<FStoryResolvedLine> UStoryDialogueLibrary::GetSceneLines(UDataTable* DialogueTable, FName SceneId)
{
	TArray<FStoryResolvedLine> Out;

	if (!DialogueTable)
	{
		return Out;
	}

	// ForeachRow would log its own generic mismatch error; catching it here tells the author
	// which table and which struct they actually picked.
	if (DialogueTable->GetRowStruct() != FStoryLineRow::StaticStruct())
	{
		const UScriptStruct* RowStruct = DialogueTable->GetRowStruct();
		UE_LOG(LogStory, Error,
			TEXT("Dialogue table '%s' uses row struct '%s' but FStoryLineRow is required."),
			*DialogueTable->GetPathName(), RowStruct ? *RowStruct->GetName() : TEXT("None"));
		return Out;
	}

	DialogueTable->ForeachRow<FStoryLineRow>(StoryTableContext,
		[&Out, SceneId](const FName& Key, const FStoryLineRow& Row)
		{
			if (!SceneId.IsNone() && Row.SceneId != SceneId)
			{
				return;
			}

			// A row with no text, no minigame and no branch is an authoring slip (usually a
			// half-filled row left over from a paste), not a silent beat. Skipping it keeps it
			// from eating a click at runtime.
			//
			// A media cue counts as content: a textless row that opens a clip is exactly how a
			// silent film beat is written - the scene holds on it, the camera swings to the
			// screen and nobody speaks until the clip is over. Without this the whole beat was
			// dropped here and the cue never reached the widget, so the video never started.
			const bool bHasText = !Row.Line.IsEmpty();
			const bool bHasMinigame = (Row.Minigame != EStoryMinigameKind::None) || (Row.MinigameClass != nullptr);
			const bool bHasChoices = Row.Choices.Num() > 0;
			const bool bHasMedia = Row.Media.Action != EStoryMediaAction::None;
			if (!bHasText && !bHasMinigame && !bHasChoices && !bHasMedia)
			{
				return;
			}

			Out.Emplace(Key, Row);
		});

	// TMap iteration order is a hash order and is not stable between runs or between editor and
	// cooked builds, so the play order has to be re-established explicitly. RowName breaks ties
	// so two rows sharing SceneId and Order still play the same way every time.
	Out.Sort([](const FStoryResolvedLine& A, const FStoryResolvedLine& B)
	{
		const int32 SceneCompare = A.Row.SceneId.ToString().Compare(B.Row.SceneId.ToString());
		if (SceneCompare != 0)
		{
			return SceneCompare < 0;
		}

		if (A.Row.Order != B.Row.Order)
		{
			return A.Row.Order < B.Row.Order;
		}

		return A.RowName.LexicalLess(B.RowName);
	});

	return Out;
}

TArray<FName> UStoryDialogueLibrary::GetSceneIds(UDataTable* DialogueTable)
{
	TArray<FName> Out;

	const TArray<FStoryResolvedLine> AllLines = GetSceneLines(DialogueTable, NAME_None);
	Out.Reserve(AllLines.Num());

	for (const FStoryResolvedLine& Line : AllLines)
	{
		Out.AddUnique(Line.Row.SceneId);
	}

	return Out;
}

TArray<FName> UStoryDialogueLibrary::GetSceneSpeakers(UDataTable* DialogueTable, FName SceneId)
{
	TArray<FName> Out;

	const TArray<FStoryResolvedLine> Lines = GetSceneLines(DialogueTable, SceneId);
	Out.Reserve(Lines.Num());

	for (const FStoryResolvedLine& Line : Lines)
	{
		// None means an unattributed narrator line; there is no character row behind it and it
		// must not claim a portrait slot.
		if (!Line.Row.SpeakerId.IsNone())
		{
			Out.AddUnique(Line.Row.SpeakerId);
		}
	}

	return Out;
}

bool UStoryDialogueLibrary::FindCharacterRow(UDataTable* CharacterTable, FName SpeakerId, FStoryCharacterRow& OutRow)
{
	OutRow = FStoryCharacterRow();

	if (!CharacterTable || SpeakerId.IsNone())
	{
		return false;
	}

	if (CharacterTable->GetRowStruct() != FStoryCharacterRow::StaticStruct())
	{
		const UScriptStruct* RowStruct = CharacterTable->GetRowStruct();
		UE_LOG(LogStory, Error,
			TEXT("Character table '%s' uses row struct '%s' but FStoryCharacterRow is required."),
			*CharacterTable->GetPathName(), RowStruct ? *RowStruct->GetName() : TEXT("None"));
		return false;
	}

	// A missing speaker is a normal case (narrator lines, work-in-progress scenes), so no warn.
	const FStoryCharacterRow* Found = CharacterTable->FindRow<FStoryCharacterRow>(SpeakerId, StoryTableContext, false);
	if (!Found)
	{
		return false;
	}

	OutRow = *Found;
	return true;
}

// -------------------------------------------------------------------------------------------
// Flags
// -------------------------------------------------------------------------------------------

AStoryAvatarActor* UStoryDialogueLibrary::FindStoryAvatar(const UObject* WorldContextObject, FName SpeakerId)
{
	if (const UStoryStageSubsystem* Stage = UStoryStageSubsystem::Get(WorldContextObject))
	{
		return Stage->FindAvatar(SpeakerId);
	}

	return nullptr;
}

void UStoryDialogueLibrary::BeginStoryCameraNow(const UObject* WorldContextObject,
	const FStoryCameraSettings& CameraSettings, APlayerController* PlayerController)
{
	if (UStoryStageSubsystem* Stage = UStoryStageSubsystem::Get(WorldContextObject))
	{
		// The subsystem itself is the owner, which is what stops a scene ending from taking a
		// camera a Blueprint started away from it.
		Stage->BeginStoryCamera(Stage, CameraSettings, PlayerController);
	}
}

void UStoryDialogueLibrary::EndStoryCameraNow(const UObject* WorldContextObject)
{
	if (UStoryStageSubsystem* Stage = UStoryStageSubsystem::Get(WorldContextObject))
	{
		Stage->EndStoryCamera(Stage);
	}
}

void UStoryDialogueLibrary::FocusStoryCameraOnSpeaker(const UObject* WorldContextObject, FName SpeakerId)
{
	if (UStoryStageSubsystem* Stage = UStoryStageSubsystem::Get(WorldContextObject))
	{
		Stage->FocusOnSpeaker(SpeakerId);
	}
}

void UStoryDialogueLibrary::SetStoryFlag(const UObject* WorldContextObject, FName Flag, bool bSet)
{
	if (UStoryDirectorSubsystem* Director = UStoryDirectorSubsystem::Get(WorldContextObject))
	{
		Director->SetStoryFlag(Flag, bSet);
	}
}

bool UStoryDialogueLibrary::HasStoryFlag(const UObject* WorldContextObject, FName Flag)
{
	const UStoryDirectorSubsystem* Director = UStoryDirectorSubsystem::Get(WorldContextObject);
	return Director != nullptr && Director->HasStoryFlag(Flag);
}

// -------------------------------------------------------------------------------------------
// Minigames
// -------------------------------------------------------------------------------------------

TSubclassOf<UStoryMinigameWidgetBase> UStoryDialogueLibrary::ResolveMinigameClass(EStoryMinigameKind Kind)
{
	if (Kind == EStoryMinigameKind::None)
	{
		return nullptr;
	}

	if (const UStoryModuleSettings* Settings = UStoryModuleSettings::Get())
	{
		if (const TSoftClassPtr<UStoryMinigameWidgetBase>* Override = Settings->MinigameWidgetOverrides.Find(Kind))
		{
			if (!Override->IsNull())
			{
				UClass* Loaded = Override->LoadSynchronous();
				if (Loaded && Loaded->IsChildOf(UStoryMinigameWidgetBase::StaticClass()))
				{
					return Loaded;
				}

				// Fall through to the built-in class rather than returning nothing: a broken
				// override in Project Settings should not delete the beat from the scene.
				UE_LOG(LogStory, Warning,
					TEXT("MinigameWidgetOverrides entry '%s' could not be used; falling back to the built-in minigame."),
					*Override->ToString());
			}
		}
	}

	switch (Kind)
	{
	case EStoryMinigameKind::CursorChase:	return UStoryCursorChaseMinigame::StaticClass();
	case EStoryMinigameKind::TimingBar:		return UStoryTimingBarMinigame::StaticClass();
	case EStoryMinigameKind::Simon:			return UStorySimonMinigame::StaticClass();
	case EStoryMinigameKind::WordOrder:		return UStoryWordOrderMinigame::StaticClass();
	case EStoryMinigameKind::LockRing:		return UStoryLockRingMinigame::StaticClass();
	case EStoryMinigameKind::PathTrace:		return UStoryPathTraceMinigame::StaticClass();
	case EStoryMinigameKind::Reaction:		return UStoryReactionMinigame::StaticClass();
	case EStoryMinigameKind::HiddenSpot:	return UStoryHiddenSpotMinigame::StaticClass();
	case EStoryMinigameKind::Balance:		return UStoryBalanceMinigame::StaticClass();
	case EStoryMinigameKind::MemoryPairs:	return UStoryMemoryPairsMinigame::StaticClass();
	default:								return nullptr;
	}
}

EStoryViseme UStoryDialogueLibrary::GetVisemeForCharacter(const FString& SingleCharacter)
{
	if (SingleCharacter.IsEmpty())
	{
		return EStoryViseme::Closed;
	}

	// Only the first letter matters; BP callers routinely pass whole words by accident.
	return FStoryLipSyncDriver::VisemeForCharacter(SingleCharacter[0]);
}
