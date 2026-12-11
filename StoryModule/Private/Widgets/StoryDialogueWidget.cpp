// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#include "Widgets/StoryDialogueWidget.h"

#include "Actors/StoryAvatarActor.h"
#include "Blueprint/StoryDialogueLibrary.h"
#include "Blueprint/WidgetTree.h"
#include "Components/Border.h"
#include "Components/HorizontalBox.h"
#include "Components/HorizontalBoxSlot.h"
#include "Components/Overlay.h"
#include "Components/OverlaySlot.h"
#include "Components/PanelSlot.h"
#include "Components/PanelWidget.h"
#include "Components/SizeBox.h"
#include "Components/SlateWrapperTypes.h"
#include "Components/TextBlock.h"
#include "Components/CanvasPanelSlot.h"
#include "Components/VerticalBox.h"
#include "Components/VerticalBoxSlot.h"
#include "Data/StoryProgression.h"
#include "Engine/DataTable.h"
#include "Engine/World.h"
#include "InputCoreTypes.h"
#include "Layout/Margin.h"
#include "LLM/StoryLLMService.h"
#include "Minigames/StoryMinigameWidgetBase.h"
#include "Settings/StoryModuleSettings.h"
#include "Sound/SoundBase.h"
#include "StoryLog.h"
#include "Styling/SlateColor.h"
#include "System/StoryDirectorSubsystem.h"
#include "System/StoryMediaSubsystem.h"
#include "System/StoryStageSubsystem.h"
#include "Templates/SubclassOf.h"
#include "Templates/UnrealTemplate.h"
#include "Types/SlateEnums.h"
#include "Widgets/StoryCharacterSlotWidget.h"
#include "Widgets/StoryChoiceEntryWidget.h"

namespace StoryDialogueWidgetLocal
{
	/** Guard so a runaway SecondsPerCharacter can never turn the reveal loop into a hang. */
	constexpr int32 MaxCharactersPerFrame = 4096;

	/**
	 * Advancing is one long chain of direct calls: StartLineAtIndex -> BeginTypingCurrentLine ->
	 * OnLineFullyRevealed -> LaunchMinigame -> ContinueAfterLine -> GotoRowOrNext -> and back into
	 * StartLineAtIndex. A row that re-enters that chain without the scene ever pausing - empty text
	 * plus a minigame that cannot be hosted, or a goto cycle - recurses until the stack runs out.
	 * The chain only ever runs on the game thread, so a plain counter is enough to notice.
	 */
	constexpr int32 MaxLineChainDepth = 32;
	static int32 LineChainDepth = 0;

	/**
	 * The fallback layout wraps the minigame host in a USizeBox with a minimum height. Hiding
	 * only the host would leave that reservation behind as an empty gap, so the wrapper has to
	 * follow the host's visibility.
	 */
	static void SetHostVisibility(UPanelWidget* Host, ESlateVisibility NewVisibility)
	{
		if (!Host)
		{
			return;
		}

		Host->SetVisibility(NewVisibility);

		if (USizeBox* Wrapper = Cast<USizeBox>(Host->GetParent()))
		{
			Wrapper->SetVisibility(NewVisibility);
		}
	}

	/**
	 * Parent a portrait to whatever panel a BP bound. Only ever called once the slot has been set
	 * up: UPanelWidget::AddChild turns the child into Slate on the spot when the panel is already
	 * live, and a slot whose widget tree is still empty at that moment keeps an empty Slate root
	 * for good. The fill only applies when the panel happens to be the horizontal box the fallback
	 * layout builds.
	 */
	static void AttachSlotToPanel(UPanelWidget* Panel, UStoryCharacterSlotWidget* Slot)
	{
		if (!Panel || !Slot || Slot->GetParent() != nullptr)
		{
			return;
		}

		// A slot that is the root of a UWidgetComponent also reports no parent, so the guard above
		// would happily pull an avatar's portrait out of the level and into this panel - where it
		// would draw, while the widget component it left behind went blank. A UUserWidget has
		// exactly one parent. Only slots this widget created are ours to reparent.
		if (Slot->GetOuter() != Panel->GetOuter() && Slot->GetTypedOuter<UStoryDialogueWidget>() == nullptr)
		{
			UE_LOG(LogStory, Error,
				TEXT("StoryDialogueWidget: refusing to reparent slot '%s'; it belongs to something else."),
				*Slot->GetName());
			return;
		}

		if (UPanelSlot* PanelSlot = Panel->AddChild(Slot))
		{
			if (UHorizontalBoxSlot* BoxSlot = Cast<UHorizontalBoxSlot>(PanelSlot))
			{
				// Automatic, not Fill: the portraits are a cluster of fixed-size thumbnails pinned
				// to a corner now, so the row must be as wide as its contents rather than as wide
				// as the screen.
				BoxSlot->SetSize(FSlateChildSize(ESlateSizeRule::Automatic));
				BoxSlot->SetHorizontalAlignment(HAlign_Left);
				BoxSlot->SetVerticalAlignment(VAlign_Top);
				BoxSlot->SetPadding(FMargin(0.f, 0.f, 8.f, 0.f));
			}
		}
	}

	/** Display name for prompts and history; falls back to the row id so a line is never anonymous. */
	static FString ResolveSpeakerLabel(FName SpeakerId, const FStoryCharacterRow& Row)
	{
		if (!Row.DisplayName.IsEmpty())
		{
			return Row.DisplayName.ToString();
		}

		return SpeakerId.IsNone() ? FString(TEXT("Narrator")) : SpeakerId.ToString();
	}
}

UStoryDialogueWidget::UStoryDialogueWidget(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	// NativeOnKeyDown is only routed to widgets that can hold focus.
	SetIsFocusable(true);

	CharacterSlotClass = UStoryCharacterSlotWidget::StaticClass();
	ChoiceEntryClass = UStoryChoiceEntryWidget::StaticClass();
	ContinueHintText = NSLOCTEXT("StoryModule", "StoryContinueHint", "Click to continue");

	if (const UStoryModuleSettings* Settings = UStoryModuleSettings::Get())
	{
		if (Settings->DefaultCharactersPerSecond > 0.f)
		{
			CharactersPerSecond = Settings->DefaultCharactersPerSecond;
		}
	}
}

bool UStoryDialogueWidget::Initialize()
{
	const bool bFirstInit = Super::Initialize();

	// Has to happen here. UUserWidget::RebuildWidget() reads WidgetTree->RootWidget exactly once
	// and hands out an SSpacer when it is still null, and that runs before NativeConstruct - a
	// layout built there would be a live object that is simply never in the Slate tree.
	// BuildFallbackLayout only fills in what a BP subclass left unbound, so a second call is free.
	BuildFallbackLayout();

	return bFirstInit;
}

void UStoryDialogueWidget::NativeConstruct()
{
	Super::NativeConstruct();

	// SelfHitTestInvisible is the UUserWidget default and would let every click fall through
	// to the game viewport, which kills click-to-advance.
	SetVisibility(ESlateVisibility::Visible);

	if (SpeakerNameText)
	{
		SpeakerNameText->SetText(FText::GetEmpty());
	}

	if (DialogueText)
	{
		DialogueText->SetText(FText::GetEmpty());
	}

	if (ContinueHint)
	{
		ContinueHint->SetText(ContinueHintText);
		ContinueHint->SetVisibility(ESlateVisibility::Collapsed);
	}

	if (ChoicesPanel)
	{
		ChoicesPanel->SetVisibility(ESlateVisibility::Collapsed);
	}

	StoryDialogueWidgetLocal::SetHostVisibility(MinigameHost, ESlateVisibility::Collapsed);

	ApplyFrameSizes();

	SetKeyboardFocus();
}

void UStoryDialogueWidget::ApplyFrameSizes()
{
	// Runs for a designer's tree as much as for the built-in one. Without this the frame sizes
	// would only ever do anything in the fallback layout - a BP subclass would set MinigameFrameSize
	// and watch nothing happen, with no diagnostic to work from.
	auto SizeFrame = [](UPanelWidget* Host, FVector2D Size, const TCHAR* What)
	{
		if (!Host)
		{
			return;
		}

		USizeBox* Wrapper = Cast<USizeBox>(Host->GetParent());
		if (!Wrapper)
		{
			UE_LOG(LogStory, Verbose,
				TEXT("StoryDialogueWidget: %s is not inside a Size Box, so its frame size is not applied. Wrap it in one to use the setting."),
				What);
			return;
		}

		if (Size.X > 0.f)
		{
			Wrapper->SetWidthOverride(Size.X);
		}
		if (Size.Y > 0.f)
		{
			Wrapper->SetHeightOverride(Size.Y);
		}
	};

	SizeFrame(MinigameHost, MinigameFrameSize, TEXT("MinigameHost"));
}

void UStoryDialogueWidget::NativeDestruct()
{
	// Any LLM reply still in flight refers to a token that no longer exists, so its callback
	// becomes a no-op instead of writing into a torn-down widget.
	++GenerationToken;

	ClearChoices();
	ClearMinigame();
	SilenceAllSlots();
	StopSceneMedia();

	// The one teardown path that always runs. A widget pulled out of the viewport mid-line - a
	// hard cut to another scene, a shared session detaching - never broadcasts anything, and an
	// avatar that was not told would keep its portrait lit for the rest of the level.
	ReleaseWorldAvatars();

	Super::NativeDestruct();
}

void UStoryDialogueWidget::NativeTick(const FGeometry& MyGeometry, float InDeltaTime)
{
	Super::NativeTick(MyGeometry, InDeltaTime);

	// Outside the state switch on purpose: the clip is opened when the line starts and usually
	// arrives while the typewriter is still running, so the state it lands in is Revealing.
	if (!PendingMediaFocusTag.IsNone())
	{
		const UStoryMediaSubsystem* Media = UStoryMediaSubsystem::Get(this);

		if (!Media || !Media->IsMediaBusy())
		{
			// It never got off the ground. Nothing to swing the camera at.
			PendingMediaFocusTag = FName();
		}
		else if (Media->IsMediaPlaying())
		{
			// [FokusDiag] Der Kameraschwenk zum Clip blieb aus und der Pfad protokolliert nichts,
			// also liess sich "Tag nie eingeloest" nicht von "eingeloest, Kamera faehrt trotzdem
			// nicht" unterscheiden. Warning, damit es ohne Verbose-Schalter im Logfile landet.
			UStoryStageSubsystem* Stage = UStoryStageSubsystem::Get(this);
			AActor* Ziel = Stage ? Stage->FindTaggedActor(PendingMediaFocusTag) : nullptr;

			UE_LOG(LogStory, Warning, TEXT("[FokusDiag] Tag=%s Buehne=%d Ziel=%s"),
				*PendingMediaFocusTag.ToString(), Stage ? 1 : 0,
				Ziel ? *Ziel->GetName() : TEXT("keins"));

			if (Stage)
			{
				Stage->SetCameraFocusOverride(Ziel);
			}

			PendingMediaFocusTag = FName();
		}
	}

	switch (PlaybackState)
	{
	case EStoryPlaybackState::Revealing:
		TickReveal(InDeltaTime);
		break;

	case EStoryPlaybackState::Holding:
		// A driven widget never enters Holding (OnLineFullyRevealed parks it in WaitingForInput
		// instead), but a state left over from the moment SetExternallyDriven was flipped would
		// otherwise pace one last line against the owner. Deciding is not ours here.
		if (bExternallyDriven)
		{
			break;
		}

		// A line waiting out a clip does not count down at all until the clip is over; what is left
		// of HoldRemaining then plays out as the beat between the end of the video and the next line.
		if (bHoldingForMedia)
		{
			const UStoryMediaSubsystem* Media = UStoryMediaSubsystem::Get(this);

			if (Media && Media->IsMediaBusy())
			{
				// An armed skip that stays armed forever turns the next stray click into a lost
				// video. It goes back to asking on its own.
				if (bMediaSkipArmed && MediaSkipArmSeconds > 0.f)
				{
					MediaSkipArmRemaining -= InDeltaTime;

					if (MediaSkipArmRemaining <= 0.f)
					{
						bMediaSkipArmed = false;
						UpdateMediaSkipHint();
					}
				}

				break;
			}

			// The clip ran out on its own; nothing to stop.
			ReleaseMediaHold(/*bStopClip=*/ false);
		}

		HoldRemaining -= InDeltaTime;
		if (HoldRemaining <= 0.f)
		{
			HoldRemaining = 0.f;
			ContinueAfterLine();
		}
		break;

	case EStoryPlaybackState::WaitingForInput:
		// Nothing to reveal any more; the only thing that still changes is the caret phase.
		UpdateDialogueTextDisplay(true);
		break;

	default:
		break;
	}
}

FReply UStoryDialogueWidget::NativeOnMouseButtonDown(const FGeometry& InGeometry, const FPointerEvent& InMouseEvent)
{
	const bool bAdvanceableState =
		PlaybackState == EStoryPlaybackState::Revealing ||
		PlaybackState == EStoryPlaybackState::Holding ||
		PlaybackState == EStoryPlaybackState::WaitingForInput;

	if (bClickAdvances && bAdvanceableState)
	{
		Advance();
		return FReply::Handled();
	}

	return Super::NativeOnMouseButtonDown(InGeometry, InMouseEvent);
}

FReply UStoryDialogueWidget::NativeOnKeyDown(const FGeometry& InGeometry, const FKeyEvent& InKeyEvent)
{
	const bool bAdvanceableState =
		PlaybackState == EStoryPlaybackState::Revealing ||
		PlaybackState == EStoryPlaybackState::Holding ||
		PlaybackState == EStoryPlaybackState::WaitingForInput;

	// Shift/Ctrl/Alt arrive as their own key events; skipping a line by resting a hand on
	// shift is not what "any key" is supposed to mean.
	if (bAnyKeyAdvances && bAdvanceableState && !InKeyEvent.GetKey().IsModifierKey())
	{
		Advance();
		return FReply::Handled();
	}

	return Super::NativeOnKeyDown(InGeometry, InKeyEvent);
}

// ---------------------------------------------------------------------------------------------
// Layout
// ---------------------------------------------------------------------------------------------

void UStoryDialogueWidget::BuildFallbackLayout()
{
	if (!WidgetTree)
	{
		return;
	}

	// A designer laid this out. BindWidgetOptional can only resolve against widgets that live
	// in the tree, so a non-null root means every binding that exists is already hooked up and
	// anything still null was deliberately left out.
	if (WidgetTree->RootWidget)
	{
		return;
	}

	// An overlay, not a border, so the three things a scene puts on screen can be placed
	// independently: the portraits pinned to a corner, the minigame in its own frame in the middle,
	// and the dialogue box across the bottom. The old layout stacked all three in one column, which
	// is why the portraits used to claim a full-width band above the text.
	UOverlay* Root = WidgetTree->ConstructWidget<UOverlay>(UOverlay::StaticClass(), TEXT("DialogueRoot"));
	if (!Root)
	{
		UE_LOG(LogStory, Error, TEXT("StoryDialogueWidget: could not construct the fallback root overlay."));
		return;
	}

	// The backdrop must not swallow clicks: they have to reach the user widget itself, which is
	// where click-to-advance lives, while buttons nested below stay hit-testable.
	Root->SetVisibility(ESlateVisibility::SelfHitTestInvisible);
	WidgetTree->RootWidget = Root;

	// -- Portraits: a small cluster in the corner ------------------------------------------------

	if (!SlotsPanel)
	{
		if (UHorizontalBox* Portraits = WidgetTree->ConstructWidget<UHorizontalBox>(UHorizontalBox::StaticClass(), TEXT("SlotsPanel")))
		{
			SlotsPanel = Portraits;

			// HitTestInvisible, not SelfHitTestInvisible: hittestability is inherited down the whole
			// subtree, and PrepareCharacterSlots sets each slot to Visible. Protecting only the panel
			// would leave the portraits themselves able to swallow a click meant for advancing.
			Portraits->SetVisibility(ESlateVisibility::HitTestInvisible);

			if (UOverlaySlot* PortraitsSlot = Cast<UOverlaySlot>(Root->AddChild(Portraits)))
			{
				// Automatic, not Fill: each portrait is a fixed-size thumbnail and the row is only
				// as wide as the characters that are actually on screen.
				PortraitsSlot->SetHorizontalAlignment(ScreenPortraitHAlign);
				PortraitsSlot->SetVerticalAlignment(ScreenPortraitVAlign);
				PortraitsSlot->SetPadding(ScreenPortraitMargin);
			}
		}
	}

	// -- Minigame: its own frame, centred --------------------------------------------------------

	if (!MinigameHost)
	{
		USizeBox* HostBox = WidgetTree->ConstructWidget<USizeBox>(USizeBox::StaticClass(), TEXT("MinigameSizeBox"));
		UOverlay* HostOverlay = WidgetTree->ConstructWidget<UOverlay>(UOverlay::StaticClass(), TEXT("MinigameHost"));

		if (HostBox && HostOverlay)
		{
			// A fixed frame rather than a full-width band with a minimum height. A minigame is a
			// panel the player works in, and one stretched across the screen reads as the whole UI
			// having changed rather than as something opening inside the conversation.
			HostBox->SetWidthOverride(FMath::Max(64.f, MinigameFrameSize.X));
			HostBox->SetHeightOverride(FMath::Max(64.f, MinigameFrameSize.Y));
			HostBox->SetContent(HostOverlay);
			HostBox->SetVisibility(ESlateVisibility::Collapsed);
			HostOverlay->SetVisibility(ESlateVisibility::Collapsed);
			MinigameHost = HostOverlay;

			if (UOverlaySlot* HostSlot = Cast<UOverlaySlot>(Root->AddChild(HostBox)))
			{
				HostSlot->SetHorizontalAlignment(HAlign_Center);
				HostSlot->SetVerticalAlignment(VAlign_Center);
				HostSlot->SetPadding(MinigameFrameMargin);
			}
		}
	}

	// -- Dialogue box: across the bottom ---------------------------------------------------------

	UBorder* Box = WidgetTree->ConstructWidget<UBorder>(UBorder::StaticClass(), TEXT("DialogueBorder"));
	if (!Box)
	{
		UE_LOG(LogStory, Error, TEXT("StoryDialogueWidget: could not construct the fallback dialogue border."));
		return;
	}

	Box->SetBrushColor(FLinearColor(0.f, 0.f, 0.f, 0.55f));
	Box->SetPadding(FMargin(18.f, 14.f, 18.f, 14.f));
	Box->SetVisibility(ESlateVisibility::SelfHitTestInvisible);

	if (!DialogueBorder)
	{
		DialogueBorder = Box;
	}

	if (UOverlaySlot* BoxSlot = Cast<UOverlaySlot>(Root->AddChild(Box)))
	{
		BoxSlot->SetHorizontalAlignment(HAlign_Fill);
		BoxSlot->SetVerticalAlignment(VAlign_Bottom);
	}

	UVerticalBox* Column = WidgetTree->ConstructWidget<UVerticalBox>(UVerticalBox::StaticClass(), TEXT("DialogueColumn"));
	if (!Column)
	{
		return;
	}

	Box->SetContent(Column);

	if (!SpeakerNameText)
	{
		if (UTextBlock* Name = WidgetTree->ConstructWidget<UTextBlock>(UTextBlock::StaticClass(), TEXT("SpeakerNameText")))
		{
			SpeakerNameText = Name;
			Name->SetVisibility(ESlateVisibility::HitTestInvisible);

			if (UVerticalBoxSlot* NameSlot = Cast<UVerticalBoxSlot>(Column->AddChild(Name)))
			{
				NameSlot->SetSize(FSlateChildSize(ESlateSizeRule::Automatic));
				NameSlot->SetHorizontalAlignment(HAlign_Left);
				NameSlot->SetPadding(FMargin(0.f, 0.f, 0.f, 2.f));
			}
		}
	}

	if (!DialogueText)
	{
		if (UTextBlock* Body = WidgetTree->ConstructWidget<UTextBlock>(UTextBlock::StaticClass(), TEXT("DialogueText")))
		{
			DialogueText = Body;
			Body->SetAutoWrapText(true);
			Body->SetVisibility(ESlateVisibility::HitTestInvisible);

			if (UVerticalBoxSlot* BodySlot = Cast<UVerticalBoxSlot>(Column->AddChild(Body)))
			{
				BodySlot->SetSize(FSlateChildSize(ESlateSizeRule::Automatic));
				BodySlot->SetHorizontalAlignment(HAlign_Fill);
				BodySlot->SetPadding(FMargin(0.f, 0.f, 0.f, 8.f));
			}
		}
	}

	if (!ChoicesPanel)
	{
		if (UVerticalBox* Choices = WidgetTree->ConstructWidget<UVerticalBox>(UVerticalBox::StaticClass(), TEXT("ChoicesPanel")))
		{
			ChoicesPanel = Choices;
			Choices->SetVisibility(ESlateVisibility::Collapsed);

			if (UVerticalBoxSlot* ChoicesSlot = Cast<UVerticalBoxSlot>(Column->AddChild(Choices)))
			{
				ChoicesSlot->SetSize(FSlateChildSize(ESlateSizeRule::Automatic));
				ChoicesSlot->SetHorizontalAlignment(HAlign_Fill);
				ChoicesSlot->SetPadding(FMargin(0.f, 0.f, 0.f, 6.f));
			}
		}
	}

	if (!ContinueHint)
	{
		if (UTextBlock* Hint = WidgetTree->ConstructWidget<UTextBlock>(UTextBlock::StaticClass(), TEXT("ContinueHint")))
		{
			ContinueHint = Hint;
			Hint->SetJustification(ETextJustify::Right);
			Hint->SetVisibility(ESlateVisibility::Collapsed);

			if (UVerticalBoxSlot* HintSlot = Cast<UVerticalBoxSlot>(Column->AddChild(Hint)))
			{
				HintSlot->SetSize(FSlateChildSize(ESlateSizeRule::Automatic));
				HintSlot->SetHorizontalAlignment(HAlign_Right);
			}
		}
	}
}

// ---------------------------------------------------------------------------------------------
// Playback entry points
// ---------------------------------------------------------------------------------------------

void UStoryDialogueWidget::PlayScene(UDataTable* InCharacterTable, UDataTable* InDialogueTable, FName InSceneId)
{
	DialogueTable = InDialogueTable;

	// Resolve into a local first: PlayResolvedLines assigns straight into Lines, and handing it
	// our own member would be a self-assignment.
	const TArray<FStoryResolvedLine> Resolved = UStoryDialogueLibrary::GetSceneLines(InDialogueTable, InSceneId);

	PlayResolvedLines(InCharacterTable, Resolved, InSceneId);
}

void UStoryDialogueWidget::PlayResolvedLines(UDataTable* InCharacterTable, const TArray<FStoryResolvedLine>& InLines, FName InSceneId)
{
	CharacterTable = InCharacterTable;
	SceneId = InSceneId;
	Lines = InLines;

	// Everything the previous scene had in flight is now stale.
	++GenerationToken;
	GeneratedTextCache.Reset();
	ClearChoices();
	ClearMinigame();

	CurrentLineIndex = INDEX_NONE;
	CurrentText.Reset();
	RevealedCount = 0;
	RevealAccumulator = 0.f;
	PunctuationDebt = 0.f;
	HoldRemaining = 0.f;

	// Branches taken in earlier scenes have to gate this one's lines, so the durable set is
	// folded in before any RequiredFlag/ForbiddenFlag test runs.
	if (const UStoryDirectorSubsystem* Director = UStoryDirectorSubsystem::Get(this))
	{
		for (const FName& Flag : Director->GetStoryFlags())
		{
			StoryFlags.Add(Flag);
		}
	}

	PrepareCharacterSlots();

	OnSceneStartedBP(SceneId);

	if (Lines.Num() == 0)
	{
		UE_LOG(LogStory, Warning, TEXT("StoryDialogueWidget: scene '%s' resolved to no lines."), *SceneId.ToString());

		// Ending it is the owner's call, and Finished is a one-way door here: StartLineAtIndex bails
		// on that state, so a driven widget that parked itself in it would ignore every ShowExternalLine
		// for the rest of the scene and draw an empty box while the others read. Left Idle instead, so
		// the state push that follows this call still lands - and the owner's bFinished still ends it.
		if (!bExternallyDriven)
		{
			SetPlaybackState(EStoryPlaybackState::Finished);
			OnSceneFinished.Broadcast(SceneId);
		}

		return;
	}

	if (bExternallyDriven)
	{
		// The owner decides which row is current; it arrives via ShowExternalLine. Walking into line 0
		// here would show the wrong text to a late joiner, and - worse - a scene whose first rows are
		// all gated out would end locally through StartLineAtIndex -> StopScene before the first push
		// ever arrived. Line 0's SetFlag would also have been mirrored into the durable director set.
		SetPlaybackState(EStoryPlaybackState::Idle);
		return;
	}

	// StartLineAtIndex ends the scene cleanly when every line is gated out.
	StartLineAtIndex(NextPlayableIndex(0));
}

void UStoryDialogueWidget::Advance()
{
	// A BP handler on OnLineFinished that calls Advance() again would otherwise recurse through
	// the whole rest of the scene in one frame.
	if (bAdvancing)
	{
		return;
	}

	TGuardValue<bool> AdvanceGuard(bAdvancing, true);

	if (bExternallyDriven)
	{
		const bool bAdvanceableState =
			PlaybackState == EStoryPlaybackState::Revealing ||
			PlaybackState == EStoryPlaybackState::Holding ||
			PlaybackState == EStoryPlaybackState::WaitingForInput;

		if (!bAdvanceableState)
		{
			return;
		}

		// Predicted locally and deliberately so. The owner answers a first click with "the line is
		// revealed", which is exactly what RevealAll does here - both machines end up in the same
		// place, so predicting it cannot desync anything, and the button stays instant instead of
		// waiting out a round trip before a single letter moves.
		if (PlaybackState == EStoryPlaybackState::Revealing)
		{
			RevealAll();
		}

		// Never ContinueAfterLine: which line comes next is the owner's answer, and it arrives
		// through ShowExternalLine.
		OnAdvanceRequested.Broadcast();
		return;
	}

	switch (PlaybackState)
	{
	case EStoryPlaybackState::Revealing:
		RevealAll();
		break;

	case EStoryPlaybackState::WaitingForInput:
	case EStoryPlaybackState::Holding:
		// A line waiting out a clip answers the click with the skip prompt instead of the next
		// line, until the prompt has been answered twice.
		if (HandleMediaSkipInput())
		{
			break;
		}

		ContinueAfterLine();
		break;

	default:
		// Choices and minigames own their own input; generating text has nothing to skip to.
		break;
	}
}

void UStoryDialogueWidget::RevealAll()
{
	// Only meaningful while the typewriter is running. A BP calling this during a minigame or a
	// choice prompt would otherwise re-enter OnLineFullyRevealed and launch a second minigame on
	// top of the first, orphaning the one already in the host.
	if (PlaybackState != EStoryPlaybackState::Revealing)
	{
		return;
	}

	// Deliberately does not replay the skipped characters into the slot: feeding a hundred
	// letters in one frame would fire a hundred voice blips.
	RevealedCount = CurrentText.Len();
	RevealAccumulator = 0.f;
	PunctuationDebt = 0.f;

	OnLineFullyRevealed();
}

void UStoryDialogueWidget::StopScene()
{
	SilenceAllSlots();
	ClearChoices();
	ClearMinigame();
	ReleaseWorldAvatars();
	StopSceneMedia();

	SetPlaybackState(EStoryPlaybackState::Finished);

	// The director owns this widget's lifetime; tearing ourselves out of the viewport here
	// would pull the rug out from under its queue handling.
	OnSceneFinished.Broadcast(SceneId);
}

void UStoryDialogueWidget::ResetScene()
{
	SilenceAllSlots();
	ClearChoices();
	ClearMinigame();
	StopSceneMedia();

	CurrentText.Reset();
	RevealedCount = 0;
	RevealAccumulator = 0.f;
	PunctuationDebt = 0.f;
	HoldRemaining = 0.f;
	CurrentLineIndex = INDEX_NONE;

	if (DialogueText)
	{
		DialogueText->SetText(FText::GetEmpty());
	}

	if (SpeakerNameText)
	{
		SpeakerNameText->SetText(FText::GetEmpty());
	}

	if (ContinueHint)
	{
		ContinueHint->SetVisibility(ESlateVisibility::Collapsed);
	}

	SetPlaybackState(EStoryPlaybackState::Idle);
}

// ---------------------------------------------------------------------------------------------
// Queries
// ---------------------------------------------------------------------------------------------

FName UStoryDialogueWidget::GetCurrentRowName() const
{
	return Lines.IsValidIndex(CurrentLineIndex) ? Lines[CurrentLineIndex].RowName : NAME_None;
}

FName UStoryDialogueWidget::GetCurrentSpeakerId() const
{
	return Lines.IsValidIndex(CurrentLineIndex) ? Lines[CurrentLineIndex].Row.SpeakerId : NAME_None;
}

UStoryCharacterSlotWidget* UStoryDialogueWidget::GetSlotForSpeaker(FName InSpeakerId) const
{
	// Unused slots also report None, so a narrator line must never match one of them.
	if (InSpeakerId.IsNone())
	{
		return nullptr;
	}

	// The level wins. A speaker is never in both places at once - PrepareCharacterSlots gives an
	// avatar-backed character no on-screen slot at all - and that rule is load-bearing rather than
	// tidy: a UUserWidget has exactly one parent, so a slot pulled into the dialogue tree would go
	// blank inside the widget component it was drawn in.
	if (UStoryCharacterSlotWidget* WorldSlot = GetWorldSlotForSpeaker(InSpeakerId))
	{
		return WorldSlot;
	}

	for (const TObjectPtr<UStoryCharacterSlotWidget>& CharacterSlot : CharacterSlots)
	{
		if (CharacterSlot && CharacterSlot->GetSpeakerId() == InSpeakerId)
		{
			return CharacterSlot;
		}
	}

	return nullptr;
}

// ---------------------------------------------------------------------------------------------
// Character slots
// ---------------------------------------------------------------------------------------------

void UStoryDialogueWidget::PrepareCharacterSlots()
{
	const int32 SlotCap = FMath::Clamp(MaxCharacterSlots, 1, 8);

	// First appearance order is the authoring order a writer expects to see left to right.
	TArray<FName> AllParticipants;
	for (const FStoryResolvedLine& Line : Lines)
	{
		const FName SpeakerId = Line.Row.SpeakerId;

		if (!SpeakerId.IsNone())
		{
			AllParticipants.AddUnique(SpeakerId);
		}
	}

	// -- Split into "has a body in the level" and "gets a portrait here" -------------------------
	//
	// The cap only applies to the second group. An avatar costs no slot, so a scene with six
	// speakers standing in the room is fine even at MaxCharacterSlots 4 - and the cap still stops
	// the seventh portrait from writing over the first, which is what dropping a character looks
	// like from the inside.

	const UStoryModuleSettings* ModuleSettings = UStoryModuleSettings::Get();
	const bool bAllowAvatars = bUseWorldAvatars && (!ModuleSettings || ModuleSettings->bUseWorldAvatars);
	UStoryStageSubsystem* Stage = bAllowAvatars ? UStoryStageSubsystem::Get(this) : nullptr;

	// Kept so avatars the previous scene used but this one does not can be told it is over.
	TMap<FName, TWeakObjectPtr<AStoryAvatarActor>> PreviousAvatars = MoveTemp(WorldAvatars);
	WorldAvatars.Reset();

	TArray<FName> Participants;
	TArray<FName> Dropped;

	for (const FName& Candidate : AllParticipants)
	{
		FStoryCharacterRow CandidateRow;
		const bool bHasRow = LookupCharacter(Candidate, CandidateRow);

		if (Stage)
		{
			if (AStoryAvatarActor* Avatar = Stage->FindAvatar(Candidate))
			{
				if (!bHasRow)
				{
					// Not fatal - an avatar with a mesh and no portrait row still speaks and still
					// animates - but it means no lip-sync material and no voice blips.
					UE_LOG(LogStory, Warning,
						TEXT("StoryDialogueWidget: avatar for speaker '%s' has no row in the character table."),
						*Candidate.ToString());
				}

				Avatar->EnterScene(CandidateRow);
				WorldAvatars.Add(Candidate, Avatar);
				continue;
			}
		}

		if (Participants.Num() < SlotCap)
		{
			Participants.Add(Candidate);
		}
		else
		{
			Dropped.AddUnique(Candidate);
		}
	}

	for (const TPair<FName, TWeakObjectPtr<AStoryAvatarActor>>& Previous : PreviousAvatars)
	{
		if (WorldAvatars.Contains(Previous.Key))
		{
			continue;
		}

		if (AStoryAvatarActor* Avatar = Previous.Value.Get())
		{
			Avatar->LeaveScene();
		}
	}

	for (const FName& Missing : Dropped)
	{
		UE_LOG(LogStory, Warning,
			TEXT("StoryDialogueWidget: scene '%s' has more on-screen speakers than MaxCharacterSlots (%d); '%s' gets no portrait."),
			*SceneId.ToString(), SlotCap, *Missing.ToString());
	}

	TArray<FName> Assignment;
	Assignment.Init(NAME_None, SlotCap);

	TArray<FName> Unplaced;
	Unplaced.Reserve(Participants.Num());

	// Pass one: honour explicit SlotIndex requests, because those are the ones a designer
	// positioned against a background art plate.
	for (const FName& Participant : Participants)
	{
		FStoryCharacterRow Row;
		const bool bFound = LookupCharacter(Participant, Row);

		if (bFound && Row.SlotIndex >= 0 && Row.SlotIndex < SlotCap && Assignment[Row.SlotIndex].IsNone())
		{
			Assignment[Row.SlotIndex] = Participant;
		}
		else
		{
			Unplaced.Add(Participant);
		}
	}

	// Pass two: everyone else takes the free slot their Side asks for.
	for (const FName& Participant : Unplaced)
	{
		FStoryCharacterRow Row;
		LookupCharacter(Participant, Row);

		int32 Chosen = INDEX_NONE;

		if (Row.Side == EStoryPortraitSide::Right)
		{
			for (int32 Index = SlotCap - 1; Index >= 0; --Index)
			{
				if (Assignment[Index].IsNone())
				{
					Chosen = Index;
					break;
				}
			}
		}
		else
		{
			for (int32 Index = 0; Index < SlotCap; ++Index)
			{
				if (Assignment[Index].IsNone())
				{
					Chosen = Index;
					break;
				}
			}
		}

		if (Chosen == INDEX_NONE)
		{
			// Participants is capped at SlotCap above, so there is always a free slot left for
			// each of them. Reaching this would mean that cap moved and somebody goes unportrayed.
			UE_LOG(LogStory, Warning, TEXT("StoryDialogueWidget: no free portrait slot for '%s' in scene '%s'."),
				*Participant.ToString(), *SceneId.ToString());
			continue;
		}

		Assignment[Chosen] = Participant;
	}

	int32 HighestUsed = INDEX_NONE;
	for (int32 Index = 0; Index < SlotCap; ++Index)
	{
		if (!Assignment[Index].IsNone())
		{
			HighestUsed = Index;
		}
	}

	// Slots are created in ascending order so the panel's child order matches the slot index
	// even when only the right-hand ones are occupied.
	for (int32 Index = 0; Index <= HighestUsed; ++Index)
	{
		UStoryCharacterSlotWidget* CharacterSlot = AcquireSlot(Index);
		if (!CharacterSlot)
		{
			continue;
		}

		const FName Assigned = Assignment[Index];

		FStoryCharacterRow Row;
		if (!Assigned.IsNone() && !LookupCharacter(Assigned, Row))
		{
			UE_LOG(LogStory, Warning, TEXT("StoryDialogueWidget: speaker '%s' has no row in the character table."),
				*Assigned.ToString());
		}

		// Set up first, parent second - the portrait only exists once SetupCharacter has run, and
		// a slot handed to a live panel before that keeps an empty Slate root for good. A gap in
		// the middle of the row goes through the same steps with an empty character: it still
		// needs its tree built before it is realised, and dropping its speaker id keeps
		// GetSlotForSpeaker from handing out a collapsed leftover from the previous scene.
		CharacterSlot->SetupCharacter(Assigned, Row);

		// A thumbnail with the name under it: this is the inset next to the conversation, not the
		// character standing in the room.
		CharacterSlot->ApplyPortraitPresentation(/*bFillFrame=*/ false, /*bShowNameLabel=*/ true, ScreenPortraitSize);

		StoryDialogueWidgetLocal::AttachSlotToPanel(SlotsPanel, CharacterSlot);

		CharacterSlot->SetActiveSpeaker(false);
		CharacterSlot->SetVisibility(Assigned.IsNone() ? ESlateVisibility::Collapsed : ESlateVisibility::Visible);
	}

	// Slots left over from a longer previous scene.
	for (int32 Index = HighestUsed + 1; Index < CharacterSlots.Num(); ++Index)
	{
		if (CharacterSlots[Index])
		{
			CharacterSlots[Index]->EndSpeaking();
			CharacterSlots[Index]->SetActiveSpeaker(false);

			// Collapsing stops the slot ticking, so the eased mouth-close in EndSpeaking would
			// never finish; snap the material to rest before it loses its frames.
			CharacterSlots[Index]->ResetLipSync();
			CharacterSlots[Index]->SetVisibility(ESlateVisibility::Collapsed);
		}
	}

	// Every speaker is standing in the level, so the portrait strip has nothing to show. Left
	// visible it would still claim its share of the layout - the fallback gives it a Fill slot -
	// and the dialogue box would sit at the bottom of an empty band.
	if (SlotsPanel)
	{
		SlotsPanel->SetVisibility(HighestUsed >= 0 ? ESlateVisibility::HitTestInvisible : ESlateVisibility::Collapsed);
	}
}

UStoryCharacterSlotWidget* UStoryDialogueWidget::GetWorldSlotForSpeaker(FName InSpeakerId) const
{
	if (InSpeakerId.IsNone())
	{
		return nullptr;
	}

	if (const TWeakObjectPtr<AStoryAvatarActor>* Found = WorldAvatars.Find(InSpeakerId))
	{
		if (const AStoryAvatarActor* Avatar = Found->Get())
		{
			return Avatar->GetSlotWidget();
		}
	}

	return nullptr;
}

void UStoryDialogueWidget::ReleaseWorldAvatars()
{
	for (const TPair<FName, TWeakObjectPtr<AStoryAvatarActor>>& Pair : WorldAvatars)
	{
		if (AStoryAvatarActor* Avatar = Pair.Value.Get())
		{
			Avatar->LeaveScene();
		}
	}

	WorldAvatars.Reset();
}

UStoryCharacterSlotWidget* UStoryDialogueWidget::AcquireSlot(int32 SlotIndex)
{
	if (SlotIndex < 0)
	{
		return nullptr;
	}

	if (CharacterSlots.IsValidIndex(SlotIndex) && CharacterSlots[SlotIndex])
	{
		return CharacterSlots[SlotIndex];
	}

	if (!SlotsPanel)
	{
		UE_LOG(LogStory, Warning, TEXT("StoryDialogueWidget: no SlotsPanel, character portraits cannot be shown."));
		return nullptr;
	}

	if (CharacterSlots.Num() <= SlotIndex)
	{
		CharacterSlots.SetNum(SlotIndex + 1);
	}

	const TSubclassOf<UStoryCharacterSlotWidget> SlotClass =
		CharacterSlotClass ? CharacterSlotClass : TSubclassOf<UStoryCharacterSlotWidget>(UStoryCharacterSlotWidget::StaticClass());

	UStoryCharacterSlotWidget* CharacterSlot = CreateWidget<UStoryCharacterSlotWidget>(this, SlotClass);
	if (!CharacterSlot)
	{
		UE_LOG(LogStory, Error, TEXT("StoryDialogueWidget: failed to create a character slot widget."));
		return nullptr;
	}

	CharacterSlots[SlotIndex] = CharacterSlot;

	// Deliberately not parented here. PrepareCharacterSlots calls SetupCharacter first and only
	// then hands the slot to the panel, because AddChild realises the child immediately when the
	// panel is already live.
	return CharacterSlot;
}

bool UStoryDialogueWidget::LookupCharacter(FName InSpeakerId, FStoryCharacterRow& OutRow) const
{
	if (!CharacterTable || InSpeakerId.IsNone())
	{
		return false;
	}

	// bWarnIfRowMissing is off: narrator-adjacent ids and partially authored tables are normal
	// during production and would spam the log every single line.
	if (const FStoryCharacterRow* Found = CharacterTable->FindRow<FStoryCharacterRow>(InSpeakerId, TEXT("StoryDialogue"), false))
	{
		OutRow = *Found;
		return true;
	}

	return false;
}

void UStoryDialogueWidget::SilenceAllSlots()
{
	for (const TObjectPtr<UStoryCharacterSlotWidget>& CharacterSlot : CharacterSlots)
	{
		if (CharacterSlot)
		{
			CharacterSlot->EndSpeaking();
			CharacterSlot->SetActiveSpeaker(false);
		}
	}

	// The avatars too, and for the same reason the on-screen slots are here: this is the only path
	// that stops a voice-over hard. A world-hosted speaker left out of it would keep talking over
	// the next line, over the end of the scene, and - since its audio component is deliberately not
	// self-destroying - over whatever comes after that.
	for (const TPair<FName, TWeakObjectPtr<AStoryAvatarActor>>& Pair : WorldAvatars)
	{
		if (const AStoryAvatarActor* Avatar = Pair.Value.Get())
		{
			if (UStoryCharacterSlotWidget* WorldSlot = Avatar->GetSlotWidget())
			{
				WorldSlot->EndSpeaking();
				WorldSlot->SetActiveSpeaker(false);
			}
		}
	}
}

// ---------------------------------------------------------------------------------------------
// Line flow
// ---------------------------------------------------------------------------------------------

// Both of these are one-liners on purpose. A shared scene has the server walking the same lines
// with the same rules, and the moment the widget grows its own idea of "which row" or "what comes
// next" the two machines show different text with nothing to tell them apart.
int32 UStoryDialogueWidget::IndexOfRow(FName RowName) const
{
	return StoryProgression::IndexOfRow(Lines, RowName);
}

int32 UStoryDialogueWidget::NextPlayableIndex(int32 FromIndex) const
{
	return StoryProgression::NextPlayableIndex(Lines, FromIndex, StoryFlags);
}

void UStoryDialogueWidget::StartLineAtIndex(int32 Index)
{
	if (!Lines.IsValidIndex(Index))
	{
		StopScene();
		return;
	}

	// A row that walks straight back into this function without the scene ever pausing would
	// recurse until the stack runs out. Ending the scene on a data bug is ugly; crashing is worse.
	if (StoryDialogueWidgetLocal::LineChainDepth >= StoryDialogueWidgetLocal::MaxLineChainDepth)
	{
		UE_LOG(LogStory, Error,
			TEXT("StoryDialogueWidget: scene '%s' chained %d lines without pausing, at row '%s'; it is looping. Stopping it."),
			*SceneId.ToString(), StoryDialogueWidgetLocal::MaxLineChainDepth, *Lines[Index].RowName.ToString());

		StopScene();
		return;
	}

	TGuardValue<int32> ChainGuard(StoryDialogueWidgetLocal::LineChainDepth, StoryDialogueWidgetLocal::LineChainDepth + 1);

	CurrentLineIndex = Index;

	// Copied rather than referenced: the delegates below can run BP that replays or stops the
	// scene, which would reallocate Lines out from under a reference.
	const FName RowName = Lines[Index].RowName;
	const FStoryLineRow Row = Lines[Index].Row;

	if (!Row.SetFlag.IsNone())
	{
		SetStoryFlag(Row.SetFlag, true);
	}

	OnLineStarted.Broadcast(RowName, Row.SpeakerId);

	// A listener may have torn the scene down. StopScene leaves CurrentLineIndex alone, so the
	// playback state is the only thing that tells us it did.
	if (CurrentLineIndex != Index || !Lines.IsValidIndex(Index)
		|| PlaybackState == EStoryPlaybackState::Finished)
	{
		return;
	}

	// Before the text rather than after it: a clip that is meant to be running behind a line has to
	// be opening while the line types itself out, not once it is finished. A row that generates its
	// text through an LLM would otherwise start its video a round trip late.
	ApplyLineCues(Row, RowName);

	// Exactly one mouth moves at a time, so close the previous one before opening this one.
	SilenceAllSlots();

	FStoryCharacterRow CharacterRow;
	const bool bHasCharacter = LookupCharacter(Row.SpeakerId, CharacterRow);

	// Highlighted from here, but the mouth and the voice-over wait for the text: a bGenerateWithLLM
	// row spends the whole request in GeneratingText, and a portrait flapping at an empty dialogue
	// box for the length of an HTTP round-trip reads as a bug. BeginTypingCurrentLine starts them.
	if (UStoryCharacterSlotWidget* CharacterSlot = GetSlotForSpeaker(Row.SpeakerId))
	{
		CharacterSlot->SetActiveSpeaker(true);
	}

	// The camera swings here rather than in BeginTypingCurrentLine: a move that waited for an LLM
	// round trip would arrive after the character had already started talking, and the point of the
	// move is to be looking at them when they do. A speaker with no avatar - a narrator, or a
	// character presented on screen - leaves the framing where it is.
	if (UStoryStageSubsystem* Stage = UStoryStageSubsystem::Get(this))
	{
		Stage->FocusOnSpeaker(Row.SpeakerId);
	}

	if (SpeakerNameText)
	{
		if (bHasCharacter && !Row.SpeakerId.IsNone())
		{
			SpeakerNameText->SetText(CharacterRow.DisplayName);
			SpeakerNameText->SetColorAndOpacity(FSlateColor(CharacterRow.NameColor));
		}
		else
		{
			// Narrator lines are unattributed by design.
			SpeakerNameText->SetText(FText::GetEmpty());
		}
	}

	UStoryLLMService* LLM = UStoryLLMService::Get(this);
	if (Row.bGenerateWithLLM && LLM && LLM->IsGenerationEnabled())
	{
		SetPlaybackState(EStoryPlaybackState::GeneratingText);
		RequestGeneratedLine(Index);
		return;
	}

	CurrentText = Row.Line.ToString();
	BeginTypingCurrentLine();
}

void UStoryDialogueWidget::ApplyLineCues(const FStoryLineRow& Row, FName RowName)
{
	bLineMediaCuePending = false;

	if (Row.Media.Action != EStoryMediaAction::None)
	{
		if (Row.Media.Trigger == EStoryMediaTrigger::AfterInput)
		{
			// Held until the line has been read and acknowledged. ContinueAfterLine spends it.
			bLineMediaCuePending = true;
		}
		else
		{
			RunMediaCue(Row.Media);
		}
	}

	if (!Row.StageEvent.IsNone())
	{
		if (UStoryDirectorSubsystem* Director = UStoryDirectorSubsystem::Get(this))
		{
			Director->BroadcastStageEvent(Row.StageEvent, RowName);
		}
	}
}

void UStoryDialogueWidget::RunMediaCue(const FStoryMediaCue& Cue)
{
	// Deliberately runs on a driven widget too. A clip on a screen is presentation, and a shared
	// scene that showed the video on one machine only would be two different scenes. What a driven
	// widget does not do is let the clip decide when the line ends; that stays with whoever owns
	// the progress (see OnLineFullyRevealed).
	UStoryMediaSubsystem* Media = UStoryMediaSubsystem::Get(this);

	if (!Media)
	{
		return;
	}

	Media->ApplyCue(Cue);

	// The shot goes where the clip is, but not yet: the tag is armed here and spent in NativeTick,
	// once the clip is really playing. See PendingMediaFocusTag.
	PendingMediaFocusTag = (Cue.Action == EStoryMediaAction::Play && Media->IsMediaBusy())
		? Cue.CameraFocusTag
		: FName();

	if (Cue.Action == EStoryMediaAction::Stop)
	{
		if (UStoryStageSubsystem* Stage = UStoryStageSubsystem::Get(this))
		{
			Stage->ClearCameraFocusOverride();
		}
	}

	// Remembered so teardown knows what this scene started and whether it was asked to clean it up.
	// Only Play and Stop touch it: a Pause is still the same clip, and forgetting it there would
	// leave a paused frame on screen for the rest of the level.
	if (Cue.Action == EStoryMediaAction::Play)
	{
		ActiveMediaCue = Cue;
	}
	else if (Cue.Action == EStoryMediaAction::Stop)
	{
		ActiveMediaCue = FStoryMediaCue();
	}
}

bool UStoryDialogueWidget::FireDeferredMediaCue()
{
	if (!Lines.IsValidIndex(CurrentLineIndex))
	{
		return false;
	}

	const FStoryLineRow Row = Lines[CurrentLineIndex].Row;

	RunMediaCue(Row.Media);

	return BeginMediaHold(Row);
}

bool UStoryDialogueWidget::BeginMediaHold(const FStoryLineRow& Row)
{
	if (Row.Media.Action != EStoryMediaAction::Play || !Row.Media.bHoldLineUntilFinished
		|| Row.Media.bLoop)
	{
		return false;
	}

	const UStoryMediaSubsystem* Media = UStoryMediaSubsystem::Get(this);

	// Nothing opened, so there is nothing to wait for. Falling through is what keeps a scene
	// playable on a machine whose decoder refused the file.
	if (!Media || !Media->IsMediaBusy())
	{
		return false;
	}

	bHoldingForMedia = true;
	bMediaSkipArmed = false;
	HoldRemaining = FMath::Max(0.f, Row.HoldSeconds);

	UpdateMediaSkipHint();

	SetPlaybackState(EStoryPlaybackState::Holding);

	return true;
}

bool UStoryDialogueWidget::HandleMediaSkipInput()
{
	if (!bHoldingForMedia)
	{
		return false;
	}

	const UStoryMediaSubsystem* Media = UStoryMediaSubsystem::Get(this);

	// The clip finished between the last tick and this click. Let the click through: the player
	// aimed it at a prompt that is already gone, and eating it would read as a dropped input.
	if (!Media || !Media->IsMediaBusy())
	{
		ReleaseMediaHold(/*bStopClip=*/ false);
		return false;
	}

	if (!bMediaSkipArmed)
	{
		bMediaSkipArmed = true;
		MediaSkipArmRemaining = MediaSkipArmSeconds;
		UpdateMediaSkipHint();

		// Handled: this click bought the confirmation, not the skip.
		return true;
	}

	ReleaseMediaHold(/*bStopClip=*/ true);

	// Not handled, so the caller advances the line - which is what the player just asked for twice.
	return false;
}

void UStoryDialogueWidget::ApplyMediaHoldBoxSize(bool bHolding)
{
	// Der Kasten haengt in einem punktverankerten Canvas-Slot fester Groesse. Waehrend eines
	// Clips steht nur der Skip-Hinweis darin, und 920x170 verdecken davon mehr Film als noetig.
	if (!DialogueBorder || MediaHoldBoxSize.IsNearlyZero())
	{
		return;
	}

	UCanvasPanelSlot* CanvasSlot = Cast<UCanvasPanelSlot>(DialogueBorder->Slot);

	if (!CanvasSlot)
	{
		return;
	}

	if (bHolding)
	{
		// Nur beim ERSTEN Halt merken - ein zweiter wuerde sonst die verkleinerte Groesse als
		// Ausgangsgroesse aufzeichnen und der Kasten kaeme nie wieder auf seine volle Breite.
		if (!bHasDialogueBoxSizeBeforeHold)
		{
			DialogueBoxSizeBeforeHold = CanvasSlot->GetSize();
			bHasDialogueBoxSizeBeforeHold = true;
		}

		CanvasSlot->SetSize(MediaHoldBoxSize);
	}
	else if (bHasDialogueBoxSizeBeforeHold)
	{
		CanvasSlot->SetSize(DialogueBoxSizeBeforeHold);
		bHasDialogueBoxSizeBeforeHold = false;
	}
}

void UStoryDialogueWidget::UpdateMediaSkipHint()
{
	ApplyMediaHoldBoxSize(bHoldingForMedia);

	if (!ContinueHint)
	{
		return;
	}

	if (!bHoldingForMedia)
	{
		// Back to whatever the line itself wants. The hold is over, and "Skip Video" left standing
		// over a line that is waiting for a plain click is an offer that no longer exists.
		ContinueHint->SetText(ContinueHintText);
		ContinueHint->SetVisibility(ESlateVisibility::Collapsed);
		return;
	}

	// Der laufende Cue darf den Hinweis benennen; sonst bleibt es beim Text des Widgets.
	const FText& Hinweis = ActiveMediaCue.SkipHintText.IsEmpty()
		? MediaSkipHintText
		: ActiveMediaCue.SkipHintText;

	ContinueHint->SetText(bMediaSkipArmed ? MediaSkipConfirmText : Hinweis);

	// HitTestInvisible so the hint itself never eats the click it is asking for.
	ContinueHint->SetVisibility(ESlateVisibility::HitTestInvisible);
}

void UStoryDialogueWidget::ReleaseMediaHold(bool bStopClip)
{
	if (!bHoldingForMedia)
	{
		return;
	}

	bHoldingForMedia = false;
	bMediaSkipArmed = false;
	MediaSkipArmRemaining = 0.f;
	PendingMediaFocusTag = FName();

	if (bStopClip)
	{
		if (UStoryMediaSubsystem* Media = UStoryMediaSubsystem::Get(this))
		{
			Media->StopMedia(ActiveMediaCue.FadeOutSeconds);
		}

		// The clip is not coming back, so neither is the cue that owned it.
		ActiveMediaCue = FStoryMediaCue();
	}

	// The faces are the scene again, whether the clip ended or was skipped.
	if (UStoryStageSubsystem* Stage = UStoryStageSubsystem::Get(this))
	{
		Stage->ClearCameraFocusOverride();
	}

	UpdateMediaSkipHint();
}

void UStoryDialogueWidget::StopSceneMedia()
{
	bHoldingForMedia = false;
	bMediaSkipArmed = false;
	MediaSkipArmRemaining = 0.f;
	PendingMediaFocusTag = FName();
	bLineMediaCuePending = false;

	// Every teardown path runs through here, including the ones that broadcast nothing, so this is
	// the one place that can promise the camera is not left pointed at a clip that has stopped.
	if (UStoryStageSubsystem* Stage = UStoryStageSubsystem::Get(this))
	{
		Stage->ClearCameraFocusOverride();
	}

	if (ActiveMediaCue.Action != EStoryMediaAction::Play || !ActiveMediaCue.bStopWhenSceneEnds)
	{
		// A clip the scene was told to leave running keeps going, but it is no longer this scene's
		// to stop - clearing the cue is what stops a second teardown from reaching for it.
		ActiveMediaCue = FStoryMediaCue();
		return;
	}

	const float FadeOut = ActiveMediaCue.FadeOutSeconds;
	ActiveMediaCue = FStoryMediaCue();

	if (UStoryMediaSubsystem* Media = UStoryMediaSubsystem::Get(this))
	{
		Media->StopMedia(FadeOut);
	}
}

void UStoryDialogueWidget::BeginTypingCurrentLine()
{
	RevealedCount = 0;
	RevealAccumulator = 0.f;
	PunctuationDebt = 0.f;

	float ResolvedCPS = 0.f;

	if (Lines.IsValidIndex(CurrentLineIndex))
	{
		const FStoryLineRow& Row = Lines[CurrentLineIndex].Row;
		ResolvedCPS = Row.CharactersPerSecond;

		if (ResolvedCPS <= 0.f)
		{
			FStoryCharacterRow CharacterRow;
			if (LookupCharacter(Row.SpeakerId, CharacterRow))
			{
				ResolvedCPS = CharacterRow.CharactersPerSecond;
			}
		}
	}

	if (ResolvedCPS <= 0.f)
	{
		ResolvedCPS = CharactersPerSecond;
	}

	// A non-positive rate would make the reveal loop spin forever on a single frame.
	SecondsPerCharacter = 1.f / FMath::Max(1.f, ResolvedCPS);

	// Only worth doing when there is no separate label to put the name in.
	if (bPrefixSpeakerNameInLine && !SpeakerNameText && Lines.IsValidIndex(CurrentLineIndex))
	{
		const FName SpeakerId = Lines[CurrentLineIndex].Row.SpeakerId;

		FStoryCharacterRow CharacterRow;
		if (!SpeakerId.IsNone() && LookupCharacter(SpeakerId, CharacterRow) && !CharacterRow.DisplayName.IsEmpty())
		{
			CurrentText = FString::Printf(TEXT("%s: %s"), *CharacterRow.DisplayName.ToString(), *CurrentText);
		}
	}

	// The mouth and the voice-over start with the text rather than with the line, so an LLM row
	// stays silent and still until its reply lands and it comes back through here.
	if (Lines.IsValidIndex(CurrentLineIndex))
	{
		const FStoryLineRow& SpeakingRow = Lines[CurrentLineIndex].Row;

		if (UStoryCharacterSlotWidget* CharacterSlot = GetSlotForSpeaker(SpeakingRow.SpeakerId))
		{
			USoundBase* VoiceOver = SpeakingRow.VoiceOver;
			if (!SpeakingRow.VoiceOverSoft.IsNull())
			{
				if (USoundBase* SoftVoice = SpeakingRow.VoiceOverSoft.LoadSynchronous())
				{
					VoiceOver = SoftVoice;
				}
			}

			CharacterSlot->BeginSpeaking(VoiceOver, SpeakingRow.EmotionValue);
		}
	}

	if (ContinueHint)
	{
		ContinueHint->SetVisibility(ESlateVisibility::Collapsed);
	}

	SetPlaybackState(EStoryPlaybackState::Revealing);
	UpdateDialogueTextDisplay(false);

	if (CurrentText.IsEmpty())
	{
		// A minigame-only or beat row still has to move the scene along.
		OnLineFullyRevealed();
	}
}

void UStoryDialogueWidget::TickReveal(float DeltaSeconds)
{
	const int32 Length = CurrentText.Len();

	if (Length == 0)
	{
		OnLineFullyRevealed();
		return;
	}

	RevealAccumulator += DeltaSeconds;

	UStoryCharacterSlotWidget* SpeakingSlot = GetSlotForSpeaker(GetCurrentSpeakerId());

	int32 Guard = 0;
	while (RevealedCount < Length
		&& RevealAccumulator >= (SecondsPerCharacter + PunctuationDebt)
		&& Guard++ < StoryDialogueWidgetLocal::MaxCharactersPerFrame)
	{
		RevealAccumulator -= (SecondsPerCharacter + PunctuationDebt);

		const TCHAR Revealed = CurrentText[RevealedCount];
		++RevealedCount;

		if (SpeakingSlot)
		{
			SpeakingSlot->OnCharacterRevealed(RevealedCount - 1, CurrentText);
		}

		// Punctuation buys the next character a little extra time, which is what makes a
		// typewriter read like speech rather than a ticker tape.
		if (Revealed == TEXT('.') || Revealed == TEXT('!') || Revealed == TEXT('?'))
		{
			PunctuationDebt = PunctuationPause;
		}
		else if (Revealed == TEXT(',') || Revealed == TEXT(';') || Revealed == TEXT(':'))
		{
			PunctuationDebt = PunctuationPause * 0.5f;
		}
		else
		{
			PunctuationDebt = 0.f;
		}
	}

	UpdateDialogueTextDisplay(false);

	if (RevealedCount >= Length)
	{
		OnLineFullyRevealed();
	}
}

void UStoryDialogueWidget::OnLineFullyRevealed()
{
	UpdateDialogueTextDisplay(true);

	// The mouth has to stop on the same frame the words do, otherwise the portrait keeps
	// chewing through the pause - but the voice-over keeps playing (bStopVoice = false) so it
	// rings out cleanly instead of being chopped the instant the text finishes typing. The next
	// hard stop (line change / scene end / teardown) cuts whatever is still playing.
	if (UStoryCharacterSlotWidget* SpeakingSlot = GetSlotForSpeaker(GetCurrentSpeakerId()))
	{
		SpeakingSlot->EndSpeaking(/*bStopVoice=*/ false);
	}

	const int32 FinishedIndex = CurrentLineIndex;

	OnLineFinished.Broadcast(GetCurrentRowName(), GetCurrentSpeakerId());

	// A listener is allowed to stop or restart the scene from inside that broadcast.
	if (CurrentLineIndex != FinishedIndex || !Lines.IsValidIndex(FinishedIndex)
		|| PlaybackState == EStoryPlaybackState::Finished)
	{
		return;
	}

	const FStoryLineRow Row = Lines[FinishedIndex].Row;

	for (const FStoryChoice& Choice : Row.Choices)
	{
		if (StoryProgression::PassesFlags(Choice.RequiredFlag, Choice.ForbiddenFlag, StoryFlags))
		{
			ShowChoices();
			return;
		}
	}

	if (Row.MinigameClass || Row.Minigame != EStoryMinigameKind::None)
	{
		LaunchMinigame();
		return;
	}

	// A driven widget has nothing left to do but wait. Running the row's own hold countdown here
	// would race the owner's: both would time out at roughly the same moment, ours would report an
	// advance the owner had already decided on, and the line after it would be skipped on this
	// machine only.
	if (bExternallyDriven)
	{
		SetPlaybackState(EStoryPlaybackState::WaitingForInput);

		if (ContinueHint)
		{
			ContinueHint->SetText(ContinueHintText);
			ContinueHint->SetVisibility(ESlateVisibility::HitTestInvisible);
		}

		return;
	}

	// A line waiting out its own clip decides nothing else: bWaitForInput and HoldSeconds are both
	// answers to "when does this line end", and the cue has already given a different one. The state
	// is still Holding, so a click skips past the clip the way it skips past a hold.
	bHoldingForMedia = false;

	// A cue that is still waiting for the player has not opened anything yet, so there is nothing
	// to hold on: the line goes to WaitingForInput below, and the click that leaves it is what
	// fires the clip (see ContinueAfterLine).
	if (!bLineMediaCuePending && BeginMediaHold(Row))
	{
		return;
	}

	if (Row.bWaitForInput)
	{
		SetPlaybackState(EStoryPlaybackState::WaitingForInput);

		if (ContinueHint)
		{
			ContinueHint->SetText(ContinueHintText);
			// HitTestInvisible so the hint itself never eats the click it is asking for.
			ContinueHint->SetVisibility(ESlateVisibility::HitTestInvisible);
		}

		return;
	}

	HoldRemaining = FMath::Max(0.f, Row.HoldSeconds);

	// Give a still-playing voice-over room to finish before this auto-advancing line moves on (or,
	// on the last line, before the scene ends), so the audio is not chopped at the end. Lines that
	// wait for input never reach here - they let the voice ring out until the player advances.
	if (UStoryCharacterSlotWidget* SpeakingSlot = GetSlotForSpeaker(GetCurrentSpeakerId()))
	{
		if (SpeakingSlot->IsVoicePlaying())
		{
			HoldRemaining = FMath::Max(HoldRemaining, VoiceTailSeconds);
		}
	}

	SetPlaybackState(EStoryPlaybackState::Holding);
}

void UStoryDialogueWidget::ContinueAfterLine()
{
	// Advance() never reaches this while driven, but LaunchMinigame's give-up path does, and a
	// widget that quietly walked to the next line there would be reading a different conversation
	// from everybody else. Parking in WaitingForInput matters as much as the request: leaving the
	// state at Revealing would have TickReveal call OnLineFullyRevealed again on the next frame,
	// and the minigame that could not be built would be attempted once per frame forever.
	if (bExternallyDriven)
	{
		SetPlaybackState(EStoryPlaybackState::WaitingForInput);

		if (ContinueHint)
		{
			ContinueHint->SetText(ContinueHintText);
			ContinueHint->SetVisibility(ESlateVisibility::HitTestInvisible);
		}

		OnAdvanceRequested.Broadcast();
		return;
	}

	if (!Lines.IsValidIndex(CurrentLineIndex))
	{
		StopScene();
		return;
	}

	// The single funnel for "this line is done", which is exactly when a cue that waited for the
	// player is due: reached from the click in Advance() and from the Holding countdown alike.
	if (bLineMediaCuePending)
	{
		bLineMediaCuePending = false;

		if (FireDeferredMediaCue())
		{
			// The line is now waiting out the clip rather than ending.
			return;
		}
	}

	const FStoryLineRow Row = Lines[CurrentLineIndex].Row;

	if (Row.bEndScene)
	{
		StopScene();
		return;
	}

	GotoRowOrNext(Row.GotoRow);
}

void UStoryDialogueWidget::GotoRowOrNext(FName GotoRow)
{
	int32 NextIndex = INDEX_NONE;

	if (!GotoRow.IsNone())
	{
		NextIndex = IndexOfRow(GotoRow);

		if (NextIndex == INDEX_NONE)
		{
			// Typo'd or cross-scene jump target. Falling through to the next line keeps the
			// conversation alive instead of dead-ending on a data bug.
			UE_LOG(LogStory, Warning, TEXT("StoryDialogueWidget: GotoRow '%s' is not part of scene '%s'; continuing in order."),
				*GotoRow.ToString(), *SceneId.ToString());
		}
	}

	if (NextIndex == INDEX_NONE)
	{
		NextIndex = NextPlayableIndex(CurrentLineIndex + 1);
	}

	if (NextIndex == INDEX_NONE)
	{
		StopScene();
		return;
	}

	StartLineAtIndex(NextIndex);
}

// ---------------------------------------------------------------------------------------------
// Text display
// ---------------------------------------------------------------------------------------------

void UStoryDialogueWidget::UpdateDialogueTextDisplay(bool bForceFull)
{
	const int32 Count = bForceFull ? CurrentText.Len() : FMath::Clamp(RevealedCount, 0, CurrentText.Len());

	FString Display = CurrentText.Left(Count);
	Display += CaretGlyph();

	if (DialogueText)
	{
		DialogueText->SetText(FText::FromString(Display));
	}

	// Also drive the active speaker's per-slot LineText so a layout can place the line right next
	// to that face. Same string for both, so typewriter and skip-to-full stay in sync.
	if (UStoryCharacterSlotWidget* SpeakingSlot = GetSlotForSpeaker(GetCurrentSpeakerId()))
	{
		SpeakingSlot->SetLineText(FText::FromString(Display));
	}
}

FString UStoryDialogueWidget::CaretGlyph() const
{
	if (CaretStyle == EStoryCaretStyle::None)
	{
		return FString();
	}

	const UWorld* World = GetWorld();
	if (!World)
	{
		return FString();
	}

	const float Phase = FMath::Fmod(World->GetTimeSeconds() * FMath::Max(0.01f, CaretBlinkHz), 1.f);
	if (Phase >= 0.5f)
	{
		return FString();
	}

	switch (CaretStyle)
	{
	case EStoryCaretStyle::Bar:
		return FString(TEXT("|"));

	case EStoryCaretStyle::Block:
		// U+2588 FULL BLOCK, built from the code point so the file's own encoding cannot break it.
		return FString::Chr(static_cast<TCHAR>(0x2588));

	case EStoryCaretStyle::Underscore:
		return FString(TEXT("_"));

	default:
		return FString();
	}
}

// ---------------------------------------------------------------------------------------------
// Choices
// ---------------------------------------------------------------------------------------------

void UStoryDialogueWidget::ShowChoices()
{
	ClearChoices();

	if (!Lines.IsValidIndex(CurrentLineIndex))
	{
		StopScene();
		return;
	}

	const FStoryLineRow Row = Lines[CurrentLineIndex].Row;

	// The same mapping the owner of a shared scene builds, so the visible index a player clicks
	// means the same branch on both machines.
	StoryProgression::CollectVisibleChoices(Row, StoryFlags, VisibleChoiceMap);

	// Every branch is flag-gated out, or there is nowhere to put the buttons. Either way the
	// player still has to be able to get out of the line.
	if (VisibleChoiceMap.Num() == 0 || !ChoicesPanel)
	{
		if (!ChoicesPanel)
		{
			UE_LOG(LogStory, Warning, TEXT("StoryDialogueWidget: no ChoicesPanel, falling back to a plain continue."));
		}

		VisibleChoiceMap.Reset();
		SetPlaybackState(EStoryPlaybackState::WaitingForInput);

		if (ContinueHint)
		{
			ContinueHint->SetText(ContinueHintText);
			ContinueHint->SetVisibility(ESlateVisibility::HitTestInvisible);
		}

		return;
	}

	const TSubclassOf<UStoryChoiceEntryWidget> EntryClass =
		ChoiceEntryClass ? ChoiceEntryClass : TSubclassOf<UStoryChoiceEntryWidget>(UStoryChoiceEntryWidget::StaticClass());

	for (int32 VisibleIndex = 0; VisibleIndex < VisibleChoiceMap.Num(); ++VisibleIndex)
	{
		UStoryChoiceEntryWidget* Entry = CreateWidget<UStoryChoiceEntryWidget>(this, EntryClass);
		if (!Entry)
		{
			UE_LOG(LogStory, Error, TEXT("StoryDialogueWidget: failed to create a choice entry widget."));
			continue;
		}

		// The entry reports the visible index, not the row index, so flag-hidden branches do
		// not shift what the player clicked.
		Entry->SetupChoice(VisibleIndex, Row.Choices[VisibleChoiceMap[VisibleIndex]].Text);
		Entry->OnChoiceClicked.AddDynamic(this, &UStoryDialogueWidget::HandleChoiceClicked);

		if (UPanelSlot* PanelSlot = ChoicesPanel->AddChild(Entry))
		{
			if (UVerticalBoxSlot* BoxSlot = Cast<UVerticalBoxSlot>(PanelSlot))
			{
				BoxSlot->SetSize(FSlateChildSize(ESlateSizeRule::Automatic));
				BoxSlot->SetHorizontalAlignment(HAlign_Fill);
				BoxSlot->SetPadding(FMargin(0.f, 2.f, 0.f, 2.f));
			}
		}

		ChoiceEntries.Add(Entry);
	}

	ChoicesPanel->SetVisibility(ESlateVisibility::Visible);

	if (ContinueHint)
	{
		ContinueHint->SetVisibility(ESlateVisibility::Collapsed);
	}

	SetPlaybackState(EStoryPlaybackState::AwaitingChoice);
	OnChoicesShown(VisibleChoiceMap.Num());
}

void UStoryDialogueWidget::HandleChoiceClicked(int32 ChoiceIndex)
{
	PickChoice(ChoiceIndex);
}

void UStoryDialogueWidget::PickChoice(int32 VisibleChoiceIndex)
{
	if (PlaybackState != EStoryPlaybackState::AwaitingChoice)
	{
		UE_LOG(LogStory, Verbose, TEXT("StoryDialogueWidget: PickChoice ignored, no choice prompt is up."));
		return;
	}

	if (!VisibleChoiceMap.IsValidIndex(VisibleChoiceIndex) || !Lines.IsValidIndex(CurrentLineIndex))
	{
		UE_LOG(LogStory, Warning, TEXT("StoryDialogueWidget: PickChoice(%d) is out of range."), VisibleChoiceIndex);
		return;
	}

	if (bExternallyDriven)
	{
		// Nothing is applied here - not the flag, not the jump, not even tearing the buttons down.
		// The owner picks, and its answer comes back as ShowExternalLine. Leaving the buttons up for
		// the round trip is the honest picture anyway: until the owner has spoken the choice really
		// is still open, and the other player may yet be the one who closes it.
		OnChoiceRequested.Broadcast(VisibleChoiceIndex);
		return;
	}

	const int32 RowChoiceIndex = VisibleChoiceMap[VisibleChoiceIndex];
	const FStoryLineRow Row = Lines[CurrentLineIndex].Row;

	if (!Row.Choices.IsValidIndex(RowChoiceIndex))
	{
		return;
	}

	const FStoryChoice Choice = Row.Choices[RowChoiceIndex];

	if (!Choice.SetFlag.IsNone())
	{
		SetStoryFlag(Choice.SetFlag, true);
	}

	OnChoicePicked.Broadcast(VisibleChoiceIndex, Choice.GotoRow);

	// Tear the buttons down before jumping: this runs from inside a button's own click handler.
	ClearChoices();

	// Same order the session's ServerContinueFrom uses: bEndScene wins over the branch target,
	// or the two machines read different conversations.
	if (Row.bEndScene)
	{
		StopScene();
		return;
	}

	GotoRowOrNext(Choice.GotoRow);
}

void UStoryDialogueWidget::ClearChoices()
{
	for (const TObjectPtr<UStoryChoiceEntryWidget>& Entry : ChoiceEntries)
	{
		if (Entry)
		{
			Entry->OnChoiceClicked.RemoveDynamic(this, &UStoryDialogueWidget::HandleChoiceClicked);
			Entry->RemoveFromParent();
		}
	}

	ChoiceEntries.Reset();
	VisibleChoiceMap.Reset();

	if (ChoicesPanel)
	{
		ChoicesPanel->SetVisibility(ESlateVisibility::Collapsed);
	}
}

// ---------------------------------------------------------------------------------------------
// Minigames
// ---------------------------------------------------------------------------------------------

void UStoryDialogueWidget::LaunchMinigame()
{
	// Nothing should be running here, but an unbalanced BP path that got us back in would
	// otherwise leak the previous widget with its finished delegate still bound.
	ClearMinigame();

	if (!Lines.IsValidIndex(CurrentLineIndex))
	{
		StopScene();
		return;
	}

	const FStoryLineRow Row = Lines[CurrentLineIndex].Row;

	TSubclassOf<UStoryMinigameWidgetBase> MinigameClass = Row.MinigameClass;
	if (!MinigameClass)
	{
		MinigameClass = UStoryDialogueLibrary::ResolveMinigameClass(Row.Minigame);
	}

	if (!MinigameClass || !MinigameHost)
	{
		UE_LOG(LogStory, Warning,
			TEXT("StoryDialogueWidget: cannot launch a minigame on row '%s' (class %s, host %s); continuing the line."),
			*GetCurrentRowName().ToString(),
			MinigameClass ? TEXT("ok") : TEXT("missing"),
			MinigameHost ? TEXT("ok") : TEXT("missing"));

		ContinueAfterLine();
		return;
	}

	UStoryMinigameWidgetBase* Minigame = CreateWidget<UStoryMinigameWidgetBase>(this, MinigameClass);
	if (!Minigame)
	{
		UE_LOG(LogStory, Error, TEXT("StoryDialogueWidget: failed to create minigame widget '%s'."), *MinigameClass->GetName());
		ContinueAfterLine();
		return;
	}

	ActiveMinigame = Minigame;

	// Context, the binding and the state all go in before the game starts, because a
	// trivially-solved game is allowed to finish inside StartMinigame.
	// CurrentText, not Row.Line: the word-order game scrambles the sentence the player actually
	// read, which differs from the authored one whenever the LLM rewrote it or a speaker prefix
	// was folded in.
	Minigame->SetContextText(FText::FromString(CurrentText));
	Minigame->OnMinigameFinished.AddDynamic(this, &UStoryDialogueWidget::FinishMinigame);

	if (ContinueHint)
	{
		ContinueHint->SetVisibility(ESlateVisibility::Collapsed);
	}

	SetPlaybackState(EStoryPlaybackState::Minigame);

	// Started before it is parented. StartMinigame is where the minigame builds its own fallback
	// layout, and AddChild turns the child into Slate on the spot when the host is already live -
	// adding first would freeze an empty root, leaving a game that ticks and scores but draws
	// nothing and whose play-area geometry never becomes usable.
	Minigame->StartMinigame(Row.MinigameConfig);

	// ...and it is allowed to have solved itself in there, in which case FinishMinigame already
	// cleared it and moved the scene on. Parenting the corpse would leave it on screen.
	if (ActiveMinigame != Minigame)
	{
		return;
	}

	if (UPanelSlot* PanelSlot = MinigameHost->AddChild(Minigame))
	{
		if (UOverlaySlot* OverlaySlot = Cast<UOverlaySlot>(PanelSlot))
		{
			OverlaySlot->SetHorizontalAlignment(HAlign_Fill);
			OverlaySlot->SetVerticalAlignment(VAlign_Fill);
		}
	}

	StoryDialogueWidgetLocal::SetHostVisibility(MinigameHost, ESlateVisibility::Visible);

	// StartMinigame asked for focus while the widget had no Slate representation to give it to.
	// Keyboard-driven games (Simon, Word Order) are dead without this.
	Minigame->SetKeyboardFocus();
}

void UStoryDialogueWidget::FinishMinigame(bool bSuccess, float Score)
{
	if (PlaybackState != EStoryPlaybackState::Minigame)
	{
		return;
	}

	EStoryMinigameKind Kind = ActiveMinigame ? ActiveMinigame->GetMinigameKind() : EStoryMinigameKind::None;

	const bool bHasRow = Lines.IsValidIndex(CurrentLineIndex);
	FStoryLineRow Row;
	if (bHasRow)
	{
		Row = Lines[CurrentLineIndex].Row;

		// Custom subclasses report None; the row still knows which slot it filled.
		if (Kind == EStoryMinigameKind::None)
		{
			Kind = Row.Minigame;
		}
	}

	OnMinigameResult.Broadcast(Kind, bSuccess, Score);

	if (bExternallyDriven)
	{
		// The BP feedback above is presentation and stays local; the result itself is a report, not
		// a decision. Clearing the host first so this machine is not left staring at a finished game
		// while the owner works out which row won.
		ClearMinigame();
		SetKeyboardFocus();

		OnMinigameReported.Broadcast(bSuccess, Score);
		return;
	}

	if (bHasRow)
	{
		const FName ResultFlag = bSuccess ? Row.MinigameWinFlag : Row.MinigameLoseFlag;
		if (!ResultFlag.IsNone())
		{
			SetStoryFlag(ResultFlag, true);
		}
	}

	ClearMinigame();

	// The minigame had keyboard focus; the dialogue widget needs it back for key-to-advance.
	SetKeyboardFocus();

	if (!bHasRow)
	{
		StopScene();
		return;
	}

	const FName ResultRow = bSuccess ? Row.MinigameWinRow : Row.MinigameLoseRow;
	if (ResultRow.IsNone())
	{
		// Nothing authored for this result, so the row's own flow decides - the same thing the
		// failure path in LaunchMinigame does. GotoRowOrNext(None) would skip both bEndScene and
		// the row's GotoRow and drop into the next line in Order instead.
		ContinueAfterLine();
		return;
	}

	GotoRowOrNext(ResultRow);
}

void UStoryDialogueWidget::ClearMinigame()
{
	if (ActiveMinigame)
	{
		// Unbind first: this usually runs from inside the minigame's own OnMinigameFinished
		// broadcast, and AbortMinigame must not be able to loop back into FinishMinigame.
		ActiveMinigame->OnMinigameFinished.RemoveDynamic(this, &UStoryDialogueWidget::FinishMinigame);
		ActiveMinigame->AbortMinigame();
		ActiveMinigame->RemoveFromParent();
		ActiveMinigame = nullptr;
	}

	StoryDialogueWidgetLocal::SetHostVisibility(MinigameHost, ESlateVisibility::Collapsed);
}

// ---------------------------------------------------------------------------------------------
// External control
// ---------------------------------------------------------------------------------------------

void UStoryDialogueWidget::SetExternallyDriven(bool bDriven)
{
	if (bExternallyDriven == bDriven)
	{
		return;
	}

	bExternallyDriven = bDriven;

	if (!bDriven)
	{
		return;
	}

	// Every form of local pacing stops here. A hold countdown left running would keep ticking
	// towards a decision this widget is no longer allowed to make.
	HoldRemaining = 0.f;

	if (PlaybackState == EStoryPlaybackState::Holding)
	{
		// Nothing would ever move it out of Holding again - NativeTick skips the countdown while
		// driven - so park it where a click still reaches the owner.
		SetPlaybackState(EStoryPlaybackState::WaitingForInput);
	}
}

void UStoryDialogueWidget::ShowExternalLine(FName RowName, bool bAlreadyRevealed)
{
	const int32 Index = StoryProgression::IndexOfRow(Lines, RowName);
	if (Index == INDEX_NONE)
	{
		// The owner is walking a scene this widget does not have, which normally means the two
		// machines resolved different dialogue tables. Nothing sensible left to show.
		UE_LOG(LogStory, Warning,
			TEXT("StoryDialogueWidget: externally driven row '%s' is not part of scene '%s'; ignoring it."),
			*RowName.ToString(), *SceneId.ToString());
		return;
	}

	// The previous line's prompt has to go, and nothing else does it in driven mode: PickChoice
	// only reports, so its buttons are still up, and a minigame somebody else finished is still
	// hosted here.
	ClearChoices();
	ClearMinigame();

	// StartLineAtIndex applies the row's SetFlag into the local set on the way in. Harmless
	// duplication rather than a second opinion: the owner sets the same flag on its own set and
	// pushes the result through SetStoryFlags, so the local copy is at worst a moment early.
	StartLineAtIndex(Index);

	if (bAlreadyRevealed)
	{
		// A client that arrived mid-line would otherwise type out text the others finished reading
		// a minute ago. RevealAll no-ops unless the typewriter is actually running.
		RevealAll();
	}
}

void UStoryDialogueWidget::ApplyExternalReveal()
{
	// Self-guarding: RevealAll returns immediately unless the state really is Revealing, which is
	// what makes a repeated state push (same line, revealed flag already applied) free.
	RevealAll();
}

void UStoryDialogueWidget::FinishExternalScene()
{
	// The same teardown StopScene does, minus the pretence that this widget decided anything.
	SilenceAllSlots();
	ClearChoices();
	ClearMinigame();
	ReleaseWorldAvatars();

	SetPlaybackState(EStoryPlaybackState::Finished);

	OnSceneFinished.Broadcast(SceneId);
}

void UStoryDialogueWidget::SetStoryFlags(const TArray<FName>& Flags)
{
	// Replaced rather than merged, and deliberately not mirrored into the director: in a shared
	// scene the owner's set is the whole truth. A flag this machine kept from somewhere else would
	// gate a line the other players are watching.
	StoryFlags.Empty(Flags.Num());

	for (const FName& Flag : Flags)
	{
		if (!Flag.IsNone())
		{
			StoryFlags.Add(Flag);
		}
	}
}

// ---------------------------------------------------------------------------------------------
// Flags
// ---------------------------------------------------------------------------------------------

void UStoryDialogueWidget::SetStoryFlag(FName Flag, bool bSet)
{
	if (Flag.IsNone())
	{
		return;
	}

	if (bSet)
	{
		StoryFlags.Add(Flag);
	}
	else
	{
		StoryFlags.Remove(Flag);
	}

	// Mirrored so a branch taken here is still visible to the next scene.
	if (UStoryDirectorSubsystem* Director = UStoryDirectorSubsystem::Get(this))
	{
		Director->SetStoryFlag(Flag, bSet);
	}
}

bool UStoryDialogueWidget::HasStoryFlag(FName Flag) const
{
	if (Flag.IsNone())
	{
		return false;
	}

	if (StoryFlags.Contains(Flag))
	{
		return true;
	}

	// The director can be ahead of us when something outside the widget set a flag mid-scene.
	if (const UStoryDirectorSubsystem* Director = UStoryDirectorSubsystem::Get(this))
	{
		return Director->HasStoryFlag(Flag);
	}

	return false;
}

// ---------------------------------------------------------------------------------------------
// LLM
// ---------------------------------------------------------------------------------------------

void UStoryDialogueWidget::RequestGeneratedLine(int32 LineIndex)
{
	if (!Lines.IsValidIndex(LineIndex))
	{
		return;
	}

	const FName RowName = Lines[LineIndex].RowName;
	const FStoryLineRow Row = Lines[LineIndex].Row;

	const UStoryModuleSettings* Settings = UStoryModuleSettings::Get();
	const bool bUseCache = Settings ? Settings->bCacheGeneratedLines : true;

	if (bUseCache)
	{
		if (const FString* Cached = GeneratedTextCache.Find(RowName))
		{
			ApplyGeneratedLine(LineIndex, GenerationToken, *Cached);
			return;
		}
	}

	UStoryLLMService* LLM = UStoryLLMService::Get(this);
	if (!LLM)
	{
		// Should not happen - StartLineAtIndex checked - but a missing service must never
		// leave the widget parked in GeneratingText forever.
		CurrentText = Row.Line.ToString();
		BeginTypingCurrentLine();
		return;
	}

	FStoryLLMLineContext Context;

	FStoryCharacterRow SpeakerRow;
	if (LookupCharacter(Row.SpeakerId, SpeakerRow))
	{
		Context.SpeakerPersona = SpeakerRow.Persona;
	}
	Context.SpeakerName = StoryDialogueWidgetLocal::ResolveSpeakerLabel(Row.SpeakerId, SpeakerRow);

	// Who is in the room matters as much as who is talking - and "in the room" is meant literally
	// here, so the avatars standing in the level count exactly as much as the on-screen portraits.
	// Leaving them out would quietly write half the cast out of every generated line.
	auto AddParticipant = [&Context, &Row](const UStoryCharacterSlotWidget* CharacterSlot)
	{
		if (!CharacterSlot)
		{
			return;
		}

		const FName OtherId = CharacterSlot->GetSpeakerId();
		if (OtherId.IsNone() || OtherId == Row.SpeakerId)
		{
			return;
		}

		const FStoryCharacterRow& OtherRow = CharacterSlot->GetCharacterRow();
		Context.OtherParticipants.AddUnique(FString::Printf(TEXT("%s: %s"),
			*StoryDialogueWidgetLocal::ResolveSpeakerLabel(OtherId, OtherRow), *OtherRow.Persona));
	};

	for (const TObjectPtr<UStoryCharacterSlotWidget>& CharacterSlot : CharacterSlots)
	{
		AddParticipant(CharacterSlot);
	}

	for (const TPair<FName, TWeakObjectPtr<AStoryAvatarActor>>& Pair : WorldAvatars)
	{
		if (const AStoryAvatarActor* Avatar = Pair.Value.Get())
		{
			AddParticipant(Avatar->GetSlotWidget());
		}
	}

	Context.AuthoredLine = Row.Line.ToString();
	Context.Instruction = Row.LLMInstruction;
	Context.Emotion = Row.Emotion.IsNone() ? FString() : Row.Emotion.ToString();
	Context.SceneId = SceneId.IsNone() ? FString() : SceneId.ToString();

	int32 HistoryLines = 8;
	if (Settings)
	{
		HistoryLines = FMath::Clamp(Settings->HistoryLines, 0, 40);
	}

	const int32 FirstHistoryIndex = FMath::Max(0, LineIndex - HistoryLines);
	for (int32 Index = FirstHistoryIndex; Index < LineIndex; ++Index)
	{
		const FStoryResolvedLine& Previous = Lines[Index];

		FStoryCharacterRow PreviousSpeaker;
		LookupCharacter(Previous.Row.SpeakerId, PreviousSpeaker);

		// A row that was itself generated has to go into the history as what the player saw,
		// not as the authored placeholder it replaced.
		const FString* Generated = GeneratedTextCache.Find(Previous.RowName);
		const FString Text = Generated ? *Generated : Previous.Row.Line.ToString();

		if (!Text.IsEmpty())
		{
			Context.History.Add(FStoryLLMTurn(
				StoryDialogueWidgetLocal::ResolveSpeakerLabel(Previous.Row.SpeakerId, PreviousSpeaker), Text));
		}
	}

	Context.Flags.Reserve(StoryFlags.Num());
	for (const FName& Flag : StoryFlags)
	{
		Context.Flags.Add(Flag.ToString());
	}

	// Captured by value: by the time the reply lands the widget may be on a different scene,
	// and the token is the only way to tell.
	const int32 Token = GenerationToken;

	LLM->GenerateLine(Context, FOnStoryLineGenerated::CreateWeakLambda(this,
		[this, Token, LineIndex](bool /*bSuccess*/, const FString& Text)
		{
			ApplyGeneratedLine(LineIndex, Token, Text);
		}));
}

void UStoryDialogueWidget::ApplyGeneratedLine(int32 LineIndex, int32 Token, const FString& GeneratedText)
{
	// The scene moved on while the request was in flight.
	if (Token != GenerationToken || CurrentLineIndex != LineIndex || !Lines.IsValidIndex(LineIndex))
	{
		return;
	}

	FString Text = GeneratedText;
	if (Text.IsEmpty())
	{
		Text = Lines[LineIndex].Row.Line.ToString();
	}

	const UStoryModuleSettings* Settings = UStoryModuleSettings::Get();
	if (!Settings || Settings->bCacheGeneratedLines)
	{
		GeneratedTextCache.Add(Lines[LineIndex].RowName, Text);
	}

	CurrentText = Text;
	BeginTypingCurrentLine();
}

// ---------------------------------------------------------------------------------------------
// State
// ---------------------------------------------------------------------------------------------

void UStoryDialogueWidget::SetPlaybackState(EStoryPlaybackState NewState)
{
	if (PlaybackState == NewState)
	{
		return;
	}

	PlaybackState = NewState;

	// A minigame or a choice prompt owns the cursor: the player is aiming at a target or reaching
	// for a button, and a camera that swung with every mouse move would be fighting them for it.
	if (UStoryStageSubsystem* Stage = UStoryStageSubsystem::Get(this))
	{
		const bool bMouseBelongsToTheScene =
			NewState == EStoryPlaybackState::Minigame ||
			NewState == EStoryPlaybackState::AwaitingChoice;

		Stage->SetCameraMouseSuppressed(bMouseBelongsToTheScene);
	}

	OnPlaybackStateChanged(NewState);
}
