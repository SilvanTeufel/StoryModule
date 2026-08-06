// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Data/StoryTypes.h"

class UMaterialInstanceDynamic;

/**
 * Turns "this character is talking" into material parameters.
 *
 * Plain struct, not a UObject: one of these lives inside every character slot widget and is
 * ticked from the slot. It owns no assets - the MID is passed in and may go away at any time,
 * which is why it is held weakly.
 *
 * Lifecycle from the slot widget's point of view:
 *   Bind(MID, Settings)          once, when the portrait material is instanced
 *   StartSpeaking()              the character begins a line   -> Speaking = 1
 *   FeedCharacter(TCHAR)         per revealed letter (TextDriven)
 *   FeedEnvelope(float)          per audio callback (AudioEnvelope)
 *   Tick(DeltaSeconds)           every frame, smooths and pushes parameters
 *   StopSpeaking()               the line ends                 -> Speaking = 0, mouth closes
 */
struct STORYMODULE_API FStoryLipSyncDriver
{
public:
	/** Attach to a dynamic material instance. Safe to call with null to detach. */
	void Bind(UMaterialInstanceDynamic* InMID, const FStoryLipSyncSettings& InSettings);

	/**
	 * Write the same parameters to a second material as well.
	 *
	 * One character can be on screen more than once - the portrait in the dialogue widget and a
	 * screen prop standing in the level showing the same face - and both mouths have to move
	 * together. Extra targets are held weakly and skipped once they go away, so an avatar that is
	 * streamed out mid-line costs nothing.
	 *
	 * Cleared by Bind(), because a rebind means a different character.
	 */
	void AddExtraTarget(UMaterialInstanceDynamic* InMID);

	void ClearExtraTargets();

	/** Update the response curve / parameter names without rebinding the MID. */
	void SetSettings(const FStoryLipSyncSettings& InSettings) { Settings = InSettings; }

	const FStoryLipSyncSettings& GetSettings() const { return Settings; }

	/** Mouth starts moving. Resets SpeakTime and the viseme state. */
	void StartSpeaking();

	/** Mouth stops. The aperture interpolates back to 0 rather than snapping. */
	void StopSpeaking();

	/** True between StartSpeaking and StopSpeaking. */
	bool IsSpeaking() const { return bSpeaking; }

	/** Marks the character as the focused one even while it is not producing sound. */
	void SetActive(bool bInActive);

	/** Feed the letter the typewriter just revealed (EStoryLipSyncMode::TextDriven). */
	void FeedCharacter(TCHAR Character);

	/** Feed an amplitude 0..1 (EStoryLipSyncMode::AudioEnvelope). */
	void FeedEnvelope(float Amplitude);

	/** Written to the Emotion scalar. */
	void SetEmotion(float InEmotion);

	/** Written to the Tint vector. */
	void SetTint(const FLinearColor& InTint);

	/** Smooth towards the target aperture and push every parameter to the MID. */
	void Tick(float DeltaSeconds);

	/** Force everything to the resting state and push it once. */
	void ResetToRest();

	float GetMouthOpen() const { return CurrentOpen; }
	EStoryViseme GetViseme() const { return CurrentViseme; }

	/** Letter -> viseme. Exposed because the word-order minigame reuses it for mouth previews. */
	static EStoryViseme VisemeForCharacter(TCHAR Character);

	/** Resting aperture for a viseme, before gain and jitter. */
	static float ApertureForViseme(EStoryViseme Viseme);

private:
	void PushParameters();

	/** The per-material half of PushParameters; shared by the bound MID and every extra target. */
	void PushToMaterial(UMaterialInstanceDynamic* Material) const;

	TWeakObjectPtr<UMaterialInstanceDynamic> MID;

	/** Mirrors of the same face elsewhere in the world. Usually empty. */
	TArray<TWeakObjectPtr<UMaterialInstanceDynamic>> ExtraTargets;

	FStoryLipSyncSettings Settings;

	bool bSpeaking = false;
	bool bActive = false;

	/** Aperture we are interpolating towards; set by FeedCharacter/FeedEnvelope/oscillator. */
	float TargetOpen = 0.f;
	float CurrentOpen = 0.f;

	/** Seconds since StartSpeaking. */
	float SpeakTime = 0.f;

	/** Free-running phase for the oscillator / audio fallback. */
	float OscillatorPhase = 0.f;

	/** Seconds since the last FeedEnvelope; used to detect a dead envelope source. */
	float TimeSinceEnvelope = 1000.f;

	EStoryViseme CurrentViseme = EStoryViseme::Closed;
	float Emotion = 0.f;
	FLinearColor Tint = FLinearColor::White;

	/** Per-instance jitter stream so two characters never flap identically. */
	FRandomStream Jitter{0};
	bool bJitterSeeded = false;
};
