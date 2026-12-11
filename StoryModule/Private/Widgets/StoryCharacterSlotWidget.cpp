// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#include "Widgets/StoryCharacterSlotWidget.h"

#include "Blueprint/WidgetTree.h"
#include "Components/AudioComponent.h"
#include "Components/Border.h"
#include "Components/Image.h"
#include "Components/TextBlock.h"
#include "Components/VerticalBox.h"
#include "Components/VerticalBoxSlot.h"
#include "Engine/Texture2D.h"
#include "Engine/World.h"
#include "Kismet/GameplayStatics.h"
#include "Layout/Margin.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Materials/MaterialInterface.h"
#include "Misc/Char.h"
#include "Sound/SoundAttenuation.h"
#include "Sound/SoundBase.h"
#include "Sound/SoundWave.h"
#include "Styling/SlateColor.h"
#include "Types/SlateEnums.h"
#include "StoryLog.h"

bool UStoryCharacterSlotWidget::Initialize()
{
	const bool bFirstInit = Super::Initialize();

	// The dialogue widget adds this slot to a live panel, which realises it immediately, and
	// UUserWidget::RebuildWidget() substitutes an SSpacer for a still-null root. Building in
	// NativeConstruct would leave the portrait outside the Slate tree - and the portrait is where
	// the lip-sync material lives, so that failure is not a cosmetic one.
	if (!PortraitImage || !NameText)
	{
		BuildFallbackLayout();
	}

	return bFirstInit;
}

void UStoryCharacterSlotWidget::NativeConstruct()
{
	Super::NativeConstruct();

	// SetupCharacter usually runs before the widget is constructed (the dialogue widget creates
	// the slot, configures it, then adds it to a panel), so the brush has to be re-applied once
	// the image actually exists.
	ApplyPortraitBrush();

	if (PortraitImage)
	{
		PortraitImage->SetColorAndOpacity(CurrentTint);
	}
}

void UStoryCharacterSlotWidget::NativeDestruct()
{
	StopVoice();

	// Closes the mouth on the material. The MID outlives this widget when a BP kept a reference
	// to it, and a portrait frozen mid-vowel is the kind of thing nobody notices until shipping.
	LipSync.ResetToRest();

	Super::NativeDestruct();
}

void UStoryCharacterSlotWidget::NativeTick(const FGeometry& MyGeometry, float InDeltaTime)
{
	Super::NativeTick(MyGeometry, InDeltaTime);

	// A world-hosted slot is ticked by its avatar actor instead; see SetExternallyTicked. Running
	// both would double the tint interp speed and feed the lip-sync driver two deltas per frame.
	if (bExternallyTicked)
	{
		return;
	}

	TickPresentation(InDeltaTime);
}

void UStoryCharacterSlotWidget::TickPresentation(float InDeltaTime)
{
	const FLinearColor TargetTint = bActiveSpeaker ? CharacterRow.ActiveTint : CharacterRow.InactiveTint;
	CurrentTint = FMath::CInterpTo(CurrentTint, TargetTint, InDeltaTime, FMath::Max(0.5f, TintInterpSpeed));

	LipSync.SetTint(CurrentTint);

	// Also applied to the widget itself so a texture-only portrait dims along with the material
	// ones; without this the fallback path would keep every character at full brightness.
	if (PortraitImage)
	{
		PortraitImage->SetColorAndOpacity(CurrentTint);
	}

	LipSync.Tick(InDeltaTime);
}

void UStoryCharacterSlotWidget::SetupCharacter(FName InSpeakerId, const FStoryCharacterRow& InRow)
{
	SpeakerId = InSpeakerId;
	CharacterRow = InRow;

	// Building the tree here rather than waiting for NativeConstruct matters: the widget tree is
	// only turned into Slate once, when the slot is added to its panel. Anything created after
	// that point would never be taken by the root.
	if (!PortraitImage || !NameText)
	{
		BuildFallbackLayout();
	}

	// A scene swapped mid-line hands this slot to a new character while the old one is still
	// talking. Close the outgoing mouth while the driver is still attached to the outgoing MID:
	// Bind() below detaches it, and after that nothing can ever write Speaking = 0 to that
	// material again. Its voice-over has to go with it, or its envelope callbacks would end up
	// driving the new character's mouth.
	StopVoice();
	bSpeaking = false;
	CharsSinceBlip = 0;
	LipSync.ResetToRest();

	// Soft references win so a project can keep portraits out of the always-cooked set.
	UMaterialInterface* PortraitMaterial = InRow.PortraitMaterialSoft.LoadSynchronous();
	if (!PortraitMaterial)
	{
		PortraitMaterial = InRow.PortraitMaterial;
	}

	PortraitMID = nullptr;
	if (PortraitMaterial)
	{
		PortraitMID = UMaterialInstanceDynamic::Create(PortraitMaterial, this);
		if (!PortraitMID)
		{
			UE_LOG(LogStory, Warning, TEXT("Story slot '%s': could not instance portrait material '%s'; lip sync is disabled for this character."),
				*InSpeakerId.ToString(), *PortraitMaterial->GetName());
		}
	}

	// Bind unconditionally: a null MID simply detaches the driver, and it still tracks the
	// speaking state so BP hooks and blips behave the same for texture-only characters.
	LipSync.Bind(PortraitMID, InRow.LipSync);

	if (NameText)
	{
		NameText->SetText(InRow.DisplayName);
		NameText->SetColorAndOpacity(FSlateColor(InRow.NameColor));
	}

	// A reused slot must not keep the previous character's line under the new portrait.
	if (LineText)
	{
		LineText->SetText(FText::GetEmpty());
	}

	// Start dimmed: the dialogue widget promotes whoever speaks first via SetActiveSpeaker.
	CurrentTint = InRow.InactiveTint;
	LipSync.SetTint(CurrentTint);

	ApplyPortraitBrush();
	ApplyPortraitFlicker();

	if (!PortraitMID && !InRow.PortraitTexture && InRow.PortraitTextureSoft.IsNull())
	{
		UE_LOG(LogStory, Verbose, TEXT("Story slot '%s' has neither a portrait material nor a texture."), *InSpeakerId.ToString());
	}
}

void UStoryCharacterSlotWidget::BeginSpeaking(USoundBase* VoiceOver, float EmotionValue)
{
	bSpeaking = true;
	CharsSinceBlip = 0;
	CurrentEmotion = EmotionValue;

	LipSync.SetEmotion(EmotionValue);
	LipSync.StartSpeaking();
	SetActiveSpeaker(true);

	// A previous line's voice-over must never overlap the new one, and its envelope callback
	// would keep driving this mouth from the wrong audio.
	StopVoice();

	StartVoice(VoiceOver);

	OnSpeakingStarted();
	OnSlotSpeakingChanged.Broadcast(true);
}

void UStoryCharacterSlotWidget::StartVoice(USoundBase* VoiceOver)
{
	if (!VoiceOver)
	{
		return;
	}

	USceneComponent* AttachTo = VoiceAttachment.Get();

	if (AttachTo)
	{
		// Built by hand rather than through SpawnSoundAttached, which calls Play() before it
		// returns: the envelope delegate has to be bound first (see below) and there is no
		// deferred variant of the attached spawn.
		AActor* Owner = AttachTo->GetOwner();

		if (Owner && Owner->GetWorld())
		{
			// The outer has to be the actor: that is what sets the component's owner, which
			// RegisterComponentWithWorld asserts on.
			UAudioComponent* Attached = NewObject<UAudioComponent>(Owner);
			if (Attached)
			{
				// Must be false before RegisterComponent. UAudioComponent defaults it to true, and
				// registration would then Activate -> Play immediately - latching the envelope flag
				// off before anything is bound, which is the exact bug this whole path avoids.
				Attached->bAutoActivate = false;

				// Nothing auto-releases it, because auto-destroy is incompatible with binding
				// before Play. StopVoice below is the owner of its lifetime.
				Attached->bAutoDestroy = false;
				Attached->bStopWhenOwnerDestroyed = true;

				// bAllowSpatialization on its own does nothing: without attenuation settings the
				// active sound never parses attenuation, and the voice plays flat at full volume
				// wherever the avatar stands. An asset is preferable; the inline fallback keeps a
				// designer who set neither from wondering why the 3D voice is not 3D.
				Attached->bAllowSpatialization = true;

				if (VoiceAttenuation)
				{
					Attached->AttenuationSettings = VoiceAttenuation;
				}
				else
				{
					Attached->bOverrideAttenuation = true;
					Attached->AttenuationOverrides.AttenuationShape = EAttenuationShape::Sphere;
					Attached->AttenuationOverrides.AttenuationShapeExtents = FVector(800.f, 0.f, 0.f);
					Attached->AttenuationOverrides.FalloffDistance = 5000.f;
				}

				// A paused scene still talks. CreateSound2D sets this for us on the flat path; a
				// hand-built component does not get it, and a story that pauses the world would
				// otherwise go silent the moment it opened.
				Attached->bIsUISound = true;

				// Losing the source to concurrency would also stop the envelope callbacks, and with
				// them the mouth. A spoken line outranks ambience.
				Attached->bOverridePriority = true;
				Attached->Priority = 10.f;

				Attached->SetSound(VoiceOver);

				// SetupAttachment ensures the component is not registered yet, so it goes first.
				Attached->SetupAttachment(AttachTo);
				Attached->RegisterComponent();

				VoiceComponent = Attached;
			}
		}
	}
	else
	{
		// CreateSound2D hands back a component that has NOT started yet. That is the only way to
		// get the envelope delegate bound before playback begins - the audio device latches
		// bUpdateSingleEnvelopeValue from the delegate's bound state at Play() time, so binding
		// afterwards would silently produce no callbacks at all.
		VoiceComponent = UGameplayStatics::CreateSound2D(this, VoiceOver, 1.f, 1.f, 0.f, nullptr,
			/*bPersistAcrossLevelTransition*/ false, /*bAutoDestroy*/ false);
	}

	if (!VoiceComponent)
	{
		// No world / audio device, e.g. PIE teardown. The line still plays silently.
		UE_LOG(LogStory, Verbose, TEXT("Story slot '%s': voice-over component could not be created."), *SpeakerId.ToString());
		return;
	}

	// Which recording actually started, for whom. Without this there is no way to tell a wired
	// voice-over from a silent one: a missing sound plays nothing and reports nothing, and the
	// log otherwise never mentions the asset at all.
	UE_LOG(LogStory, Verbose, TEXT("[Story] Voice '%s' started for '%s' (%s)."),
		*VoiceOver->GetName(), *SpeakerId.ToString(),
		AttachTo ? TEXT("attached") : TEXT("2D"));

	if (CharacterRow.LipSync.Mode == EStoryLipSyncMode::AudioEnvelope)
	{
		// This is the audio mixer's runtime envelope follower, not the cook-time
		// bEnableAmplitudeEnvelopeAnalysis bake on the SoundWave - those are unrelated systems, and
		// this one works on any cooked wave. It is computed before distance attenuation, so a
		// far-away avatar's mouth moves exactly like a near one's. It does need the audio mixer
		// (au.DisableEnvelopeFollowing turns it off); when no value arrives the driver notices the
		// silence and falls back to its oscillator.
		VoiceComponent->OnAudioSingleEnvelopeValue.AddDynamic(this, &UStoryCharacterSlotWidget::HandleEnvelopeValue);
	}

	// Nothing else releases this component: bAutoDestroy is off, EndSpeaking is skipped when a
	// dialogue is torn down mid-line, and a slot whose panel never made it into Slate gets no
	// NativeDestruct either - the component would then sit registered until the world dies. The
	// native finished delegate needs no UFUNCTION and hands it back the moment the sound ends,
	// independently of any widget lifecycle callback.
	VoiceComponent->OnAudioFinishedNative.AddWeakLambda(this, [this](UAudioComponent* Finished)
	{
		// StopVoice clears VoiceComponent before touching it, so a callback from an already
		// released component is ignored instead of re-entering.
		if (Finished && Finished == VoiceComponent.Get())
		{
			StopVoice();
		}
	});

	VoiceComponent->Play();
}

void UStoryCharacterSlotWidget::SetVoiceAttachment(USceneComponent* AttachTo, USoundAttenuation* Attenuation)
{
	VoiceAttachment = AttachTo;
	VoiceAttenuation = Attenuation;
}

void UStoryCharacterSlotWidget::AddLipSyncMirror(UMaterialInstanceDynamic* MirrorMID)
{
	LipSync.AddExtraTarget(MirrorMID);
}

void UStoryCharacterSlotWidget::EndSpeaking(bool bStopVoice)
{
	// Outside the guard on purpose: a line torn down before this slot ever started speaking can
	// still have left a component behind, and it was created with bAutoDestroy off.
	// bStopVoice = false lets a still-playing voice-over ring out past the end of the typed text -
	// the mouth still eases shut below - so the audio is not chopped the instant the words finish.
	// The next hard stop (line change / scene end / teardown) still cuts whatever is left.
	if (bStopVoice)
	{
		StopVoice();
	}

	// The dialogue widget silences every slot on every line change, on StopScene and on teardown,
	// so without this the listening portraits would each get OnSpeakingStopped once per line and
	// the actual speaker would get it twice - and a BP hanging a close-mouth montage or a VFX stop
	// off that event has no way to tell those apart.
	if (!bSpeaking)
	{
		return;
	}

	bSpeaking = false;

	LipSync.StopSpeaking();

	// bActiveSpeaker is deliberately untouched: who stays highlighted between lines is the
	// dialogue widget's decision, not the slot's.

	OnSpeakingStopped();
	OnSlotSpeakingChanged.Broadcast(false);
}

bool UStoryCharacterSlotWidget::IsVoicePlaying() const
{
	return VoiceComponent && VoiceComponent->IsPlaying();
}

void UStoryCharacterSlotWidget::ResetLipSync()
{
	// EndSpeaking leaves the aperture to ease shut over the next few frames, which is what makes
	// it look natural - but a slot that is about to be collapsed gets no more frames, so the
	// material would keep whatever mid-word value it happened to hold. Snap and push instead.
	LipSync.ResetToRest();
}

void UStoryCharacterSlotWidget::SetActiveSpeaker(bool bInActive)
{
	const bool bChanged = bActiveSpeaker != bInActive;

	bActiveSpeaker = bInActive;
	LipSync.SetActive(bInActive);

	// Only the active speaker shows a line next to its face; clear the others so stale text from a
	// previous turn does not linger under a silent portrait.
	if (!bInActive && LineText)
	{
		LineText->SetText(FText::GetEmpty());
	}

	if (bChanged)
	{
		OnActiveSpeakerChanged(bInActive);
	}
}

void UStoryCharacterSlotWidget::SetLineText(const FText& InText)
{
	if (LineText)
	{
		LineText->SetText(InText);
	}
}

void UStoryCharacterSlotWidget::ApplyPortraitPresentation(bool bFillFrame, bool bShowNameLabel, FVector2D PortraitSize)
{
	if (NameText)
	{
		NameText->SetVisibility(bShowNameLabel ? ESlateVisibility::HitTestInvisible : ESlateVisibility::Collapsed);
	}

	if (PortraitSize.X > 0.f && PortraitSize.Y > 0.f)
	{
		PortraitDrawSize = PortraitSize;
	}

	if (PortraitImage)
	{
		ApplyPortraitBrushSize(PortraitImage, PortraitDrawSize);

		// Belt and braces for a slot that is already live: the brush size decides what the image
		// *asks* for, and this decides what it gets when something above it hands out a fixed box.
		PortraitImage->SetDesiredSizeOverride(PortraitDrawSize);

		if (UVerticalBoxSlot* BoxSlot = Cast<UVerticalBoxSlot>(PortraitImage->Slot))
		{
			if (bFillFrame)
			{
				FSlateChildSize FillSize(ESlateSizeRule::Fill);
				FillSize.Value = 1.f;
				BoxSlot->SetSize(FillSize);
				BoxSlot->SetHorizontalAlignment(HAlign_Fill);
				BoxSlot->SetVerticalAlignment(VAlign_Fill);
				BoxSlot->SetPadding(FMargin(0.f));
			}
			else
			{
				BoxSlot->SetSize(FSlateChildSize(ESlateSizeRule::Automatic));
				BoxSlot->SetHorizontalAlignment(HAlign_Center);
				BoxSlot->SetVerticalAlignment(VAlign_Center);
				BoxSlot->SetPadding(FMargin(0.f, 0.f, 0.f, 4.f));
			}
		}
	}

	// The backing plate is a frame for a thumbnail; on a quad that is already the frame it is just
	// a border robbing the face of pixels.
	if (SlotBorder)
	{
		SlotBorder->SetPadding(bFillFrame ? FMargin(0.f) : FMargin(6.f));

		if (bFillFrame)
		{
			SlotBorder->SetBrushColor(FLinearColor::Transparent);
		}
	}
}

void UStoryCharacterSlotWidget::OnCharacterRevealed(int32 RevealedIndex, const FString& FullLine)
{
	if (RevealedIndex < 0 || RevealedIndex >= FullLine.Len())
	{
		return;
	}

	const TCHAR RevealedChar = FullLine[RevealedIndex];

	if (CharacterRow.LipSync.Mode == EStoryLipSyncMode::TextDriven)
	{
		LipSync.FeedCharacter(RevealedChar);
	}

	if (CharacterRow.VoiceBlip && CharacterRow.VoiceBlipEveryNChars > 0)
	{
		++CharsSinceBlip;

		// Blipping on a space sounds like a stutter, so the counter is held over until the next
		// letter with actual ink on it.
		if (CharsSinceBlip >= CharacterRow.VoiceBlipEveryNChars && !FChar::IsWhitespace(RevealedChar))
		{
			const float PitchLow = FMath::Min(CharacterRow.VoiceBlipPitchMin, CharacterRow.VoiceBlipPitchMax);
			const float PitchHigh = FMath::Max(CharacterRow.VoiceBlipPitchMin, CharacterRow.VoiceBlipPitchMax);
			const float Pitch = FMath::FRandRange(PitchLow, PitchHigh);

			UGameplayStatics::PlaySound2D(this, CharacterRow.VoiceBlip, CharacterRow.VoiceBlipVolume, Pitch);
			CharsSinceBlip = 0;
		}
	}
}

void UStoryCharacterSlotWidget::BuildFallbackLayout()
{
	if (!WidgetTree)
	{
		return;
	}

	// A BP that built its own tree owns its layout - injecting widgets into it would fight the
	// designer. Only a completely empty tree gets the programmatic version.
	if (WidgetTree->RootWidget)
	{
		return;
	}

	UBorder* Root = WidgetTree->ConstructWidget<UBorder>(UBorder::StaticClass(), TEXT("SlotBorder"));
	if (!Root)
	{
		UE_LOG(LogStory, Warning, TEXT("Story slot: failed to construct the fallback border."));
		return;
	}

	Root->SetBrushColor(FLinearColor(0.f, 0.f, 0.f, 0.35f));
	Root->SetPadding(FMargin(6.f));
	SlotBorder = Root;
	WidgetTree->RootWidget = Root;

	UVerticalBox* Box = WidgetTree->ConstructWidget<UVerticalBox>(UVerticalBox::StaticClass(), TEXT("SlotBox"));
	if (!Box)
	{
		return;
	}
	Root->SetContent(Box);

	if (!PortraitImage)
	{
		UImage* Image = WidgetTree->ConstructWidget<UImage>(UImage::StaticClass(), TEXT("PortraitImage"));
		if (Image)
		{
			// Deliberately NOT SetDesiredSizeOverride: that setter only forwards to the Slate widget
			// and does nothing at all while MyImage is still null, which it always is here - this
			// runs from Initialize(), long before the tree is turned into Slate, and UImage keeps no
			// UPROPERTY of its own to re-apply on rebuild. The brush's own ImageSize is the value
			// that survives, and without it a material brush reports 32x32 and the portrait
			// collapses to a stamp.
			ApplyPortraitBrushSize(Image, PortraitDrawSize);
			PortraitImage = Image;

			if (UVerticalBoxSlot* ImageSlot = Box->AddChildToVerticalBox(Image))
			{
				ImageSlot->SetHorizontalAlignment(HAlign_Center);
				ImageSlot->SetPadding(FMargin(0.f, 0.f, 0.f, 4.f));
			}
		}
	}

	if (!NameText)
	{
		UTextBlock* Label = WidgetTree->ConstructWidget<UTextBlock>(UTextBlock::StaticClass(), TEXT("NameText"));
		if (Label)
		{
			Label->SetText(CharacterRow.DisplayName);
			Label->SetColorAndOpacity(FSlateColor(CharacterRow.NameColor));
			NameText = Label;

			if (UVerticalBoxSlot* LabelSlot = Box->AddChildToVerticalBox(Label))
			{
				LabelSlot->SetHorizontalAlignment(HAlign_Center);
			}
		}
	}
}

void UStoryCharacterSlotWidget::HandleEnvelopeValue(const USoundWave* PlayingSoundWave, const float EnvelopeValue)
{
	// The wave is irrelevant here - one component only ever drives one portrait.
	LipSync.FeedEnvelope(EnvelopeValue);
}

void UStoryCharacterSlotWidget::ApplyPortraitBrushSize(UImage* Image, FVector2D Size)
{
	if (!Image || Size.X <= 0.f || Size.Y <= 0.f)
	{
		return;
	}

	// Round trip through the brush rather than SetDesiredSizeOverride, because this is the only one
	// of the two that is stored on the widget and re-applied every time the tree is rebuilt.
	FSlateBrush NewBrush = Image->GetBrush();
	NewBrush.ImageSize = Size;
	Image->SetBrush(NewBrush);
}

void UStoryCharacterSlotWidget::ApplyPortraitBrush()
{
	if (!PortraitImage)
	{
		return;
	}

	if (PortraitMID)
	{
		PortraitImage->SetBrushFromMaterial(PortraitMID);
		ApplyPortraitBrushSize(PortraitImage, PortraitDrawSize);
		return;
	}

	UTexture2D* PortraitTexture = CharacterRow.PortraitTextureSoft.LoadSynchronous();
	if (!PortraitTexture)
	{
		PortraitTexture = CharacterRow.PortraitTexture;
	}

	if (PortraitTexture)
	{
		// bMatchSize false: the layout decides how big a portrait is, not the source asset.
		PortraitImage->SetBrushFromTexture(PortraitTexture, /*bMatchSize*/ false);
		ApplyPortraitBrushSize(PortraitImage, PortraitDrawSize);
		return;
	}

	// This character has no portrait at all. Leaving the brush alone would keep drawing the
	// previous character's MID on a reused slot - a material nothing writes to any more, so
	// whatever mouth shape it held would stay on screen for the rest of the scene.
	PortraitImage->SetBrushResourceObject(nullptr);
}

void UStoryCharacterSlotWidget::ApplyPortraitFlicker()
{
	if (!PortraitFlicker)
	{
		return;
	}

	// GetDynamicMaterial instances the flicker overlay's material in place; it returns null when the
	// overlay's brush is not a material, so a texture/empty overlay is simply left alone.
	FlickerMID = PortraitFlicker->GetDynamicMaterial();
	if (!FlickerMID)
	{
		return;
	}

	// Map the speaker id to a stable multiplier in [1 - variation, 1 + variation]. Deterministic, so a
	// character always flickers the same way, but two different characters get visibly different rates.
	const uint32 Hash = GetTypeHash(SpeakerId);
	const float Unit = static_cast<float>(Hash & 0xFFFFu) / 65535.f;
	const float Variation = FMath::Clamp(FlickerSpeedVariation, 0.f, 0.95f);
	const float Mult = 1.f + (Unit * 2.f - 1.f) * Variation;

	for (const FName Param : FlickerSpeedParams)
	{
		if (Param.IsNone())
		{
			continue;
		}

		// K2_GetScalarParameterValue returns 0 for a parameter the material does not declare, so an
		// unknown name scales nothing and is skipped - keeping this safe for any flicker material.
		const float Current = FlickerMID->K2_GetScalarParameterValue(Param);
		if (!FMath::IsNearlyZero(Current))
		{
			FlickerMID->SetScalarParameterValue(Param, Current * Mult);
		}
	}
}

void UStoryCharacterSlotWidget::BeginDestroy()
{
	// NativeDestruct is the normal release point, but it only runs for a slot that was actually
	// realised into Slate. A slot collected while a line is still playing would otherwise strand
	// its audio component - it was created with bAutoDestroy = false, so nothing else frees it.
	StopVoice();

	Super::BeginDestroy();
}

void UStoryCharacterSlotWidget::StopVoice()
{
	// Detached up front: Stop() and DestroyComponent both run the finished delegate, and this is
	// what makes that callback a no-op instead of a second pass through here.
	UAudioComponent* Component = VoiceComponent;
	VoiceComponent = nullptr;

	if (!Component)
	{
		return;
	}

	// Unbind first: Stop() can flush a final envelope callback, which would reopen the mouth of
	// a character that just finished talking.
	Component->OnAudioSingleEnvelopeValue.RemoveAll(this);
	Component->OnAudioFinishedNative.RemoveAll(this);
	Component->Stop();

	// The component was created with bAutoDestroy = false so the delegate could be attached
	// before playback, which makes cleaning it up our job.
	if (IsValid(Component))
	{
		Component->DestroyComponent();
	}
}
