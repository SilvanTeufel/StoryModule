// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "AnimNodes/AnimNode_Slot.h"
#include "Animation/AnimInstance.h"
#include "Animation/AnimInstanceProxy.h"
#include "Animation/AnimNode_SequencePlayer.h"
#include "StoryAvatarAnimInstance.generated.h"

class UAnimSequenceBase;

/**
 * The proxy that runs the graph on the worker threads.
 *
 * It owns nothing: the two nodes live on the anim instance as UPROPERTYs and the proxy holds bare
 * pointers to them. That is not a style choice - a proxy is a heap struct the garbage collector
 * never walks, so a node holding an animation reference from in here would be invisible to it. This
 * is the same shape Epic's own native anim instances use.
 *
 * The graph is a slot fed by an idle:
 *
 *   FAnimNode_SequencePlayer_Standalone (idle, looping)  ->  FAnimNode_Slot ("StorySpeak")  ->  out
 *
 * and it is handed to the engine through GetCustomRootNode, which is the entire mechanism for
 * running an anim graph without an Anim Blueprint. Evaluate() is deliberately NOT overridden:
 * the base implementation returning false is what makes the engine walk that root node.
 */
USTRUCT()
struct FStoryAvatarAnimProxy : public FAnimInstanceProxy
{
	GENERATED_BODY()

	FStoryAvatarAnimProxy() = default;

	FStoryAvatarAnimProxy(UAnimInstance* InAnimInstance, FAnimNode_SequencePlayer_Standalone* InIdlePlayer,
		FAnimNode_Slot* InSpeakSlot)
		: FAnimInstanceProxy(InAnimInstance)
		, IdlePlayer(InIdlePlayer)
		, SpeakSlot(InSpeakSlot)
	{
	}

protected:
	virtual void Initialize(UAnimInstance* InAnimInstance) override;

	/** Game thread. Reads the instance and parks the result for Update to apply. */
	virtual void PreUpdate(UAnimInstance* InAnimInstance, float DeltaSeconds) override;

	/** Worker thread, before the node graph is updated. Where the parked values reach the node. */
	virtual void Update(float DeltaSeconds) override;

	virtual FAnimNode_Base* GetCustomRootNode() override;
	virtual void GetCustomNodes(TArray<FAnimNode_Base*>& OutNodes) override;

private:
	FAnimNode_SequencePlayer_Standalone* IdlePlayer = nullptr;
	FAnimNode_Slot* SpeakSlot = nullptr;

	/** Handed over on the game thread in PreUpdate, consumed on the worker in Update. */
	UAnimSequenceBase* PendingIdle = nullptr;
	float PendingIdlePlayRate = 1.f;
};

/**
 * Gives an avatar's skeletal mesh a talking pose without asking the project for an Anim Blueprint.
 *
 * The point of it is the transition. The single-node player a mesh gets from PlayAnimation() has no
 * cross-fade at all - swapping the idle for a talk animation is a one-frame pop, and coming back out
 * of it is another - so speaking is played as a dynamic montage into a slot instead. That hands both
 * blends to the engine's montage code: the talk animation eases in over the idle, and when the line
 * ends the montage blends out and what is left underneath is the idle, still running, still in
 * phase. Nothing here references content, so it works with any skeleton.
 *
 * A mesh whose project already gives it an Anim Blueprint keeps it; AStoryAvatarActor only installs
 * this when nothing else is driving the mesh.
 */
UCLASS(NotBlueprintable)
class STORYMODULE_API UStoryAvatarAnimInstance : public UAnimInstance
{
	GENERATED_BODY()

public:
	/** Slot the speaking animation is played into. Must match the slot node's name exactly. */
	static const FName SpeakSlotName;

	/** The pose the character holds between lines. Reaches the node on the next update. */
	UFUNCTION(BlueprintCallable, Category = "Story|Avatar")
	void SetIdleAnimation(UAnimSequenceBase* InIdle, float InPlayRate = 1.f);

	/** Blend a talking animation in over the idle and hold it there until StopSpeaking. */
	UFUNCTION(BlueprintCallable, Category = "Story|Avatar")
	void StartSpeaking(UAnimSequenceBase* InSpeakAnimation, float BlendInSeconds, float BlendOutSeconds, float InPlayRate = 1.f);

	/** Blend back out to the idle. Safe to call when nothing is playing. */
	UFUNCTION(BlueprintCallable, Category = "Story|Avatar")
	void StopSpeaking(float BlendOutSeconds);

	UFUNCTION(BlueprintPure, Category = "Story|Avatar")
	UAnimSequenceBase* GetIdleAnimation() const { return IdleAnimation; }

	float GetIdlePlayRate() const { return IdlePlayRate; }

protected:
	virtual FAnimInstanceProxy* CreateAnimInstanceProxy() override;
	virtual void DestroyAnimInstanceProxy(FAnimInstanceProxy* InProxy) override;

	/**
	 * The graph's nodes. They live here rather than in the proxy because this is the only one of the
	 * two the garbage collector walks - the animation references they hold have to be reachable.
	 */
	UPROPERTY(Transient)
	FAnimNode_SequencePlayer_Standalone IdlePlayer;

	UPROPERTY(Transient)
	FAnimNode_Slot SpeakSlot;

private:
	/** Drops the handle when anything takes our montage off the slot - montages stop by group. */
	UFUNCTION()
	void HandleSpeakMontageBlendingOut(UAnimMontage* Montage, bool bInterrupted);

	UPROPERTY(Transient)
	TObjectPtr<UAnimSequenceBase> IdleAnimation = nullptr;

	float IdlePlayRate = 1.f;

	/** The montage currently occupying the speak slot, so stopping hits the right one. */
	UPROPERTY(Transient)
	TObjectPtr<UAnimMontage> ActiveSpeakMontage = nullptr;
};
