// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Blueprint/UserWidget.h"
#include "Data/StoryTypes.h"
#include "LipSync/StoryLipSyncDriver.h"
#include "StoryCharacterSlotWidget.generated.h"

class UImage;
class UTextBlock;
class UBorder;
class UAudioComponent;
class UMaterialInstanceDynamic;
class USoundWave;

/**
 * One participant's portrait inside the dialogue widget.
 *
 * Owns the dynamic material instance made from FStoryCharacterRow::PortraitMaterial and the
 * lip-sync driver that writes to it. The dialogue widget calls BeginSpeaking/EndSpeaking; the
 * slot does everything else - blips, tint, viseme parameters, voice-over playback.
 *
 * Bind these in a BP subclass to style it (all optional; a plain layout is built when absent):
 *   UImage     PortraitImage
 *   UTextBlock NameText
 *   UBorder    SlotBorder
 */
UCLASS(BlueprintType, Blueprintable)
class STORYMODULE_API UStoryCharacterSlotWidget : public UUserWidget
{
	GENERATED_BODY()

public:
	/**
	 * The portrait layout has to exist before anything takes the Slate tree: the parent panel
	 * realises this slot the moment it is added, and UUserWidget::RebuildWidget() substitutes an
	 * SSpacer for a still-null root. Building in NativeConstruct would be a frame too late.
	 */
	virtual bool Initialize() override;

	virtual void NativeConstruct() override;
	virtual void NativeDestruct() override;
	virtual void NativeTick(const FGeometry& MyGeometry, float InDeltaTime) override;

	/** Last-resort release of the voice-over component when the slot is collected mid-line. */
	virtual void BeginDestroy() override;

	/** Point this slot at a character. Instances the portrait material and binds lip sync. */
	UFUNCTION(BlueprintCallable, Category = "Story|Slot")
	void SetupCharacter(FName InSpeakerId, const FStoryCharacterRow& InRow);

	/** Row id this slot is showing. None when unused. */
	UFUNCTION(BlueprintPure, Category = "Story|Slot")
	FName GetSpeakerId() const { return SpeakerId; }

	/** The instanced portrait material. Null when the character only has a texture. */
	UFUNCTION(BlueprintPure, Category = "Story|Slot")
	UMaterialInstanceDynamic* GetPortraitMID() const { return PortraitMID; }

	/**
	 * Start the mouth. Called the moment this character's line begins.
	 * VoiceOver is optional; when present it is played here and, in AudioEnvelope mode,
	 * drives the aperture.
	 */
	UFUNCTION(BlueprintCallable, Category = "Story|Slot")
	void BeginSpeaking(USoundBase* VoiceOver, float EmotionValue);

	/**
	 * Stop the mouth (lip-sync) and, by default, the voice-over. Always paired with BeginSpeaking.
	 * Pass bStopVoice = false to let an already-playing voice-over ring out to its natural end -
	 * used when a line's text has finished typing but the audio should keep playing so it does not
	 * get chopped off. A later hard stop (line change / scene end / teardown) still cuts it.
	 */
	UFUNCTION(BlueprintCallable, Category = "Story|Slot")
	void EndSpeaking(bool bStopVoice = true);

	UFUNCTION(BlueprintPure, Category = "Story|Slot")
	bool IsSpeaking() const { return bSpeaking; }

	/** True while this slot still has a voice-over component that is actively playing. */
	UFUNCTION(BlueprintPure, Category = "Story|Slot")
	bool IsVoicePlaying() const;

	/**
	 * Snap the mouth shut and push it to the material immediately, skipping the interpolation.
	 * EndSpeaking alone is not enough for a slot that is about to be collapsed: a collapsed
	 * widget stops ticking, so the aperture would freeze at whatever mid-word value it held.
	 */
	UFUNCTION(BlueprintCallable, Category = "Story|Slot")
	void ResetLipSync();

	/** Focused characters keep the Active parameter and the bright tint between lines. */
	UFUNCTION(BlueprintCallable, Category = "Story|Slot")
	void SetActiveSpeaker(bool bInActive);

	/** Feed one revealed letter. The dialogue widget calls this from its typewriter. */
	UFUNCTION(BlueprintCallable, Category = "Story|Slot")
	void OnCharacterRevealed(int32 RevealedIndex, const FString& FullLine);

	/**
	 * Show the active speaker's current line on this slot's optional LineText block, so the text
	 * can sit next to the face (triangle layout). The dialogue widget routes the same string it
	 * puts in its shared DialogueText, so typewriter and skip-to-full both stay in sync.
	 */
	UFUNCTION(BlueprintCallable, Category = "Story|Slot")
	void SetLineText(const FText& InText);

	/** Editor/BP hooks for extra flourish on top of the material work. */
	UFUNCTION(BlueprintImplementableEvent, Category = "Story|Slot")
	void OnSpeakingStarted();

	UFUNCTION(BlueprintImplementableEvent, Category = "Story|Slot")
	void OnSpeakingStopped();

	UFUNCTION(BlueprintImplementableEvent, Category = "Story|Slot")
	void OnActiveSpeakerChanged(bool bIsActive);

	/** Copy of the character row this slot was set up with. */
	UFUNCTION(BlueprintPure, Category = "Story|Slot")
	const FStoryCharacterRow& GetCharacterRow() const { return CharacterRow; }

protected:
	UPROPERTY(meta = (BindWidgetOptional))
	TObjectPtr<UImage> PortraitImage;

	UPROPERTY(meta = (BindWidgetOptional))
	TObjectPtr<UTextBlock> NameText;

	/** Optional: the active speaker's current line, shown right next to this portrait. */
	UPROPERTY(meta = (BindWidgetOptional))
	TObjectPtr<UTextBlock> LineText;

	UPROPERTY(meta = (BindWidgetOptional))
	TObjectPtr<UBorder> SlotBorder;

	/**
	 * Optional flicker overlay drawn on top of the portrait. Its material is instanced per slot and
	 * its flicker speed retuned per character (see FlickerSpeedParams), so several portraits on
	 * screen read as separate displays instead of one synchronised panel.
	 */
	UPROPERTY(meta = (BindWidgetOptional))
	TObjectPtr<UImage> PortraitFlicker;

	/** Built when no PortraitImage/NameText is bound from a BP layout. */
	void BuildFallbackLayout();

	/** Tint lerp speed between active and inactive. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Slot", meta = (ClampMin = "0.5", ClampMax = "30.0"))
	float TintInterpSpeed = 8.f;

	/**
	 * Scalar parameters on the PortraitFlicker material whose speed is scaled per character so each
	 * portrait flickers at its own rate. Names the material does not declare are simply ignored, so
	 * this is safe to leave at its defaults for any flicker material.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Slot|Flicker")
	TArray<FName> FlickerSpeedParams = { FName(TEXT("FlickSpeed")), FName(TEXT("FlickSpeed2")), FName(TEXT("ScanSpeed")) };

	/** How far a character's flicker speed may deviate from the material default (0 disables the per-character variation). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Slot|Flicker", meta = (ClampMin = "0.0", ClampMax = "0.95"))
	float FlickerSpeedVariation = 0.45f;

private:
	UPROPERTY(Transient)
	FName SpeakerId;

	UPROPERTY(Transient)
	FStoryCharacterRow CharacterRow;

	UPROPERTY(Transient)
	TObjectPtr<UMaterialInstanceDynamic> PortraitMID = nullptr;

	UPROPERTY(Transient)
	TObjectPtr<UAudioComponent> VoiceComponent = nullptr;

	/** Dynamic instance of the PortraitFlicker material, retuned per character. */
	UPROPERTY(Transient)
	TObjectPtr<UMaterialInstanceDynamic> FlickerMID = nullptr;

	FStoryLipSyncDriver LipSync;

	bool bSpeaking = false;
	bool bActiveSpeaker = false;

	/** Smoothed tint, so switching speakers fades rather than pops. */
	FLinearColor CurrentTint = FLinearColor::White;

	/** Counts revealed letters for the blip cadence. */
	int32 CharsSinceBlip = 0;

	/** Bound to the audio component in AudioEnvelope mode. */
	UFUNCTION()
	void HandleEnvelopeValue(const USoundWave* PlayingSoundWave, const float EnvelopeValue);

	void ApplyPortraitBrush();

	/** Instance the flicker overlay's material and scale its speed parameters for this character. */
	void ApplyPortraitFlicker();

	void StopVoice();
};
