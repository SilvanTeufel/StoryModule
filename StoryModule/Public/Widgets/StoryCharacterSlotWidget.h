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
class USceneComponent;
class USoundAttenuation;
class USoundWave;

/** Raised on every start and end of speech, so a level actor hosting this slot can react. */
DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(FOnStorySlotSpeakingChanged, bool, bIsSpeaking);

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

	/**
	 * Lay the portrait out for the surface it is drawn on.
	 *
	 * A slot inside the dialogue widget is a thumbnail beside the text: a fixed, modest size with
	 * the name underneath it. A slot inside an avatar's widget component *is* the picture - the quad
	 * in the world is the frame - so there the face has to fill the whole thing, with no padding, no
	 * backing plate and no label eating the bottom of it.
	 *
	 * Only touches the programmatic layout. A BP that built its own widget tree keeps it; the size
	 * and the name visibility still apply, because those are the parts a designer would expect to be
	 * driven from the outside.
	 */
	UFUNCTION(BlueprintCallable, Category = "Story|Slot")
	void ApplyPortraitPresentation(bool bFillFrame, bool bShowNameLabel, FVector2D PortraitSize);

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

	// -- Hosted in the world -------------------------------------------------------------------
	//
	// A slot does not have to live inside the dialogue widget. AStoryCharacterActor puts one in a
	// UWidgetComponent standing in the level, which is what lets a portrait hang on a wall while
	// another character is a skeletal mesh in the same room. Everything below exists for that case
	// and is inert for an on-screen portrait.

	/**
	 * Fires on every BeginSpeaking / EndSpeaking. The avatar actor uses it to switch its mesh
	 * between the idle and the talking animation without the dialogue widget having to know that
	 * a mesh is involved at all.
	 */
	UPROPERTY(BlueprintAssignable, Category = "Story|Slot")
	FOnStorySlotSpeakingChanged OnSlotSpeakingChanged;

	/**
	 * Play this character's voice-over at a point in the world rather than flat in 2D.
	 * Null - the default, and what every on-screen portrait uses - restores the 2D playback.
	 * Applies to the next line; a voice already playing is left alone.
	 */
	UFUNCTION(BlueprintCallable, Category = "Story|Slot")
	void SetVoiceAttachment(USceneComponent* AttachTo, USoundAttenuation* Attenuation = nullptr);

	/**
	 * Write the lip-sync parameters to a second material as well, so the same face can be on a
	 * screen prop in the level and in the widget at once. Dropped again by the next SetupCharacter.
	 */
	UFUNCTION(BlueprintCallable, Category = "Story|Slot")
	void AddLipSyncMirror(UMaterialInstanceDynamic* MirrorMID);

	/**
	 * Hand the per-frame presentation work - the tint interpolation and the lip-sync driver - to
	 * whoever owns this slot, instead of running it from NativeTick.
	 *
	 * This is not an optimisation, it is a correctness fix for the world-hosted case: a widget
	 * inside a UWidgetComponent is only ticked as a side effect of being painted into its render
	 * target, and that painting stops when the avatar is off screen or the game is paused. The
	 * mouth would then freeze mid-viseme on the material, on the mirrored screen prop and on the
	 * morph target - none of which are things the widget quad's visibility should decide.
	 */
	UFUNCTION(BlueprintCallable, Category = "Story|Slot")
	void SetExternallyTicked(bool bInExternallyTicked) { bExternallyTicked = bInExternallyTicked; }

	/** One frame of tint and lip sync. NativeTick calls this unless the slot is externally ticked. */
	UFUNCTION(BlueprintCallable, Category = "Story|Slot")
	void TickPresentation(float DeltaSeconds);

	/** Smoothed mouth aperture, 0..1. For driving a morph target on a skeletal mesh. */
	UFUNCTION(BlueprintPure, Category = "Story|Slot")
	float GetMouthOpen() const { return LipSync.GetMouthOpen(); }

	UFUNCTION(BlueprintPure, Category = "Story|Slot")
	EStoryViseme GetViseme() const { return LipSync.GetViseme(); }

	/** The current line's EmotionValue, so an Anim Blueprint can read it off the avatar. */
	UFUNCTION(BlueprintPure, Category = "Story|Slot")
	float GetEmotionValue() const { return CurrentEmotion; }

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

	/** Set while this slot lives in the world; the voice-over is then spatialised at this point. */
	UPROPERTY(Transient)
	TWeakObjectPtr<USceneComponent> VoiceAttachment;

	UPROPERTY(Transient)
	TObjectPtr<USoundAttenuation> VoiceAttenuation = nullptr;

	/** Last EmotionValue handed to BeginSpeaking, kept for Anim Blueprints reading off the avatar. */
	float CurrentEmotion = 0.f;

	/** Dynamic instance of the PortraitFlicker material, retuned per character. */
	UPROPERTY(Transient)
	TObjectPtr<UMaterialInstanceDynamic> FlickerMID = nullptr;

	FStoryLipSyncDriver LipSync;

	bool bSpeaking = false;
	bool bActiveSpeaker = false;

	/** See SetExternallyTicked. False for every on-screen portrait. */
	bool bExternallyTicked = false;

	/** Smoothed tint, so switching speakers fades rather than pops. */
	FLinearColor CurrentTint = FLinearColor::White;

	/** Counts revealed letters for the blip cadence. */
	int32 CharsSinceBlip = 0;

	/** Bound to the audio component in AudioEnvelope mode. */
	UFUNCTION()
	void HandleEnvelopeValue(const USoundWave* PlayingSoundWave, const float EnvelopeValue);

	/**
	 * Build and start the voice-over component. Split out of BeginSpeaking because a world-hosted
	 * slot needs an attached, spatialised component while an on-screen portrait needs a flat 2D one,
	 * and both have to bind the envelope delegate before Play() - see the comment inside.
	 */
	void StartVoice(USoundBase* VoiceOver);

	void ApplyPortraitBrush();

	/**
	 * Writes the wanted size into the brush itself. UImage::SetDesiredSizeOverride is a Slate-only
	 * pass-through with no backing UPROPERTY, so it is silently lost whenever it is called before
	 * the widget has been realised - which is exactly when a layout is built.
	 */
	static void ApplyPortraitBrushSize(class UImage* Image, FVector2D Size);

	/** How big the portrait asks to be. Set by ApplyPortraitPresentation, defaults to a thumbnail. */
	FVector2D PortraitDrawSize = FVector2D(256.f, 256.f);

	/** Instance the flicker overlay's material and scale its speed parameters for this character. */
	void ApplyPortraitFlicker();

	void StopVoice();
};
