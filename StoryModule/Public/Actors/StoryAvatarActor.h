// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Actor.h"
// EAnimationMode lives here and nowhere else, and PreviousAnimationMode below needs it by value.
// A project build hides the omission - adaptive unity pulls the header in through a neighbouring
// translation unit - and a standalone plugin build then fails on it. Include what you use.
#include "Components/SkeletalMeshComponent.h"
#include "Data/StoryTypes.h"
#include "Data/StoryStageTypes.h"
#include "StoryAvatarActor.generated.h"

class UMaterialInstanceDynamic;
class USkeletalMeshComponent;
class USoundAttenuation;
class UStaticMeshComponent;
class UStoryCharacterSlotWidget;
class UWidgetComponent;

/**
 * One character of a conversation, standing in the level instead of in the dialogue widget.
 *
 * Drop one per speaker, set its SpeakerId to a row of DT_StoryCharacters, and the next scene that
 * character appears in is presented here rather than as an on-screen portrait. The dialogue text,
 * the choice buttons and the minigames stay on the viewport either way - only the face moves into
 * the world.
 *
 * Three presentations, freely mixed, per avatar and between avatars:
 *   - **Portrait widget** - a UWidgetComponent hosting a UStoryCharacterSlotWidget, so the existing
 *     lip-sync portrait material works unchanged. This is the "avatar image placed in the room".
 *   - **Screen mesh** - a prop whose material mirrors the same lip-sync parameters, for a face on a
 *     monitor or a hologram plinth. Needs a Surface-domain copy of the portrait material; the
 *     widget path is the one that takes the UI-domain original.
 *   - **Skeletal mesh** - a real character that idles and switches to a talk animation while it
 *     speaks, optionally with the mouth aperture driven into a morph target.
 *
 * A speaker with no avatar in the level keeps its on-screen portrait, which is what lets a
 * conversation put one character on a screen and another one physically in the room.
 *
 * Purely presentational and therefore purely local: the actor is never spawned or replicated by
 * the plugin, it is placed by a designer and exists identically on every machine.
 */
UCLASS(Blueprintable, ClassGroup = "Story", meta = (DisplayName = "Story Avatar"))
class STORYMODULE_API AStoryAvatarActor : public AActor
{
	GENERATED_BODY()

public:
	AStoryAvatarActor();

	virtual void BeginPlay() override;
	virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;
	virtual void Tick(float DeltaSeconds) override;

	/** Row name in the character table this avatar stands in for. None makes it inert. */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Story|Avatar")
	FName SpeakerId;

	// -- Runtime API ---------------------------------------------------------------------------

	/**
	 * The slot widget this avatar hosts. The dialogue widget drives it exactly like an on-screen
	 * portrait - typewriter, lip sync, blips, voice-over - which is what keeps the playback loop
	 * free of any knowledge that a level actor is involved.
	 *
	 * Null when the avatar shows no portrait: a skeletal-mesh-only avatar still needs a slot for the
	 * voice and the mouth, so one is created without ever being parented to the widget component.
	 */
	UFUNCTION(BlueprintPure, Category = "Story|Avatar")
	UStoryCharacterSlotWidget* GetSlotWidget() const { return SlotWidget; }

	/**
	 * Take part in the scene that is starting: instance the portrait material, mirror it onto the
	 * screen prop, spatialise the voice and drop into the idle animation. Idempotent, so a scene
	 * that re-prepares its slots does not restart anything.
	 */
	void EnterScene(const FStoryCharacterRow& InCharacterRow);

	/** The scene is over (or this character is not in the next one). Silences and resets the avatar. */
	void LeaveScene();

	UFUNCTION(BlueprintPure, Category = "Story|Avatar")
	bool IsInScene() const { return bInScene; }

	/** True while this character is producing words. Read it from an Anim Blueprint on the mesh. */
	UFUNCTION(BlueprintPure, Category = "Story|Avatar")
	bool IsSpeaking() const { return bSpeaking; }

	/** The current line's EmotionValue, for an Anim Blueprint that wants to lean on it. */
	UFUNCTION(BlueprintPure, Category = "Story|Avatar")
	float GetEmotionValue() const;

	/** Smoothed mouth aperture 0..1, for an Anim Blueprint driving its own mouth rig. */
	UFUNCTION(BlueprintPure, Category = "Story|Avatar")
	float GetMouthOpen() const;

	/**
	 * What the story camera aims at: the focus socket on the mesh when it exists, otherwise the
	 * FocusPoint component. Never the actor origin - a character's feet are not what a camera
	 * should centre on.
	 */
	UFUNCTION(BlueprintPure, Category = "Story|Avatar")
	FVector GetFocusLocation() const;

	// -- BP hooks ------------------------------------------------------------------------------

	UFUNCTION(BlueprintImplementableEvent, Category = "Story|Avatar")
	void OnAvatarSpeakingChanged(bool bIsSpeaking);

	UFUNCTION(BlueprintImplementableEvent, Category = "Story|Avatar")
	void OnAvatarSceneChanged(bool bNowInScene);

protected:
	// -- Components ----------------------------------------------------------------------------

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Story|Avatar")
	TObjectPtr<USceneComponent> AvatarRoot;

	/** Hosts the portrait slot widget in world space. Leave its Draw Size alone unless you know why. */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Story|Avatar")
	TObjectPtr<UWidgetComponent> PortraitWidget;

	/** Optional character body. No mesh means the avatar is a portrait only. */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Story|Avatar")
	TObjectPtr<USkeletalMeshComponent> CharacterMesh;

	/** Optional prop whose material mirrors the lip sync. See ScreenMaterialSlot. */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Story|Avatar")
	TObjectPtr<UStaticMeshComponent> ScreenMesh;

	/** Where the story camera looks when this character talks. Move it to head height. */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Story|Avatar")
	TObjectPtr<USceneComponent> FocusPoint;

	// -- Presentation --------------------------------------------------------------------------

	/** Show the portrait widget at all. Off leaves a mesh-only avatar that still speaks. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Avatar|Portrait")
	bool bShowPortrait = true;

	/** Slot widget class. Empty falls back to the project setting, then to the built-in one. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Avatar|Portrait")
	TSubclassOf<UStoryCharacterSlotWidget> PortraitWidgetClass;

	/**
	 * Show the character's name under the face on the world portrait.
	 *
	 * Off by default, and the face is what grows into the space: the name is already on the dialogue
	 * box the player is reading, and a label on a panel three metres away is unreadable anyway.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Avatar|Portrait")
	bool bShowNameOnPortrait = false;

	/**
	 * Hide the portrait (and the screen prop) while no scene is running. A talking head hanging in
	 * an empty room between conversations is rarely the intent, but a permanent monitor is - hence
	 * the switch rather than a rule.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Avatar|Portrait")
	bool bHidePortraitOutsideScenes = true;

	/**
	 * Material slot on ScreenMesh that mirrors the lip sync. -1 leaves the prop alone.
	 *
	 * The character row's PortraitMaterial is a User Interface domain material and cannot be put on
	 * a mesh; supply a Surface-domain copy with the same parameter names in ScreenMaterialOverride.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Avatar|Portrait", meta = (ClampMin = "-1", ClampMax = "16"))
	int32 ScreenMaterialSlot = -1;

	/** Surface-domain stand-in for the portrait material, instanced onto ScreenMaterialSlot. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Avatar|Portrait")
	TObjectPtr<UMaterialInterface> ScreenMaterialOverride = nullptr;

	// -- Animation -----------------------------------------------------------------------------

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Avatar|Animation")
	FStoryAvatarAnimSettings Animation;

	/**
	 * Use the plugin's own animation instance, which blends the talking animation over a running
	 * idle instead of cutting between the two.
	 *
	 * Needs an IdleAnim to blend from, and yields to a blend space and to any Anim Blueprint the
	 * mesh already has. Turn it off to go back to the plain single-node swap.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Avatar|Animation")
	bool bUseBlendedAnimation = true;

	/**
	 * Take over a mesh that already has an animation asset assigned in its details panel.
	 *
	 * Off by default: an authored ambient loop is somebody's deliberate choice, and silently
	 * replacing it the first time the character speaks would leave it replaced for good. An Anim
	 * Blueprint is never taken over, whatever this says.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Avatar|Animation")
	bool bOverrideAuthoredAnimation = false;

	/**
	 * Morph target fed with the lip-sync aperture while this character talks. None disables it.
	 * A name the mesh does not have costs nothing, so a shared avatar BP can name one speculatively.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Avatar|Animation")
	FName MouthMorphTarget;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Avatar|Animation", meta = (ClampMin = "0.0", ClampMax = "4.0"))
	float MouthMorphScale = 1.f;

	/**
	 * Keeps an unanimated mesh alive: a slow breath and sway, and a stronger motion while the
	 * character speaks.
	 *
	 * This exists because a dialogue plugin should not require the customer to supply animation
	 * assets before a character stops looking like a statue. It is deliberately a **fallback** -
	 * it only runs when nothing else drives the mesh (no idle animation, no Anim Blueprint), so
	 * authored animation is never fought over.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Avatar|Animation")
	bool bProceduralMotionWhenUnanimated = true;

	/** Centimetres of breathing rise and degrees of sway while idle. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Avatar|Animation", meta = (ClampMin = "0.0", ClampMax = "10.0"))
	float IdleMotionAmount = 1.0f;

	/** How much more moves while speaking. 1 = same as idle. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Avatar|Animation", meta = (ClampMin = "1.0", ClampMax = "8.0"))
	float SpeakMotionAmount = 3.2f;

	/** Bone/socket the camera centres on. Falls back to the FocusPoint component when missing. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Avatar|Animation")
	FName FocusSocket = TEXT("head");

	// -- Voice ---------------------------------------------------------------------------------

	/**
	 * Play this character's voice-over at the avatar instead of flat in 2D. Off is the right choice
	 * for a portrait that represents a voice on a radio rather than a body in the room.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Avatar|Voice")
	bool bSpatialiseVoice = true;

	/** Optional attenuation for the spatialised voice. None uses whatever the sound asset carries. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Avatar|Voice", meta = (EditCondition = "bSpatialiseVoice"))
	TObjectPtr<USoundAttenuation> VoiceAttenuation = nullptr;

	// -- Misc ----------------------------------------------------------------------------------

	/**
	 * Keep ticking while the game is paused. A scene that pauses the world would otherwise freeze
	 * the avatar's mouth and animation on the frame the pause landed.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Avatar")
	bool bTickWhenPaused = true;

private:
	/** Bound to the slot; turns "this character is talking" into animation and BP events. */
	UFUNCTION()
	void HandleSlotSpeakingChanged(bool bIsSpeaking);

	/** Creates the slot widget on demand and parents it to the widget component when it is shown. */
	UStoryCharacterSlotWidget* EnsureSlotWidget();

	/** Instances ScreenMaterialOverride onto ScreenMesh and registers it as a lip-sync mirror. */
	void ApplyScreenMaterial();

	/** Idle/speak driving. Leaves a mesh running somebody else's anim graph completely alone. */
	void ApplyAnimation(bool bIsSpeaking);

	/** True when the mesh runs an Anim Blueprint or a custom mode that is not ours to touch. */
	bool IsDrivenByForeignAnimGraph() const;

	/** Installs the plugin's blended anim instance on the mesh, once. */
	class UStoryAvatarAnimInstance* EnsureStoryAnimInstance();

	void SetPresentationVisible(bool bVisible);

	UPROPERTY(Transient)
	TObjectPtr<UStoryCharacterSlotWidget> SlotWidget = nullptr;

	UPROPERTY(Transient)
	TObjectPtr<UMaterialInstanceDynamic> ScreenMID = nullptr;

	bool bInScene = false;
	bool bSpeaking = false;

	/** Smoothed 0..1 idle-to-speak position, only used when Animation.SpeakBlendSpace is set. */
	float BlendSpaceAlpha = 0.f;

	/**
	 * Where the mesh sits before the procedural motion offsets it, captured once.
	 *
	 * Caching matters: offsetting a transform that already carries last frame's offset drifts the
	 * character across the room over a long scene.
	 */
	bool bMeshRestCaptured = false;
	FVector MeshRestLocation = FVector::ZeroVector;
	FRotator MeshRestRotation = FRotator::ZeroRotator;
	float ProceduralPhase = 0.f;
	float ProceduralSpeakBlend = 0.f;

	/** Breath and sway for a mesh nothing else animates. Returns false when something else drives it. */
	bool TickProceduralMotion(float DeltaSeconds);

	/** What the mesh was running before the plugin's anim instance was installed, so it can go back. */
	bool bAnimationModeCaptured = false;
	TEnumAsByte<EAnimationMode::Type> PreviousAnimationMode = EAnimationMode::AnimationSingleNode;

	UPROPERTY(Transient)
	TObjectPtr<UClass> PreviousAnimClass = nullptr;

	/** Index into Animation.SpeakAnims, advanced per line so a long scene does not loop one take. */
	int32 SpeakAnimCursor = 0;
};
