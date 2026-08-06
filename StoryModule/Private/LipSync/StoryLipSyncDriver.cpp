// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#include "LipSync/StoryLipSyncDriver.h"

#include "CoreMinimal.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/Char.h"
#include "StoryLog.h"

namespace StoryLipSyncPrivate
{
	/**
	 * Latin-1 code points written numerically on purpose: keeping this translation unit pure
	 * ASCII means the file never needs a UTF-8 BOM to survive a round trip through tooling.
	 */
	static constexpr TCHAR CharLowerAUml = static_cast<TCHAR>(0x00E4); // a-umlaut
	static constexpr TCHAR CharLowerOUml = static_cast<TCHAR>(0x00F6); // o-umlaut
	static constexpr TCHAR CharLowerUUml = static_cast<TCHAR>(0x00FC); // u-umlaut
	static constexpr TCHAR CharUpperAUml = static_cast<TCHAR>(0x00C4);
	static constexpr TCHAR CharUpperOUml = static_cast<TCHAR>(0x00D6);
	static constexpr TCHAR CharUpperUUml = static_cast<TCHAR>(0x00DC);
	static constexpr TCHAR CharSharpS    = static_cast<TCHAR>(0x00DF); // sharp s

	/** An envelope source that has gone this long without a value is treated as dead. */
	static constexpr float EnvelopeStallSeconds = 0.35f;

	/** A frame hitch must not teleport the aperture, so the interp step is clamped. */
	static constexpr float MaxInterpStep = 0.25f;

	/** Coarse mouth shape for a raw amplitude. Shared by the audio and oscillator paths. */
	static EStoryViseme VisemeFromAmplitude(float Amplitude)
	{
		if (Amplitude > 0.66f)
		{
			return EStoryViseme::AI;
		}
		if (Amplitude > 0.33f)
		{
			return EStoryViseme::E;
		}
		if (Amplitude > 0.1f)
		{
			return EStoryViseme::Etc;
		}
		return EStoryViseme::Closed;
	}
}

void FStoryLipSyncDriver::Bind(UMaterialInstanceDynamic* InMID, const FStoryLipSyncSettings& InSettings)
{
	MID = InMID;
	Settings = InSettings;

	// A rebind means a different character; the previous one's mirrors are not ours to write to
	// any more. Whoever owns them re-registers after the rebind.
	ExtraTargets.Reset();

	// Seed off the instance name: two portraits on screen with the same material would otherwise
	// draw identical jitter and flap in perfect lockstep, which reads as a single puppet.
	const uint32 Seed = InMID ? GetTypeHash(InMID->GetFName()) : 0x9E3779B9u;
	Jitter.Initialize(static_cast<int32>(Seed));
	bJitterSeeded = true;

	if (!InMID)
	{
		UE_LOG(LogStory, Verbose, TEXT("LipSync driver bound to no material - the character will stay silent visually."));
	}

	ResetToRest();
}

void FStoryLipSyncDriver::AddExtraTarget(UMaterialInstanceDynamic* InMID)
{
	if (!InMID || InMID == MID.Get())
	{
		return;
	}

	ExtraTargets.AddUnique(InMID);

	// Straight to the current state rather than waiting for the next tick: a mirror registered
	// between lines would otherwise sit at whatever the material author left in the defaults.
	PushToMaterial(InMID);
}

void FStoryLipSyncDriver::ClearExtraTargets()
{
	ExtraTargets.Reset();
}

void FStoryLipSyncDriver::StartSpeaking()
{
	if (!bJitterSeeded)
	{
		// Bind() was skipped (texture-only portrait). Still give the stream a seed so the
		// oscillator path does not produce the exact same curve for every character.
		Jitter.Initialize(static_cast<int32>(FPlatformTime::Cycles()));
		bJitterSeeded = true;
	}

	bSpeaking = true;
	SpeakTime = 0.f;
	OscillatorPhase = 0.f;
	CurrentViseme = EStoryViseme::Closed;
	TargetOpen = 0.f;

	// A large value means "no envelope has ever arrived", which lets the oscillator fallback own
	// the mouth from frame one instead of waiting out the stall timeout in silence.
	TimeSinceEnvelope = 1000.f;

	// Push here as well as in Tick: the Speaking scalar has to be 1 on the very first frame of
	// the line, otherwise the material lags a frame behind the text.
	PushParameters();
}

void FStoryLipSyncDriver::StopSpeaking()
{
	bSpeaking = false;

	// CurrentOpen is deliberately left alone - Tick eases it shut at ReleaseSpeed, which is what
	// makes the mouth close naturally instead of snapping.
	TargetOpen = 0.f;

	// The slot may never tick again (line ended, widget removed), so the off state has to reach
	// the material right now or the portrait would be frozen mid-word.
	PushParameters();
}

void FStoryLipSyncDriver::SetActive(bool bInActive)
{
	if (bActive == bInActive)
	{
		return;
	}

	bActive = bInActive;
	PushParameters();
}

void FStoryLipSyncDriver::FeedCharacter(TCHAR Character)
{
	CurrentViseme = VisemeForCharacter(Character);

	const float Base = ApertureForViseme(CurrentViseme) * Settings.OpenGain;
	const float Flutter = Jitter.FRandRange(-1.f, 1.f) * Settings.Jitter;
	TargetOpen = FMath::Clamp(Base + Flutter, 0.f, 1.f);
}

void FStoryLipSyncDriver::FeedEnvelope(float Amplitude)
{
	const float Amp = FMath::Max(0.f, Amplitude);

	TimeSinceEnvelope = 0.f;

	// 1.6 because a cooked amplitude envelope rarely reaches 1.0 even on a shouted line.
	TargetOpen = FMath::Clamp(Amp * Settings.OpenGain * 1.6f, 0.f, 1.f);
	CurrentViseme = StoryLipSyncPrivate::VisemeFromAmplitude(Amp);
}

void FStoryLipSyncDriver::SetEmotion(float InEmotion)
{
	Emotion = InEmotion;
}

void FStoryLipSyncDriver::SetTint(const FLinearColor& InTint)
{
	// Stored only; the next Tick pushes it. Slots write this every frame, so an immediate push
	// here would double the parameter traffic for no visible gain.
	Tint = InTint;
}

void FStoryLipSyncDriver::Tick(float DeltaSeconds)
{
	const float Dt = FMath::Clamp(DeltaSeconds, 0.f, StoryLipSyncPrivate::MaxInterpStep);

	if (bSpeaking)
	{
		SpeakTime += Dt;
		TimeSinceEnvelope += Dt;

		// An AudioEnvelope character whose SoundWave was cooked without amplitude analysis never
		// gets a callback. Rather than showing a dead mouth, fall through to the oscillator.
		const bool bEnvelopeStalled = Settings.Mode == EStoryLipSyncMode::AudioEnvelope
			&& TimeSinceEnvelope > StoryLipSyncPrivate::EnvelopeStallSeconds;

		if (Settings.Mode == EStoryLipSyncMode::Oscillator || bEnvelopeStalled)
		{
			OscillatorPhase += Dt * FMath::Max(0.5f, Settings.OscillatorHz);

			// Rectified sine for the flap, plus a detuned second sine that swallows every few
			// flaps so the result does not read as a metronome.
			const float Primary = FMath::Abs(FMath::Sin(OscillatorPhase * UE_PI));
			const float Detune = FMath::Abs(FMath::Sin(OscillatorPhase * UE_PI * 0.37f + 1.1f));
			const float Shaped = Primary * (0.55f + 0.45f * Detune);

			const float Flutter = Jitter.FRandRange(-1.f, 1.f) * Settings.Jitter * 0.5f;
			TargetOpen = FMath::Clamp(Shaped * Settings.OpenGain + Flutter, 0.f, 1.f);
			CurrentViseme = StoryLipSyncPrivate::VisemeFromAmplitude(Shaped);
		}
		else if (Settings.Mode == EStoryLipSyncMode::TextDriven)
		{
			// Letters arrive in bursts and stop for punctuation pauses and at the end of a line.
			// Without a slow bleed the mouth would hang open on the last letter until the widget
			// gets around to calling StopSpeaking.
			TargetOpen = FMath::FInterpTo(TargetOpen, 0.f, Dt, 4.f);
		}

		if (Settings.Mode == EStoryLipSyncMode::None)
		{
			// Mode None still toggles Speaking, but the mouth must not move.
			TargetOpen = 0.f;
		}
	}
	else
	{
		TargetOpen = 0.f;
	}

	const bool bOpening = TargetOpen > CurrentOpen;
	const float Speed = FMath::Max(1.f, bOpening ? Settings.AttackSpeed : Settings.ReleaseSpeed);
	CurrentOpen = FMath::FInterpTo(CurrentOpen, TargetOpen, Dt, Speed);

	// FInterpTo never quite arrives; snap the tail so a resting portrait stops dirtying the MID
	// with values that are visually zero anyway.
	if (!bSpeaking && CurrentOpen < UE_KINDA_SMALL_NUMBER)
	{
		CurrentOpen = 0.f;
		CurrentViseme = EStoryViseme::Closed;
	}

	PushParameters();
}

void FStoryLipSyncDriver::ResetToRest()
{
	bSpeaking = false;
	bActive = false;
	TargetOpen = 0.f;
	CurrentOpen = 0.f;
	SpeakTime = 0.f;
	OscillatorPhase = 0.f;
	TimeSinceEnvelope = 1000.f;
	CurrentViseme = EStoryViseme::Closed;
	Emotion = 0.f;

	// Tint is intentionally kept: it describes the portrait, not the mouth, and clearing it here
	// would flash the character back to full brightness for a frame during teardown.

	PushParameters();
}

EStoryViseme FStoryLipSyncDriver::VisemeForCharacter(TCHAR Character)
{
	using namespace StoryLipSyncPrivate;

	TCHAR C = FChar::ToLower(Character);

	// FChar::ToLower is ASCII only (it is a branchless 'A'..'Z' fold), so the German uppercase
	// umlauts have to be folded by hand or they would all land in the Etc bucket.
	switch (C)
	{
	case CharUpperAUml: C = CharLowerAUml; break;
	case CharUpperOUml: C = CharLowerOUml; break;
	case CharUpperUUml: C = CharLowerUUml; break;
	default: break;
	}

	if (FChar::IsWhitespace(C))
	{
		return EStoryViseme::Closed;
	}

	switch (C)
	{
	case TEXT('a'):
	case TEXT('i'):
		return EStoryViseme::AI;

	case TEXT('e'):
	case CharLowerAUml:
		return EStoryViseme::E;

	case TEXT('o'):
	case CharLowerOUml:
		return EStoryViseme::O;

	case TEXT('u'):
	case TEXT('w'):
	case TEXT('q'):
	case CharLowerUUml:
		return EStoryViseme::U;

	case TEXT('m'):
	case TEXT('b'):
	case TEXT('p'):
		return EStoryViseme::MBP;

	case TEXT('f'):
	case TEXT('v'):
		return EStoryViseme::FV;

	case TEXT('l'):
		return EStoryViseme::L;

	// Punctuation is where a speaker actually shuts their mouth, so it doubles as the rest pose.
	case TEXT('.'):
	case TEXT(','):
	case TEXT('!'):
	case TEXT('?'):
	case TEXT(';'):
	case TEXT(':'):
	case TEXT('-'):
	case TEXT('"'):
		return EStoryViseme::Closed;

	case CharSharpS:
		return EStoryViseme::Etc;

	default:
		return EStoryViseme::Etc;
	}
}

float FStoryLipSyncDriver::ApertureForViseme(EStoryViseme Viseme)
{
	switch (Viseme)
	{
	case EStoryViseme::Closed:	return 0.f;
	case EStoryViseme::MBP:		return 0.05f;
	case EStoryViseme::AI:		return 0.95f;
	case EStoryViseme::E:		return 0.62f;
	case EStoryViseme::O:		return 0.8f;
	case EStoryViseme::U:		return 0.42f;
	case EStoryViseme::FV:		return 0.3f;
	case EStoryViseme::L:		return 0.5f;
	case EStoryViseme::Etc:		return 0.38f;
	default:					return 0.f;
	}
}

void FStoryLipSyncDriver::PushParameters()
{
	// The portrait may be texture-only, or the widget may already be torn down. Both are normal -
	// the driver keeps running so the state is correct if a MID is bound later.
	PushToMaterial(MID.Get());

	if (ExtraTargets.Num() == 0)
	{
		return;
	}

	// Reverse walk so a mirror whose actor has gone can be dropped in place rather than leaving a
	// dead entry to be resolved every single frame for the rest of the scene.
	for (int32 Index = ExtraTargets.Num() - 1; Index >= 0; --Index)
	{
		UMaterialInstanceDynamic* Extra = ExtraTargets[Index].Get();
		if (!Extra)
		{
			ExtraTargets.RemoveAtSwap(Index);
			continue;
		}

		PushToMaterial(Extra);
	}
}

void FStoryLipSyncDriver::PushToMaterial(UMaterialInstanceDynamic* Material) const
{
	if (!Material)
	{
		return;
	}

	// Writing a parameter the material never declared is a no-op inside the MID. That is exactly
	// what makes the optional-name design work, so no name validation happens here.
	if (!Settings.SpeakingParam.IsNone())
	{
		Material->SetScalarParameterValue(Settings.SpeakingParam, bSpeaking ? 1.f : 0.f);
	}
	if (!Settings.MouthOpenParam.IsNone())
	{
		Material->SetScalarParameterValue(Settings.MouthOpenParam, CurrentOpen);
	}
	if (!Settings.VisemeParam.IsNone())
	{
		Material->SetScalarParameterValue(Settings.VisemeParam, static_cast<float>(CurrentViseme));
	}
	if (!Settings.SpeakTimeParam.IsNone())
	{
		Material->SetScalarParameterValue(Settings.SpeakTimeParam, SpeakTime);
	}
	if (!Settings.ActiveParam.IsNone())
	{
		Material->SetScalarParameterValue(Settings.ActiveParam, bActive ? 1.f : 0.f);
	}
	if (!Settings.EmotionParam.IsNone())
	{
		Material->SetScalarParameterValue(Settings.EmotionParam, Emotion);
	}
	if (!Settings.TintParam.IsNone())
	{
		Material->SetVectorParameterValue(Settings.TintParam, Tint);
	}
}
