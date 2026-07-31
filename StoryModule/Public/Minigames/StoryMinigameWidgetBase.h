// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Blueprint/UserWidget.h"
#include "Data/StoryTypes.h"
#include "StoryMinigameWidgetBase.generated.h"

class UCanvasPanel;
class UImage;
class UTextBlock;
class UProgressBar;
class UBorder;

DECLARE_DYNAMIC_MULTICAST_DELEGATE_TwoParams(FOnStoryMinigameFinished, bool, bSuccess, float, Score);

/**
 * Base for the little interludes that break up a conversation.
 *
 * Contract with the dialogue widget:
 *   1. widget is created and added to MinigameHost
 *   2. SetContextText() gives it the line that spawned it (some games use the words)
 *   3. StartMinigame(Config) runs it
 *   4. exactly one OnMinigameFinished(bSuccess, Score) fires, ever
 *   5. the dialogue widget removes the widget
 *
 * Subclasses override the Native* hooks and never touch the delegate directly - call
 * FinishMinigame(), which enforces the "fires once" part.
 *
 * All built-in minigames draw into a UCanvasPanel and build their own widgets, so they work
 * with no asset setup at all. Bind these in a BP subclass to restyle:
 *   UCanvasPanel PlayArea
 *   UTextBlock   PromptText
 *   UProgressBar TimerBar
 *   UBorder      MinigameBorder
 */
UCLASS(Abstract, BlueprintType, Blueprintable)
class STORYMODULE_API UStoryMinigameWidgetBase : public UUserWidget
{
	GENERATED_BODY()

public:
	/**
	 * The play field has to exist before anything takes the Slate tree.
	 * UUserWidget::RebuildWidget() snapshots WidgetTree->RootWidget once and substitutes an
	 * SSpacer when it is still null, and it runs before NativeConstruct - a canvas built there
	 * would keep zero cached geometry forever, which is exactly what every hit test needs.
	 */
	virtual bool Initialize() override;

	virtual void NativeConstruct() override;
	virtual void NativeDestruct() override;
	virtual void NativeTick(const FGeometry& MyGeometry, float InDeltaTime) override;

	/** Run it. Calling this twice without a finish in between restarts the game. */
	UFUNCTION(BlueprintCallable, Category = "Story|Minigame")
	void StartMinigame(const FStoryMinigameConfig& InConfig);

	/** Abort without a result. No delegate fires - used when the scene is torn down. */
	UFUNCTION(BlueprintCallable, Category = "Story|Minigame")
	void AbortMinigame();

	/** Report the result. Only the first call per run does anything. */
	UFUNCTION(BlueprintCallable, Category = "Story|Minigame")
	void FinishMinigame(bool bSuccess, float Score);

	/** The line that spawned this game. WordOrder scrambles it; others may show it. */
	UFUNCTION(BlueprintCallable, Category = "Story|Minigame")
	void SetContextText(const FText& InContextText) { ContextText = InContextText; }

	UPROPERTY(BlueprintAssignable, Category = "Story|Minigame")
	FOnStoryMinigameFinished OnMinigameFinished;

	UFUNCTION(BlueprintPure, Category = "Story|Minigame")
	bool IsRunning() const { return bRunning; }

	UFUNCTION(BlueprintPure, Category = "Story|Minigame")
	float GetTimeRemaining() const { return TimeRemaining; }

	/** 0..1 across Config.Rounds. */
	UFUNCTION(BlueprintPure, Category = "Story|Minigame")
	float GetProgress() const;

	UFUNCTION(BlueprintPure, Category = "Story|Minigame")
	int32 GetRoundsCleared() const { return RoundsCleared; }

	UFUNCTION(BlueprintPure, Category = "Story|Minigame")
	int32 GetMistakes() const { return Mistakes; }

	/** Which built-in kind this is. Custom subclasses report None. */
	UFUNCTION(BlueprintPure, Category = "Story|Minigame")
	virtual EStoryMinigameKind GetMinigameKind() const { return EStoryMinigameKind::None; }

	UFUNCTION(BlueprintPure, Category = "Story|Minigame")
	const FStoryMinigameConfig& GetConfig() const { return Config; }

	// -- BP hooks ----------------------------------------------------------------------------

	UFUNCTION(BlueprintImplementableEvent, Category = "Story|Minigame")
	void OnMinigameStartedBP();

	UFUNCTION(BlueprintImplementableEvent, Category = "Story|Minigame")
	void OnMinigameFinishedBP(bool bSuccess, float Score);

	/** Fired when a round is cleared or a mistake is made, for BP feedback. */
	UFUNCTION(BlueprintImplementableEvent, Category = "Story|Minigame")
	void OnRoundResolved(bool bCleared, int32 RoundsClearedNow, int32 MistakesNow);

protected:
	UPROPERTY(meta = (BindWidgetOptional))
	TObjectPtr<UBorder> MinigameBorder;

	/** Everything the built-in games draw lives in here, positioned in local pixels. */
	UPROPERTY(meta = (BindWidgetOptional))
	TObjectPtr<UCanvasPanel> PlayArea;

	UPROPERTY(meta = (BindWidgetOptional))
	TObjectPtr<UTextBlock> PromptText;

	UPROPERTY(meta = (BindWidgetOptional))
	TObjectPtr<UProgressBar> TimerBar;

	UPROPERTY(BlueprintReadOnly, Transient, Category = "Story|Minigame")
	FStoryMinigameConfig Config;

	UPROPERTY(BlueprintReadOnly, Transient, Category = "Story|Minigame")
	FText ContextText;

	// -- Subclass hooks ------------------------------------------------------------------------

	/** Build the play field. Config is already set and the canvas is empty. */
	virtual void NativeStartMinigame() {}

	/** Per frame while running. Not called once a result has been reported. */
	virtual void NativeTickMinigame(float DeltaSeconds) {}

	/** Tear down whatever NativeStartMinigame built. */
	virtual void NativeStopMinigame() {}

	/** Used when Config.Prompt is empty. */
	virtual FText GetDefaultPrompt() const { return FText::GetEmpty(); }

	/** Timeout behaviour. Default: fail when bFailOnTimeout, otherwise score what was cleared. */
	virtual void HandleTimeout();

	// -- Helpers for subclasses ----------------------------------------------------------------

	/** Mouse position in PlayArea local space. False when there is no cursor or no canvas. */
	bool GetPlayAreaMousePosition(FVector2D& OutPosition) const;

	/** Local size of the play area. Falls back to a sane default before the first paint. */
	FVector2D GetPlayAreaSize() const;

	/** Add a solid coloured box to the canvas. Alignment is centred. */
	UImage* AddMarker(FName MarkerName, const FVector2D& Size, const FLinearColor& Color, int32 ZOrder = 0);

	/** Add a text label to the canvas, centred on its position. */
	UTextBlock* AddLabel(FName LabelName, const FText& Text, const FLinearColor& Color, int32 FontSize = 18, int32 ZOrder = 1);

	static void SetCanvasPosition(UWidget* Widget, const FVector2D& Position);
	static void SetCanvasSize(UWidget* Widget, const FVector2D& Size);
	static void SetMarkerColor(UImage* Marker, const FLinearColor& Color);

	/** Removes every widget the game added to the canvas. */
	void ClearPlayArea();

	/** Record progress and fire OnRoundResolved. */
	void ScoreRound(bool bCleared);

	/** Lerp between the easy and hard end of a tuning value using Config.Difficulty. */
	float ByDifficulty(float EasyValue, float HardValue) const;

	/** 0..1 blink factor at the given rate, for pulsing targets. */
	float Blink(float Hz) const;

	/** Deterministic when Config.RandomSeed is non-zero. */
	FRandomStream Rand;

	/** Widgets the subclass added through AddMarker/AddLabel, cleared on stop. */
	UPROPERTY(Transient)
	TArray<TObjectPtr<UWidget>> SpawnedElements;

	int32 RoundsCleared = 0;
	int32 Mistakes = 0;
	float TimeRemaining = 0.f;
	float ElapsedTime = 0.f;
	bool bRunning = false;

	/** Set the moment a result is reported so a late tick cannot report a second one. */
	bool bResultReported = false;

	/** Builds PlayArea/PromptText/TimerBar when the BP left them out. */
	void BuildFallbackLayout();

	void UpdatePromptAndTimer();
};
