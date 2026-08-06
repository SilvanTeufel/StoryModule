// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "StoryStageTypes.generated.h"

class UAnimSequence;
class UBlendSpace;

/**
 * Types for the "stage": conversations whose characters stand in the level rather than in the
 * dialogue widget. Kept out of StoryTypes.h so the presentation half of the plugin can be read
 * on its own; StoryTypes.h includes this file, not the other way round.
 */

// ---------------------------------------------------------------------------------------------
// Camera
// ---------------------------------------------------------------------------------------------

/** How the story camera decides that the speaker is framed well enough to stop panning. */
UENUM(BlueprintType)
enum class EStoryCameraAimStop : uint8
{
	/**
	 * Angle between the camera's forward vector and the direction to the speaker.
	 * Resolution and FOV independent, which makes it the safe default.
	 */
	Angle			UMETA(DisplayName = "Angle (degrees)"),

	/**
	 * How far off centre the speaker sits on screen, as a fraction of half the viewport
	 * (0 is dead centre, 1 is the edge). What "clearly centred" actually looks like, at the price
	 * of depending on the current FOV and aspect ratio.
	 */
	ViewportFraction	UMETA(DisplayName = "Viewport fraction (0 = centre, 1 = edge)")
};

/**
 * How the story camera behaves while a scene is on screen.
 *
 * The model is a dolly and a pan, not a shot list: the camera keeps whatever framing the level
 * gave it and only closes the gap to whoever is talking. It stops moving once it is within
 * StopDistance and stops turning once the speaker is centred to within the aim threshold, which
 * is what keeps a conversation between characters standing close together from turning into a
 * constant slow crawl.
 *
 * Every threshold has a hysteresis partner. Without one, a camera parked exactly on the edge of
 * a dead zone starts and stops every other frame, and that reads as a stutter rather than as
 * "it has arrived".
 */
USTRUCT(BlueprintType)
struct STORYMODULE_API FStoryCameraSettings
{
	GENERATED_BODY()

	/**
	 * Take over the player's camera for the duration of the scene. Off by default: a plugin that
	 * grabs the view target of a game it knows nothing about is not something to opt out of.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Camera")
	bool bEnabled = false;

	/** Seconds spent blending from the game's camera to the story camera. 0 cuts. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Camera", meta = (ClampMin = "0.0", ClampMax = "10.0"))
	float BlendInSeconds = 0.8f;

	/** Seconds spent blending back when the scene ends. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Camera", meta = (ClampMin = "0.0", ClampMax = "10.0"))
	float BlendOutSeconds = 0.8f;

	// -- Dolly ---------------------------------------------------------------------------------

	/** Move towards the speaker at all. Off leaves a camera that only ever turns on the spot. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Camera|Move")
	bool bMoveToSpeaker = true;

	/** Stop closing in once the speaker is this close, in cm. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Camera|Move", meta = (ClampMin = "10.0", ClampMax = "20000.0", EditCondition = "bMoveToSpeaker"))
	float StopDistance = 320.f;

	/**
	 * How much further than StopDistance the speaker has to be before the camera starts moving
	 * again. Only the restart is delayed; the stop still happens at StopDistance.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Camera|Move", meta = (ClampMin = "0.0", ClampMax = "5000.0", EditCondition = "bMoveToSpeaker"))
	float DistanceHysteresis = 60.f;

	/** Interp speed towards the target distance. Higher arrives sooner and feels more mechanical. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Camera|Move", meta = (ClampMin = "0.1", ClampMax = "20.0", EditCondition = "bMoveToSpeaker"))
	float MoveInterpSpeed = 1.6f;

	/** Hard cap in cm/s, so a speaker on the far side of the level does not produce a rocket. 0 is uncapped. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Camera|Move", meta = (ClampMin = "0.0", ClampMax = "100000.0", EditCondition = "bMoveToSpeaker"))
	float MaxMoveSpeed = 1200.f;

	/**
	 * Back off when the camera ends up closer than StopDistance - a character walking into the lens,
	 * or a stage laid out tighter than the setting. Off by default because "stop when you are close
	 * enough" is the asked-for behaviour and retreating from a speaker reads as flinching.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Camera|Move", meta = (EditCondition = "bMoveToSpeaker"))
	bool bAllowRetreat = false;

	/**
	 * Stop the dolly at the first thing standing between the camera and the speaker, rather than
	 * travelling through it. Off by default: it costs a sweep per frame, and a stage laid out for a
	 * conversation usually has nothing in the shot to begin with. Turn it on for a scene that can
	 * be triggered from an arbitrary side.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Camera|Move", meta = (EditCondition = "bMoveToSpeaker"))
	bool bAvoidGeometry = false;

	/** Radius of the sweep used by bAvoidGeometry, in cm. Roughly the near plane's footprint. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Camera|Move", meta = (ClampMin = "1.0", ClampMax = "200.0", EditCondition = "bMoveToSpeaker && bAvoidGeometry"))
	float GeometryProbeRadius = 24.f;

	// -- Pan -----------------------------------------------------------------------------------

	/** Turn towards the speaker at all. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Camera|Aim")
	bool bAimAtSpeaker = true;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Camera|Aim", meta = (EditCondition = "bAimAtSpeaker"))
	EStoryCameraAimStop AimStopMode = EStoryCameraAimStop::Angle;

	/** Angle mode: stop panning once the speaker is within this many degrees of the view centre. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Camera|Aim", meta = (ClampMin = "0.0", ClampMax = "90.0", EditCondition = "bAimAtSpeaker && AimStopMode == EStoryCameraAimStop::Angle"))
	float StopAngleDegrees = 4.f;

	/** Angle mode: extra degrees the speaker has to drift before the camera starts turning again. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Camera|Aim", meta = (ClampMin = "0.0", ClampMax = "45.0", EditCondition = "bAimAtSpeaker && AimStopMode == EStoryCameraAimStop::Angle"))
	float AngleHysteresisDegrees = 2.5f;

	/** Viewport mode: stop once the speaker is within this fraction of half the screen from the centre. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Camera|Aim", meta = (ClampMin = "0.0", ClampMax = "1.0", EditCondition = "bAimAtSpeaker && AimStopMode == EStoryCameraAimStop::ViewportFraction"))
	float ViewportCentreTolerance = 0.12f;

	/** Viewport mode: extra fraction the speaker has to drift before the camera starts turning again. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Camera|Aim", meta = (ClampMin = "0.0", ClampMax = "1.0", EditCondition = "bAimAtSpeaker && AimStopMode == EStoryCameraAimStop::ViewportFraction"))
	float ViewportHysteresis = 0.06f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Camera|Aim", meta = (ClampMin = "0.1", ClampMax = "30.0", EditCondition = "bAimAtSpeaker"))
	float RotationInterpSpeed = 3.2f;

	/** Hard cap in degrees/s. 0 is uncapped. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Camera|Aim", meta = (ClampMin = "0.0", ClampMax = "3600.0", EditCondition = "bAimAtSpeaker"))
	float MaxRotationSpeed = 180.f;

	/** Keep the camera level. Rolled story cameras are almost always an accident. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Camera|Aim", meta = (EditCondition = "bAimAtSpeaker"))
	bool bKeepLevel = true;

	// -- Idle motion ---------------------------------------------------------------------------

	/**
	 * Never-quite-still handheld motion on top of the rig, so a camera sitting in its dead zone
	 * still breathes. Applied after the dead-zone test, never before: a sway that fed back into
	 * the aim error would keep re-triggering the pan it caused.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Camera|Sway")
	bool bIdleSway = true;

	/** Positional wobble in cm. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Camera|Sway", meta = (ClampMin = "0.0", ClampMax = "200.0", EditCondition = "bIdleSway"))
	float SwayLocationAmplitude = 3.5f;

	/** Rotational wobble in degrees. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Camera|Sway", meta = (ClampMin = "0.0", ClampMax = "20.0", EditCondition = "bIdleSway"))
	float SwayRotationAmplitude = 0.35f;

	/** Wobbles per second. Below ~0.5 reads as a slow drift, above ~2 as a nervous operator. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Camera|Sway", meta = (ClampMin = "0.01", ClampMax = "10.0", EditCondition = "bIdleSway"))
	float SwayFrequency = 0.3f;

	/**
	 * Scales the sway down while the rig is actually travelling, so the handheld noise does not
	 * fight a deliberate move. 1 keeps it at full strength throughout.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Camera|Sway", meta = (ClampMin = "0.0", ClampMax = "1.0", EditCondition = "bIdleSway"))
	float SwayWhileMoving = 0.35f;

	// -- Mouse deflection ------------------------------------------------------------------------

	/**
	 * Let the player push the shot around with the mouse without ever taking the camera away from
	 * the conversation: moving the mouse deflects the aim by a clamped angle, and once the mouse
	 * goes quiet the deflection eases back to nothing and the guided framing is what remains.
	 *
	 * Like the sway, this is applied on top of the rig rather than into it. A deflection that fed
	 * back into the aim error would have the camera chase its own nudge.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Camera|Mouse")
	bool bAllowMouseDeflection = true;

	/** Degrees of deflection per 100 pixels of mouse travel. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Camera|Mouse", meta = (ClampMin = "0.0", ClampMax = "90.0", EditCondition = "bAllowMouseDeflection"))
	float MouseDeflectionPer100Px = 6.f;

	/** Hard limit on how far the player may push the shot sideways. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Camera|Mouse", meta = (ClampMin = "0.0", ClampMax = "80.0", EditCondition = "bAllowMouseDeflection"))
	float MaxMouseYawDegrees = 12.f;

	/** Hard limit up and down. Smaller than the yaw limit; nobody wants to look at the sky. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Camera|Mouse", meta = (ClampMin = "0.0", ClampMax = "80.0", EditCondition = "bAllowMouseDeflection"))
	float MaxMousePitchDegrees = 7.f;

	/** Seconds of stillness before the deflection starts easing back. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Camera|Mouse", meta = (ClampMin = "0.0", ClampMax = "10.0", EditCondition = "bAllowMouseDeflection"))
	float MouseReturnDelaySeconds = 0.7f;

	/** Interp speed of the ease back to centre. Higher snaps back harder. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Camera|Mouse", meta = (ClampMin = "0.1", ClampMax = "20.0", EditCondition = "bAllowMouseDeflection"))
	float MouseReturnSpeed = 2.2f;

	// -- Field of view -------------------------------------------------------------------------

	/** Override the field of view while the story camera is up. <= 0 keeps whatever the game used. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Camera", meta = (ClampMin = "0.0", ClampMax = "170.0"))
	float FieldOfView = 0.f;

	/**
	 * Keep driving the camera while the game is paused. A scene that pauses the world (bPauseGame)
	 * would otherwise freeze its own camera on the frame the pause landed.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Camera")
	bool bTickWhenPaused = true;
};

// ---------------------------------------------------------------------------------------------
// Avatars
// ---------------------------------------------------------------------------------------------

/**
 * Idle/speak animation for an avatar's skeletal mesh.
 *
 * Only used when the mesh has no Anim Blueprint: a mesh that runs one keeps running it, and the
 * actor exposes IsSpeaking()/GetEmotionValue() for the graph to read instead. Stomping a user's
 * anim graph with a single-node sequence would throw away everything it does.
 */
USTRUCT(BlueprintType)
struct STORYMODULE_API FStoryAvatarAnimSettings
{
	GENERATED_BODY()

	/** Looped while the character is in the scene but not talking. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Avatar|Animation")
	TObjectPtr<UAnimSequence> IdleAnim = nullptr;

	/**
	 * Looped while the character talks. More than one entry picks a different take per line, which
	 * is the cheapest way to stop a long conversation from looking like a loop.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Avatar|Animation")
	TArray<TObjectPtr<UAnimSequence>> SpeakAnims;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Avatar|Animation", meta = (ClampMin = "0.05", ClampMax = "4.0"))
	float PlayRate = 1.f;

	/**
	 * Cross-fade between the idle and the talking animation, in seconds.
	 *
	 * Used by the built-in animation path, which plays the talk animation as a montage over the
	 * idle: the engine blends it in over this time and back out over it again when the line ends,
	 * so the character eases into talking and settles back rather than snapping.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Avatar|Animation", meta = (ClampMin = "0.0", ClampMax = "2.0"))
	float BlendSeconds = 0.25f;

	/**
	 * Optional 1-D blend space with the idle at 0 and the talking pose at 1.
	 *
	 * An alternative to IdleAnim/SpeakAnims for a project that would rather author the transition as
	 * a blend space than let the montage path handle it. When one is set it wins over both.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Avatar|Animation")
	TObjectPtr<UBlendSpace> SpeakBlendSpace = nullptr;

	/** How fast the blend space position chases the speaking state. Only used with SpeakBlendSpace. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story|Avatar|Animation", meta = (ClampMin = "0.5", ClampMax = "30.0"))
	float BlendSpaceInterpSpeed = 6.f;
};
