// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Camera/CameraActor.h"
#include "Data/StoryStageTypes.h"
#include "StoryCameraActor.generated.h"

class AStoryAvatarActor;
class APlayerController;

/**
 * The camera a conversation runs on.
 *
 * Spawned by UStoryStageSubsystem when a scene that asks for it starts, snapped to the POV the
 * game was already showing so the blend has nothing to jump over, and handed to the player
 * controller as its view target. It is destroyed once the blend back has finished.
 *
 * It is a dolly and a pan, not a shot list. The framing the level gave the camera is kept; the
 * only thing the rig does is close the gap to whoever is talking:
 *
 *   - It travels towards the speaker until it is StopDistance away, then stops. It does not orbit,
 *     it does not reframe, and it does not move again until the speaker is DistanceHysteresis
 *     further away than that - which is what keeps two characters standing a metre apart from
 *     producing a permanent crawl.
 *   - It turns towards the speaker until they are centred to within StopAngleDegrees (or within
 *     ViewportCentreTolerance of the middle of the screen, if that is how you would rather say it),
 *     then stops.
 *   - On top of that sits an optional handheld sway, so a camera sitting inside both dead zones is
 *     never quite still.
 *
 * The rig pose and the rendered pose are kept apart on purpose: the dead-zone tests run against the
 * rig, and the sway is added afterwards. A sway that fed back into the aim error would keep
 * re-triggering the pan that produced it, and the result reads as a slow wobble that never settles.
 */
UCLASS(NotBlueprintable, ClassGroup = "Story", meta = (DisplayName = "Story Camera"))
class STORYMODULE_API AStoryCameraActor : public ACameraActor
{
	GENERATED_BODY()

public:
	AStoryCameraActor();

	virtual void Tick(float DeltaSeconds) override;

	/**
	 * Snap the rig to what the player is looking at right now and adopt the settings. Called before
	 * the view target is handed over, so the first frame of the blend is a no-op.
	 */
	void InitialiseFrom(APlayerController* PC, const FStoryCameraSettings& InSettings);

	void ApplySettings(const FStoryCameraSettings& InSettings);

	const FStoryCameraSettings& GetSettings() const { return Settings; }

	/** Frame this avatar. Null holds the current framing, which is what a narrator line wants. */
	void SetFocusAvatar(AStoryAvatarActor* Avatar);

	/** Frame a point instead of an avatar. For BP set pieces; cleared by the next SetFocusAvatar. */
	UFUNCTION(BlueprintCallable, Category = "Story|Camera")
	void SetFocusLocation(FVector WorldLocation);

	/** Stop framing anything. The rig holds its pose and keeps swaying. */
	UFUNCTION(BlueprintCallable, Category = "Story|Camera")
	void ClearFocus();

	/**
	 * Retrace the way back to a pose, framing nothing on the journey.
	 *
	 * The way out of a shot the rig was pushed into by SetFocusLocation. Framing the speaker again
	 * from there is not the same as undoing the move: a camera that travelled past the characters
	 * to look at something behind them has them behind it now, so the pan back is a 180, and what
	 * the player gets is the back of everybody's head sliding across the screen. This drives the
	 * rig home instead - straight back along the way it came, with the rotation easing to what it
	 * was - and only lets the normal framing take over once it has arrived.
	 *
	 * Ignores the focus entirely while it runs; the sway and the player's mouse deflection still
	 * apply, so the move is not a dead slide.
	 */
	UFUNCTION(BlueprintCallable, Category = "Story|Camera")
	void ReturnToPose(FVector WorldLocation, FRotator WorldRotation);

	UFUNCTION(BlueprintPure, Category = "Story|Camera")
	bool IsReturningToPose() const { return bReturningToPose; }

	/** The rig pose: what the camera would be without the sway and the player's deflection. */
	UFUNCTION(BlueprintPure, Category = "Story|Camera")
	FVector GetRigLocation() const { return RigLocation; }

	UFUNCTION(BlueprintPure, Category = "Story|Camera")
	FRotator GetRigRotation() const { return RigRotation; }

	/**
	 * Stop reading the mouse for the moment, and let whatever deflection is on the shot ease out.
	 *
	 * Set while a minigame or a choice prompt is up: there the mouse belongs to the player's aim or
	 * to a button, and a camera that swung every time they went for a target would be sabotage.
	 */
	UFUNCTION(BlueprintCallable, Category = "Story|Camera")
	void SetMouseDeflectionSuppressed(bool bSuppressed);

	/**
	 * Told by the stage whether this camera currently holds the player's view.
	 *
	 * Gemessen am DevVideo-Level: die Kamera fuhr korrekt an ihr Ziel, aber GetViewTarget() war
	 * DefaultPawn_0 - im Netzspiel wandert der Pawn erst NACH dem Szenenstart ein und nimmt die
	 * Sicht dabei mit. Einmal beim Start zu setzen reicht deshalb nicht, der Anspruch muss
	 * gehalten werden. Siehe Tick.
	 */
	void SetOwnsViewTarget(bool bOwns);

	/** Current player-applied deflection in degrees (yaw, pitch). Zero when fully recentred. */
	UFUNCTION(BlueprintPure, Category = "Story|Camera")
	FVector2D GetMouseDeflection() const { return FVector2D(MouseYawOffset, MousePitchOffset); }

	/** True while the rig is still travelling towards the speaker. */
	UFUNCTION(BlueprintPure, Category = "Story|Camera")
	bool IsTravelling() const { return bTravelling; }

	/** True while the rig is still turning towards the speaker. */
	UFUNCTION(BlueprintPure, Category = "Story|Camera")
	bool IsTurning() const { return bTurning; }

	UFUNCTION(BlueprintPure, Category = "Story|Camera")
	bool HasFocus() const;

private:
	/** The point to frame, or false when there is nothing to frame. */
	bool ResolveFocusLocation(FVector& OutLocation) const;

	/**
	 * How far off centre the focus is, in whichever unit AimStopMode asks for: degrees, or a
	 * fraction of half the viewport. Returns a deliberately huge value when the focus is behind
	 * the camera, so a target that walked past the lens is always worth turning to.
	 */
	float ComputeAimError(const FVector& FocusLocation) const;

	/** Thresholds for the current AimStopMode, in the same unit ComputeAimError returns. */
	void GetAimThresholds(float& OutStop, float& OutHysteresis) const;

	void TickTravel(const FVector& FocusLocation, float DeltaSeconds);
	void TickTurn(const FVector& FocusLocation, float DeltaSeconds);

	/** Drives the rig home. See ReturnToPose. */
	void TickReturn(float DeltaSeconds);

	/** Width/height of the player's viewport, for the viewport-fraction aim test. 0 when unknown. */
	float GetViewportAspect() const;

	FStoryCameraSettings Settings;

	TWeakObjectPtr<AStoryAvatarActor> FocusAvatar;
	TWeakObjectPtr<APlayerController> OwningController;

	FVector ExplicitFocus = FVector::ZeroVector;
	bool bHasExplicitFocus = false;

	/**
	 * The rig: where the camera would be without the handheld sway. Every dead-zone decision is
	 * made against this, and the actor transform is this plus the sway.
	 */
	FVector RigLocation = FVector::ZeroVector;
	FRotator RigRotation = FRotator::ZeroRotator;

	bool bTravelling = false;

	/** Which way the current travel is going, so "arrived" is a sign flip rather than a distance. */
	bool bTravellingCloser = true;

	bool bTurning = false;

	/** See ReturnToPose. Named for the pose so it does not read as the mouse deflection's return. */
	bool bReturningToPose = false;

	/** Drosselt die [KameraDiag]-Zeile auf eine Ausgabe je Sekunde. */
	float DiagLogTimer = 0.f;

	FVector ReturnLocation = FVector::ZeroVector;
	FRotator ReturnRotation = FRotator::ZeroRotator;

	/** One frame of mouse travel turned into deflection, plus the ease back to centre. */
	void TickMouseDeflection(float DeltaSeconds);

	/** Free-running clock for the sway. Real seconds, so a paused scene still breathes. */
	float SwayTime = 0.f;

	/**
	 * The player's nudge, in degrees, applied on top of the rig exactly like the sway is. Keeping it
	 * out of the rig is what makes "guided back" free: the rig never learns about the nudge, so the
	 * moment the deflection decays the shot is already where the director wanted it.
	 */
	float MouseYawOffset = 0.f;
	float MousePitchOffset = 0.f;

	/** Seconds since the mouse last moved. Drives the return delay. */
	float TimeSinceMouseMoved = 1000.f;

	FVector2D LastMousePosition = FVector2D::ZeroVector;
	bool bHasLastMousePosition = false;

	bool bMouseDeflectionSuppressed = false;

	/** Siehe SetOwnsViewTarget. */
	bool bOwnsViewTarget = false;

	/** Die Ruecknahme wird gedrosselt geprueft, nicht in jedem Frame. */
	float ViewTargetCheckTimer = 0.f;

	/** Wie oft die Sicht schon zurueckgeholt werden musste - haengt im Log als Warnung. */
	int32 ViewTargetReclaimCount = 0;

	/** Per-instance noise offsets; two story cameras in one session must not wobble in lockstep. */
	float SwayOffsets[6] = { 0.f, 0.f, 0.f, 0.f, 0.f, 0.f };
};
