// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#include "Minigames/StoryMinigameWidgetBase.h"

#include "Blueprint/WidgetTree.h"
#include "Components/Border.h"
#include "Components/CanvasPanel.h"
#include "Components/CanvasPanelSlot.h"
#include "Components/Image.h"
#include "Components/ProgressBar.h"
#include "Components/SizeBox.h"
#include "Components/SlateWrapperTypes.h"
#include "Components/TextBlock.h"
#include "Components/TextWidgetTypes.h"
#include "Components/VerticalBox.h"
#include "Components/VerticalBoxSlot.h"
#include "Components/Widget.h"
#include "Fonts/SlateFontInfo.h"
#include "Framework/Application/SlateApplication.h"
#include "Layout/Margin.h"
#include "Styling/SlateBrush.h"
#include "Styling/SlateColor.h"
#include "Types/SlateEnums.h"

#include "StoryLog.h"

#define LOCTEXT_NAMESPACE "StoryMinigame"

namespace StoryMinigameLayout
{
	/** Used when the canvas has never been painted, so a game can still lay itself out. */
	static const FVector2D FallbackPlayAreaSize(900.f, 340.f);

	/** Below this the cached geometry is either stale or the widget is collapsed. */
	static constexpr float MinUsableAxis = 4.f;
}

namespace StoryMinigameSafety
{
	/**
	 * Hard ceiling for a config with no duration. The timeout is the only exit every game shares,
	 * so an untimed run that cannot be won any more (a field that never built, a sequence that
	 * never filled) would otherwise park the dialogue in its minigame state forever.
	 */
	static constexpr float UntimedWatchdogSeconds = 120.f;
}

bool UStoryMinigameWidgetBase::Initialize()
{
	const bool bFirstInit = Super::Initialize();

	// Before anything can take the Slate tree - see the header. A canvas built after
	// RebuildWidget() has already substituted an SSpacer keeps zero cached geometry forever, and
	// every hit test in every built-in game is computed against that geometry.
	BuildFallbackLayout();

	return bFirstInit;
}

void UStoryMinigameWidgetBase::NativeConstruct()
{
	Super::NativeConstruct();

	// Several games read keys, and the timing games want clicks anywhere in the panel - both
	// need the user widget itself to be hit-testable and focusable.
	SetIsFocusable(true);
	SetVisibility(ESlateVisibility::Visible);
}

void UStoryMinigameWidgetBase::NativeDestruct()
{
	// The scene can be torn down mid-run (level change, dialogue cancelled). Abort silently so
	// no listener gets a result for a game the player never finished.
	AbortMinigame();

	Super::NativeDestruct();
}

void UStoryMinigameWidgetBase::NativeTick(const FGeometry& MyGeometry, float InDeltaTime)
{
	Super::NativeTick(MyGeometry, InDeltaTime);

	// bResultReported is checked as well as bRunning: FinishMinigame() can be called from inside
	// NativeTickMinigame(), and the widget usually survives until the end of the frame.
	if (!bRunning || bResultReported)
	{
		return;
	}

	ElapsedTime += InDeltaTime;

	if (Config.DurationSeconds > 0.f)
	{
		TimeRemaining -= InDeltaTime;
		if (TimeRemaining <= 0.f)
		{
			TimeRemaining = 0.f;
			HandleTimeout();
			return;
		}
	}
	else if (ElapsedTime >= StoryMinigameSafety::UntimedWatchdogSeconds)
	{
		// Untimed runs still have to end: the contract promises exactly one result, and the
		// dialogue widget ignores input until it arrives. Route through the same timeout the
		// subclasses already expect instead of inventing a second exit.
		UE_LOG(LogStory, Warning, TEXT("%s: untimed minigame passed the %.0fs watchdog; resolving it as a timeout."),
			*GetName(), StoryMinigameSafety::UntimedWatchdogSeconds);

		HandleTimeout();
		return;
	}

	NativeTickMinigame(InDeltaTime);
	UpdatePromptAndTimer();
}

void UStoryMinigameWidgetBase::StartMinigame(const FStoryMinigameConfig& InConfig)
{
	// Restart case: the subclass is still holding pointers to widgets ClearPlayArea() is about
	// to detach, so let it drop them first.
	if (bRunning)
	{
		bRunning = false;
		NativeStopMinigame();
	}

	// UUserWidget builds its Slate representation from WidgetTree->RootWidget *before*
	// NativeConstruct runs, so a caller that starts the game before adding the widget to its
	// host still gets a visible fallback layout. Cheap no-op once the tree exists.
	BuildFallbackLayout();

	Config = InConfig;

	// A zero seed means "different every time"; anything else makes the run reproducible.
	Rand = FRandomStream(InConfig.RandomSeed != 0 ? InConfig.RandomSeed : FMath::Rand());

	RoundsCleared = 0;
	Mistakes = 0;
	ElapsedTime = 0.f;
	bResultReported = false;
	TimeRemaining = Config.DurationSeconds;

	ClearPlayArea();

	// Every built-in game builds its field out of AddMarker/AddLabel, so without the canvas there
	// is nothing to play and nothing the player could do to finish the run. Report the loss now
	// rather than leaving the listener waiting on a result that can never come.
	if (!PlayArea && GetMinigameKind() != EStoryMinigameKind::None)
	{
		UE_LOG(LogStory, Error, TEXT("%s: no PlayArea canvas to build the field in; reporting the run as lost."), *GetName());
		FinishMinigame(false, 0.f);
		return;
	}

	bRunning = true;

	UpdatePromptAndTimer();
	NativeStartMinigame();

	// A subclass is allowed to decide inside NativeStartMinigame that the run is unplayable - Simon
	// does exactly that when it cannot fit two pads. By then FinishMinigame has already broadcast,
	// which takes the dialogue widget through ClearMinigame and RemoveFromParent, so firing the
	// start hook now would run a BP intro on an orphan and invert the documented start/finish order.
	if (bResultReported)
	{
		return;
	}

	OnMinigameStartedBP();

	// Keyboard-driven games (Simon, Word Order) are dead without this.
	SetKeyboardFocus();
}

void UStoryMinigameWidgetBase::AbortMinigame()
{
	if (!bRunning)
	{
		return;
	}

	// Latch the result flag even though nothing is reported: a queued tick must not be able to
	// turn an abort into a win.
	bResultReported = true;
	bRunning = false;

	NativeStopMinigame();
	ClearPlayArea();
}

void UStoryMinigameWidgetBase::FinishMinigame(bool bSuccess, float Score)
{
	if (bResultReported)
	{
		return;
	}

	bResultReported = true;
	bRunning = false;

	NativeStopMinigame();
	ClearPlayArea();

	OnMinigameFinishedBP(bSuccess, Score);

	// Broadcast last. The usual listener is the dialogue widget, which removes this widget from
	// its host as a direct result - everything above has to have run by then.
	OnMinigameFinished.Broadcast(bSuccess, Score);
}

float UStoryMinigameWidgetBase::GetProgress() const
{
	const float Total = static_cast<float>(FMath::Max(1, Config.Rounds));
	return FMath::Clamp(static_cast<float>(RoundsCleared) / Total, 0.f, 1.f);
}

void UStoryMinigameWidgetBase::HandleTimeout()
{
	const bool bWin = !Config.bFailOnTimeout && RoundsCleared >= Config.Rounds;
	FinishMinigame(bWin, GetProgress());
}

bool UStoryMinigameWidgetBase::GetPlayAreaMousePosition(FVector2D& OutPosition) const
{
	if (!PlayArea)
	{
		return false;
	}

	// No Slate application in a dedicated-server or commandlet context.
	if (!FSlateApplication::IsInitialized())
	{
		return false;
	}

	const FGeometry& Geometry = PlayArea->GetCachedGeometry();
	const FVector2D LocalSize = Geometry.GetLocalSize();

	// Cached geometry is all zeroes until the first paint, which would map every cursor
	// position onto the same point. Callers treat "false" as "wait one more frame".
	if (LocalSize.X < StoryMinigameLayout::MinUsableAxis || LocalSize.Y < StoryMinigameLayout::MinUsableAxis)
	{
		return false;
	}

	OutPosition = Geometry.AbsoluteToLocal(FSlateApplication::Get().GetCursorPos());
	return true;
}

FVector2D UStoryMinigameWidgetBase::GetPlayAreaSize() const
{
	if (PlayArea)
	{
		const FVector2D LocalSize = PlayArea->GetCachedGeometry().GetLocalSize();
		if (LocalSize.X >= StoryMinigameLayout::MinUsableAxis && LocalSize.Y >= StoryMinigameLayout::MinUsableAxis)
		{
			return LocalSize;
		}
	}

	return StoryMinigameLayout::FallbackPlayAreaSize;
}

UImage* UStoryMinigameWidgetBase::AddMarker(FName MarkerName, const FVector2D& Size, const FLinearColor& Color, int32 ZOrder)
{
	if (!PlayArea || !WidgetTree)
	{
		UE_LOG(LogStory, Warning, TEXT("AddMarker(%s): minigame %s has no PlayArea canvas - bind one in the BP or let the fallback layout build it."),
			*MarkerName.ToString(), *GetName());
		return nullptr;
	}

	UImage* Marker = WidgetTree->ConstructWidget<UImage>(UImage::StaticClass(), MarkerName);
	if (!Marker)
	{
		return nullptr;
	}

	// A default UImage brush has no resource and draws nothing, so the marker gets an explicit
	// rounded-box brush. HalfHeightRadius turns a square into a circle and a bar into a pill,
	// which is what every built-in game wants.
	FSlateBrush Brush;
	Brush.DrawAs = ESlateBrushDrawType::RoundedBox;
	Brush.OutlineSettings.RoundingType = ESlateBrushRoundingType::HalfHeightRadius;
	Brush.OutlineSettings.CornerRadii = FVector4(4.f, 4.f, 4.f, 4.f);
	Brush.TintColor = FSlateColor(Color);
	Brush.ImageSize = FVector2D(32.f, 32.f);
	Marker->SetBrush(Brush);

	// Markers are decoration. Leaving them hit-testable would swallow the clicks the timing and
	// memory games listen for on the user widget itself.
	Marker->SetVisibility(ESlateVisibility::HitTestInvisible);

	if (UCanvasPanelSlot* CanvasSlot = PlayArea->AddChildToCanvas(Marker))
	{
		CanvasSlot->SetAlignment(FVector2D(0.5f, 0.5f));
		CanvasSlot->SetAutoSize(false);
		CanvasSlot->SetSize(Size);
		CanvasSlot->SetZOrder(ZOrder);
	}

	SpawnedElements.Add(Marker);
	return Marker;
}

UTextBlock* UStoryMinigameWidgetBase::AddLabel(FName LabelName, const FText& Text, const FLinearColor& Color, int32 FontSize, int32 ZOrder)
{
	if (!PlayArea || !WidgetTree)
	{
		UE_LOG(LogStory, Warning, TEXT("AddLabel(%s): minigame %s has no PlayArea canvas."), *LabelName.ToString(), *GetName());
		return nullptr;
	}

	UTextBlock* Label = WidgetTree->ConstructWidget<UTextBlock>(UTextBlock::StaticClass(), LabelName);
	if (!Label)
	{
		return nullptr;
	}

	Label->SetText(Text);
	Label->SetColorAndOpacity(FSlateColor(Color));
	Label->SetJustification(ETextJustify::Center);
	Label->SetVisibility(ESlateVisibility::HitTestInvisible);

	// Keep the constructed default font (Roboto) and only override its size.
	FSlateFontInfo Font = Label->GetFont();
	Font.Size = static_cast<float>(FontSize);
	Label->SetFont(Font);

	if (UCanvasPanelSlot* CanvasSlot = PlayArea->AddChildToCanvas(Label))
	{
		CanvasSlot->SetAlignment(FVector2D(0.5f, 0.5f));
		CanvasSlot->SetAutoSize(true);
		CanvasSlot->SetZOrder(ZOrder);
	}

	SpawnedElements.Add(Label);
	return Label;
}

void UStoryMinigameWidgetBase::SetCanvasPosition(UWidget* Widget, const FVector2D& Position)
{
	if (!Widget)
	{
		return;
	}

	if (UCanvasPanelSlot* CanvasSlot = Cast<UCanvasPanelSlot>(Widget->Slot))
	{
		CanvasSlot->SetPosition(Position);
	}
}

void UStoryMinigameWidgetBase::SetCanvasSize(UWidget* Widget, const FVector2D& Size)
{
	if (!Widget)
	{
		return;
	}

	if (UCanvasPanelSlot* CanvasSlot = Cast<UCanvasPanelSlot>(Widget->Slot))
	{
		CanvasSlot->SetSize(Size);
	}
}

void UStoryMinigameWidgetBase::SetMarkerColor(UImage* Marker, const FLinearColor& Color)
{
	if (!Marker)
	{
		return;
	}

	// Tint only - rebuilding the whole brush every frame would throw away the rounding setup
	// and re-invalidate the layout instead of just the paint.
	Marker->SetBrushTintColor(FSlateColor(Color));
}

void UStoryMinigameWidgetBase::ClearPlayArea()
{
	for (const TObjectPtr<UWidget>& Element : SpawnedElements)
	{
		if (Element)
		{
			Element->RemoveFromParent();
		}
	}

	SpawnedElements.Empty();
}

void UStoryMinigameWidgetBase::ScoreRound(bool bCleared)
{
	if (bCleared)
	{
		++RoundsCleared;
	}
	else
	{
		++Mistakes;
	}

	OnRoundResolved(bCleared, RoundsCleared, Mistakes);
}

float UStoryMinigameWidgetBase::ByDifficulty(float EasyValue, float HardValue) const
{
	return FMath::Lerp(EasyValue, HardValue, FMath::Clamp(Config.Difficulty, 0.f, 1.f));
}

float UStoryMinigameWidgetBase::Blink(float Hz) const
{
	return 0.5f + 0.5f * FMath::Sin(ElapsedTime * Hz * 2.f * UE_PI);
}

void UStoryMinigameWidgetBase::BuildFallbackLayout()
{
	// The CDO has no widget tree, and a BP subclass that authored its own designer hierarchy
	// owns the layout - never fight it.
	if (!WidgetTree || WidgetTree->RootWidget)
	{
		return;
	}

	UBorder* Backdrop = WidgetTree->ConstructWidget<UBorder>(UBorder::StaticClass(), TEXT("MinigameBorder"));
	if (!Backdrop)
	{
		UE_LOG(LogStory, Warning, TEXT("%s: could not construct the fallback minigame border."), *GetName());
		return;
	}

	Backdrop->SetBrushColor(FLinearColor(0.f, 0.f, 0.f, 0.5f));
	Backdrop->SetPadding(FMargin(18.f, 14.f));

	// SelfHitTestInvisible so clicks fall through to the user widget, which is what the games
	// that want a click anywhere listen on.
	Backdrop->SetVisibility(ESlateVisibility::SelfHitTestInvisible);
	WidgetTree->RootWidget = Backdrop;

	if (!MinigameBorder)
	{
		MinigameBorder = Backdrop;
	}

	UVerticalBox* Column = WidgetTree->ConstructWidget<UVerticalBox>(UVerticalBox::StaticClass(), TEXT("MinigameColumn"));
	if (!Column)
	{
		return;
	}
	Backdrop->SetContent(Column);

	if (!PromptText)
	{
		UTextBlock* Prompt = WidgetTree->ConstructWidget<UTextBlock>(UTextBlock::StaticClass(), TEXT("PromptText"));
		if (Prompt)
		{
			Prompt->SetJustification(ETextJustify::Center);
			Prompt->SetAutoWrapText(true);
			Prompt->SetVisibility(ESlateVisibility::HitTestInvisible);

			if (UVerticalBoxSlot* PromptSlot = Column->AddChildToVerticalBox(Prompt))
			{
				PromptSlot->SetPadding(FMargin(0.f, 0.f, 0.f, 8.f));
				PromptSlot->SetHorizontalAlignment(HAlign_Fill);
				PromptSlot->SetSize(FSlateChildSize(ESlateSizeRule::Automatic));
			}

			PromptText = Prompt;
		}
	}

	if (!TimerBar)
	{
		USizeBox* TimerBox = WidgetTree->ConstructWidget<USizeBox>(USizeBox::StaticClass(), TEXT("TimerBox"));
		UProgressBar* Bar = WidgetTree->ConstructWidget<UProgressBar>(UProgressBar::StaticClass(), TEXT("TimerBar"));
		if (TimerBox && Bar)
		{
			TimerBox->SetHeightOverride(8.f);
			TimerBox->SetVisibility(ESlateVisibility::SelfHitTestInvisible);
			Bar->SetVisibility(ESlateVisibility::HitTestInvisible);
			Bar->SetPercent(1.f);
			TimerBox->SetContent(Bar);

			if (UVerticalBoxSlot* TimerSlot = Column->AddChildToVerticalBox(TimerBox))
			{
				TimerSlot->SetPadding(FMargin(0.f, 0.f, 0.f, 10.f));
				TimerSlot->SetHorizontalAlignment(HAlign_Fill);
				TimerSlot->SetSize(FSlateChildSize(ESlateSizeRule::Automatic));
			}

			TimerBar = Bar;
		}
	}

	if (!PlayArea)
	{
		USizeBox* FieldBox = WidgetTree->ConstructWidget<USizeBox>(USizeBox::StaticClass(), TEXT("PlayAreaBox"));
		UCanvasPanel* Canvas = WidgetTree->ConstructWidget<UCanvasPanel>(UCanvasPanel::StaticClass(), TEXT("PlayArea"));
		if (FieldBox && Canvas)
		{
			// The games place everything in local pixels, so the field needs a real height even
			// when the surrounding layout would happily collapse it to its (empty) desired size.
			FieldBox->SetMinDesiredHeight(340.f);
			FieldBox->SetVisibility(ESlateVisibility::SelfHitTestInvisible);
			FieldBox->SetContent(Canvas);

			if (UVerticalBoxSlot* FieldSlot = Column->AddChildToVerticalBox(FieldBox))
			{
				FieldSlot->SetHorizontalAlignment(HAlign_Fill);
				FieldSlot->SetVerticalAlignment(VAlign_Fill);
				FieldSlot->SetSize(FSlateChildSize(ESlateSizeRule::Fill));
			}

			PlayArea = Canvas;
		}
	}
}

void UStoryMinigameWidgetBase::UpdatePromptAndTimer()
{
	if (PromptText)
	{
		const FText Base = Config.Prompt.IsEmpty() ? GetDefaultPrompt() : Config.Prompt;
		PromptText->SetText(FText::Format(
			LOCTEXT("MinigamePromptWithRounds", "{0} ({1}/{2})"),
			Base,
			FMath::Min(RoundsCleared, FMath::Max(1, Config.Rounds)),
			FMath::Max(1, Config.Rounds)));
	}

	if (TimerBar)
	{
		if (Config.DurationSeconds > 0.f)
		{
			TimerBar->SetVisibility(ESlateVisibility::HitTestInvisible);
			TimerBar->SetPercent(FMath::Clamp(TimeRemaining / Config.DurationSeconds, 0.f, 1.f));
		}
		else
		{
			// Untimed run - an always-full bar would just read as a bug.
			TimerBar->SetVisibility(ESlateVisibility::Collapsed);
		}
	}
}

#undef LOCTEXT_NAMESPACE
