// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#include "Animation/StoryAvatarAnimInstance.h"

#include "Animation/AnimMontage.h"
#include "Animation/AnimSequenceBase.h"
#include "StoryLog.h"

namespace StoryAvatarAnimLocal
{
	/**
	 * A dynamic montage is a fixed number of looped segments, not an endless one: LoopCount is a
	 * literal repeat count and 0 would build a montage of zero length, which never plays at all.
	 * "For as long as the line lasts" is therefore expressed as a number no line can reach - a two
	 * second talk cycle repeated this often runs for weeks - and StopSpeaking ends it.
	 */
	constexpr int32 SpeakLoopCount = 999999;
}

const FName UStoryAvatarAnimInstance::SpeakSlotName(TEXT("StorySpeak"));

// ---------------------------------------------------------------------------------------------
// Proxy
// ---------------------------------------------------------------------------------------------

void FStoryAvatarAnimProxy::Initialize(UAnimInstance* InAnimInstance)
{
	FAnimInstanceProxy::Initialize(InAnimInstance);

	if (!IdlePlayer || !SpeakSlot)
	{
		return;
	}

	// Wired before the engine walks the graph. Initialize runs two steps ahead of
	// InitializeRootNode, and the slot registers its name with the instance from its own
	// Initialize_AnyThread - so the name has to be right by now or the montage will play into
	// nothing, tick, fire its notifies and never render a single frame.
	SpeakSlot->SlotName = UStoryAvatarAnimInstance::SpeakSlotName;
	SpeakSlot->Source.SetLinkNode(IdlePlayer);

	IdlePlayer->SetLoopAnimation(true);
}

void FStoryAvatarAnimProxy::PreUpdate(UAnimInstance* InAnimInstance, float DeltaSeconds)
{
	FAnimInstanceProxy::PreUpdate(InAnimInstance, DeltaSeconds);

	// The game thread half. Reading the anim instance from Update or Evaluate would be racing the
	// worker threads, so everything crosses here and is parked.
	if (const UStoryAvatarAnimInstance* Owner = Cast<UStoryAvatarAnimInstance>(InAnimInstance))
	{
		PendingIdle = Owner->GetIdleAnimation();
		PendingIdlePlayRate = Owner->GetIdlePlayRate();
	}
}

void FStoryAvatarAnimProxy::Update(float DeltaSeconds)
{
	FAnimInstanceProxy::Update(DeltaSeconds);

	if (!IdlePlayer)
	{
		return;
	}

	if (IdlePlayer->GetSequence() != PendingIdle)
	{
		IdlePlayer->SetSequence(PendingIdle);

		// The old play head is only clamped, not reset, so a new idle would otherwise start
		// somewhere in the middle of itself.
		IdlePlayer->SetAccumulatedTime(0.f);
	}

	IdlePlayer->SetPlayRate(PendingIdlePlayRate);
}

FAnimNode_Base* FStoryAvatarAnimProxy::GetCustomRootNode()
{
	// This is the whole mechanism: with no Anim Blueprint class, the proxy takes its root node from
	// here and everything downstream - initialize, cache bones, update, evaluate - just works.
	return SpeakSlot;
}

void FStoryAvatarAnimProxy::GetCustomNodes(TArray<FAnimNode_Base*>& OutNodes)
{
	if (SpeakSlot)
	{
		OutNodes.Add(SpeakSlot);
	}

	if (IdlePlayer)
	{
		OutNodes.Add(IdlePlayer);
	}
}

// ---------------------------------------------------------------------------------------------
// Instance
// ---------------------------------------------------------------------------------------------

FAnimInstanceProxy* UStoryAvatarAnimInstance::CreateAnimInstanceProxy()
{
	return new FStoryAvatarAnimProxy(this, &IdlePlayer, &SpeakSlot);
}

void UStoryAvatarAnimInstance::DestroyAnimInstanceProxy(FAnimInstanceProxy* InProxy)
{
	delete InProxy;
}

void UStoryAvatarAnimInstance::SetIdleAnimation(UAnimSequenceBase* InIdle, float InPlayRate)
{
	IdleAnimation = InIdle;
	IdlePlayRate = FMath::Max(0.05f, InPlayRate);
}

void UStoryAvatarAnimInstance::StartSpeaking(UAnimSequenceBase* InSpeakAnimation, float BlendInSeconds,
	float BlendOutSeconds, float InPlayRate)
{
	if (!InSpeakAnimation)
	{
		// Nothing authored for talking. The idle keeps running, which is a great deal better than
		// snapping the character to its reference pose for the length of the line.
		return;
	}

	// Retriggering is safe by construction: Montage_Play stops whatever else is in the group using
	// the new montage's blend-in, so a second line blends between talk takes instead of cutting.
	// The handle has to follow it though, or StopSpeaking would be aiming at a montage that already
	// lost the slot and the new one would run on past the end of the line.
	ActiveSpeakMontage = PlaySlotAnimationAsDynamicMontage(
		InSpeakAnimation,
		SpeakSlotName,
		FMath::Max(0.f, BlendInSeconds),
		FMath::Max(0.f, BlendOutSeconds),
		FMath::Max(0.05f, InPlayRate),
		StoryAvatarAnimLocal::SpeakLoopCount);

	if (!ActiveSpeakMontage)
	{
		UE_LOG(LogStory, Verbose,
			TEXT("StoryAvatarAnimInstance: '%s' could not be played on slot '%s'."),
			*InSpeakAnimation->GetName(), *SpeakSlotName.ToString());
		return;
	}

	// Montages are stopped by group, not by slot, so anything else the game plays on this mesh can
	// take our montage away without telling us. Without this the handle would outlive the montage
	// and StopSpeaking would blend out nothing while the character held the other pose.
	if (!OnMontageBlendingOut.IsAlreadyBound(this, &UStoryAvatarAnimInstance::HandleSpeakMontageBlendingOut))
	{
		OnMontageBlendingOut.AddDynamic(this, &UStoryAvatarAnimInstance::HandleSpeakMontageBlendingOut);
	}
}

void UStoryAvatarAnimInstance::HandleSpeakMontageBlendingOut(UAnimMontage* Montage, bool bInterrupted)
{
	if (Montage && Montage == ActiveSpeakMontage)
	{
		ActiveSpeakMontage = nullptr;
	}
}

void UStoryAvatarAnimInstance::StopSpeaking(float BlendOutSeconds)
{
	if (!ActiveSpeakMontage)
	{
		// Nothing of ours is playing. Stopping without naming a montage would stop every montage on
		// the instance, which is not ours to do.
		return;
	}

	// The blend out is the whole point: the montage fades and the idle underneath - which never
	// stopped running - is what is left.
	Montage_Stop(FMath::Max(0.f, BlendOutSeconds), ActiveSpeakMontage);
	ActiveSpeakMontage = nullptr;
}
