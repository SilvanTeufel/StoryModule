// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#include "Camera/StoryCameraActor.h"

#include "Actors/StoryAvatarActor.h"
#include "Camera/CameraComponent.h"
#include "Camera/CameraTypes.h"
#include "Camera/PlayerCameraManager.h"
#include "CollisionQueryParams.h"
#include "CollisionShape.h"
#include "Engine/Engine.h"
#include "Engine/GameViewportClient.h"
#include "Engine/LocalPlayer.h"
#include "Engine/World.h"
#include "GameFramework/Pawn.h"
#include "GameFramework/PlayerController.h"
#include "Math/UnrealMathUtility.h"
#include "StoryLog.h"

namespace StoryCameraLocal
{
	/** Wie oft geprueft wird, ob uns das Blickziel noch gehoert. Siehe AStoryCameraActor::Tick. */
	constexpr float ViewTargetCheckInterval = 0.25f;

	/** A focus point closer than this has no usable direction; the rig holds instead of spinning. */
	constexpr float MinFocusDistance = 1.f;

	/** Returned by the aim test when the focus is behind the camera. Beyond any sane threshold. */
	constexpr float BehindCameraError = 1000.f;

	/** A frame hitch must not teleport the rig, so every interp step is clamped to this. */
	constexpr float MaxInterpStep = 0.1f;

	/** Perlin noise on its own is fairly tame; this brings the sway back up to the stated amplitude. */
	constexpr float SwayGain = 2.2f;

	/** Per-frame cursor travel accepted as deflection, in pixels. Anything more is a warp or a resize. */
	constexpr float MaxMouseTravelPerFrame = 250.f;

	/** How close ReturnToPose has to get before it hands the rig back to the normal framing. */
	constexpr float ReturnArrivalDistance = 4.f;
	constexpr float ReturnArrivalAngle = 0.4f;
}

AStoryCameraActor::AStoryCameraActor()
{
	PrimaryActorTick.bCanEverTick = true;
	PrimaryActorTick.bStartWithTickEnabled = true;

	// A story camera is spawned by the plugin, never placed, and is meaningless in a save game.
	bReplicates = false;
	SetActorEnableCollision(false);

	// ACameraActor's constructor turns this on and pins the ratio to 16:9, overriding
	// UCameraComponent's own default. Left alone it letterboxes the game the moment the story
	// camera takes over - black bars that pop in mid-blend - and it also skews the projection the
	// viewport-fraction aim test measures against.
	if (UCameraComponent* Camera = GetCameraComponent())
	{
		Camera->bConstrainAspectRatio = false;
	}

	// The camera runs the whole conversation, including the part where the scene paused the world.
	// Overridden from the settings in InitialiseFrom; true here so the very first frames are covered.
	PrimaryActorTick.bTickEvenWhenPaused = true;
}

void AStoryCameraActor::InitialiseFrom(APlayerController* PC, const FStoryCameraSettings& InSettings)
{
	OwningController = PC;
	ApplySettings(InSettings);

	// Start exactly where the player is already looking. Without this the blend would have to cross
	// the whole level, and a "blend" that starts at the world origin is just a cut with extra steps.
	bool bSeeded = false;

	if (PC && PC->PlayerCameraManager)
	{
		// The camera cache is zero-initialised until the manager has updated at least once, and a
		// scene triggered on the first frame of a level would otherwise be seeded with the world
		// origin. This is the engine's own "has it ever run" test.
		if (PC->PlayerCameraManager->GetCameraCacheTime() > 0.f)
		{
			// One read rather than three getters, so location, rotation and FOV come from the same
			// frame even if the manager updates in between.
			const FMinimalViewInfo POV = PC->PlayerCameraManager->GetCameraCacheView();

			RigLocation = POV.Location;
			RigRotation = POV.Rotation;

			if (UCameraComponent* Camera = GetCameraComponent())
			{
				// GetFOVAngle rather than POV.FOV: it honours a locked FOV, which is what the
				// player is actually looking through.
				const float CurrentFOV = PC->PlayerCameraManager->GetFOVAngle();
				Camera->SetFieldOfView(Settings.FieldOfView > 0.f ? Settings.FieldOfView : CurrentFOV);
			}

			bSeeded = true;
		}
	}

	if (!bSeeded)
	{
		// Nothing has drawn yet. The pawn's eye point is the closest thing to "where the player is
		// about to be looking from"; failing that, wherever we were spawned.
		if (const APawn* Pawn = PC ? PC->GetPawn() : nullptr)
		{
			FVector EyeLocation;
			FRotator EyeRotation;
			Pawn->GetActorEyesViewPoint(EyeLocation, EyeRotation);

			RigLocation = EyeLocation;
			RigRotation = EyeRotation;
		}
		else
		{
			RigLocation = GetActorLocation();
			RigRotation = GetActorRotation();
		}

		if (UCameraComponent* Camera = GetCameraComponent())
		{
			if (Settings.FieldOfView > 0.f)
			{
				Camera->SetFieldOfView(Settings.FieldOfView);
			}
		}
	}

	if (Settings.bKeepLevel)
	{
		RigRotation.Roll = 0.f;
	}

	SetActorLocationAndRotation(RigLocation, RigRotation);

	// Deterministic per instance rather than per class: two cameras in one session (a scene handing
	// over to the next) must not wobble in lockstep, but one camera must wobble the same way every
	// time the same scene is replayed.
	const uint32 Hash = GetTypeHash(GetFName());
	for (int32 Index = 0; Index < UE_ARRAY_COUNT(SwayOffsets); ++Index)
	{
		SwayOffsets[Index] = static_cast<float>((Hash >> (Index * 3)) & 0xFFu) * 0.37f + static_cast<float>(Index) * 13.7f;
	}

	SwayTime = 0.f;
	bTravelling = false;
	bTurning = false;
}

void AStoryCameraActor::ApplySettings(const FStoryCameraSettings& InSettings)
{
	Settings = InSettings;

	PrimaryActorTick.bTickEvenWhenPaused = Settings.bTickWhenPaused;

	if (UCameraComponent* Camera = GetCameraComponent())
	{
		if (Settings.FieldOfView > 0.f)
		{
			Camera->SetFieldOfView(Settings.FieldOfView);
		}
	}
}

void AStoryCameraActor::SetFocusAvatar(AStoryAvatarActor* Avatar)
{
	// Eine laufende Rueckfahrt wird hier ABSICHTLICH nicht abgebrochen.
	//
	// ClearCameraFocusOverride stellt genau diese Reihenfolge her: erst nach Hause, dann auf den
	// Sprecher ("Queued behind the return"). Wer hier bReturningToPose loescht, kippt das um - die
	// Kamera rahmt den Sprecher dann von dort, wo der Override sie geparkt hat, und das ist hinter
	// ihnen: die Kamera dreht sich um und schaut auf deren Rueckseite.
	//
	// Stand hier einmal, um "die Kamerafahrt geht nicht" zu beheben. Die echte Ursache dafuer war
	// eine andere: der einwandernde Pawn nahm der Story-Kamera das Blickziel weg. Siehe
	// AStoryCameraActor::SetOwnsViewTarget.

	FocusAvatar = Avatar;
	bHasExplicitFocus = false;

	// Deliberately does not reset bTravelling/bTurning: a new speaker is a new error, and the dead
	// zone test on the next tick is what decides whether the rig moves at all. Clearing them here
	// would make a camera that is already framing the right spot start over.
}

void AStoryCameraActor::SetFocusLocation(FVector WorldLocation)
{
	// Something is being framed again, so the way home is no longer the plan.
	bReturningToPose = false;

	ExplicitFocus = WorldLocation;
	bHasExplicitFocus = true;
	FocusAvatar = nullptr;
}

void AStoryCameraActor::ClearFocus()
{
	FocusAvatar = nullptr;
	bHasExplicitFocus = false;
	bTravelling = false;
	bTurning = false;
}

bool AStoryCameraActor::HasFocus() const
{
	FVector Unused;
	return ResolveFocusLocation(Unused);
}

bool AStoryCameraActor::ResolveFocusLocation(FVector& OutLocation) const
{
	if (bHasExplicitFocus)
	{
		OutLocation = ExplicitFocus;
		return true;
	}

	// Weak on purpose: an avatar streamed out or destroyed mid-scene simply stops being a target,
	// and the rig holds the framing it had rather than snapping to the world origin.
	if (const AStoryAvatarActor* Avatar = FocusAvatar.Get())
	{
		OutLocation = Avatar->GetFocusLocation();
		return true;
	}

	return false;
}

void AStoryCameraActor::Tick(float DeltaSeconds)
{
	Super::Tick(DeltaSeconds);

	// A pause does not zero this: the tick task level filters out functions that opted out of
	// running while paused, it does not scale the delta of the ones that opted in. What it does do
	// is let a hitch through, and a hitch must not teleport the rig - hence the clamp.
	const float Dt = FMath::Clamp(DeltaSeconds, 0.f, StoryCameraLocal::MaxInterpStep);

	if (bReturningToPose)
	{
		// Deliberately ahead of the focus, not merged with it: the whole point of the return is
		// that nothing is being framed while it runs.
		TickReturn(Dt);
	}
	else
	{
		FVector FocusLocation;
		if (ResolveFocusLocation(FocusLocation))
		{
			TickTravel(FocusLocation, Dt);
			TickTurn(FocusLocation, Dt);
		}
		else
		{
			bTravelling = false;
			bTurning = false;
		}
	}

	TickMouseDeflection(Dt);

	FVector FinalLocation = RigLocation;
	FRotator FinalRotation = RigRotation;

	// On top of the rig, never into it - same rule as the sway. The rig keeps solving for the
	// speaker the whole time the player is holding the shot off centre, which is what makes the
	// hand-back look deliberate instead of like the camera changing its mind.
	FinalRotation.Yaw += MouseYawOffset;
	FinalRotation.Pitch = FMath::Clamp(FinalRotation.Pitch + MousePitchOffset, -89.f, 89.f);

	if (Settings.bIdleSway && (Settings.SwayLocationAmplitude > 0.f || Settings.SwayRotationAmplitude > 0.f))
	{
		SwayTime += Dt;

		const float Phase = SwayTime * FMath::Max(0.01f, Settings.SwayFrequency);

		// Scaled down while the rig is deliberately travelling: handheld noise on top of a move
		// reads as a wobble rather than as a breath.
		const float Scale = (bTravelling || bTurning) ? FMath::Clamp(Settings.SwayWhileMoving, 0.f, 1.f) : 1.f;

		auto Noise = [this, Phase](int32 Channel)
		{
			return FMath::PerlinNoise1D(Phase + SwayOffsets[Channel]) * StoryCameraLocal::SwayGain;
		};

		// Offset in the camera's own frame, so the wobble is always "the operator's hands" rather
		// than a world-axis slide that looks wrong the moment the camera turns.
		const FVector LocalOffset(
			Noise(0) * Settings.SwayLocationAmplitude * 0.4f,
			Noise(1) * Settings.SwayLocationAmplitude,
			Noise(2) * Settings.SwayLocationAmplitude);

		FinalLocation += RigRotation.RotateVector(LocalOffset) * Scale;

		FinalRotation.Pitch += Noise(3) * Settings.SwayRotationAmplitude * Scale;
		FinalRotation.Yaw += Noise(4) * Settings.SwayRotationAmplitude * Scale;
		FinalRotation.Roll += Noise(5) * Settings.SwayRotationAmplitude * 0.5f * Scale;
	}

	SetActorLocationAndRotation(FinalLocation, FinalRotation);

	// Das Blickziel zurueckholen, wenn es uns abhanden kommt. Siehe SetOwnsViewTarget: der Pawn
	// wandert im Netzspiel erst nach dem Szenenstart ein und uebernimmt dabei die Sicht, und ohne
	// das hier faehrt die Kamera die ganze Szene lang ins Leere, waehrend der Spieler durch den
	// DefaultPawn auf einen stehenden Bildausschnitt schaut.
	if (bOwnsViewTarget)
	{
		ViewTargetCheckTimer += Dt;

		if (ViewTargetCheckTimer >= StoryCameraLocal::ViewTargetCheckInterval)
		{
			ViewTargetCheckTimer = 0.f;

			APlayerController* PC = OwningController.Get();

			// GetViewTarget liefert waehrend einer Blende schon das Ziel, eine laufende
			// Uebernahme loest hier also nichts aus.
			if (PC && PC->GetViewTarget() != this)
			{
				// Harter Schnitt statt Blende: zurueckgeholt wird binnen Sekundenbruchteilen
				// nach dem Diebstahl, die Kamera steht also noch fast an derselben Stelle.
				PC->SetViewTargetWithBlend(this, 0.f, VTBlend_Cubic);

				if (PC->PlayerCameraManager)
				{
					PC->PlayerCameraManager->SetGameCameraCutThisFrame();
				}

				++ViewTargetReclaimCount;

				UE_LOG(LogStory, Warning,
					TEXT("[BlickzielDiag] Sicht zurueckgeholt (%d. Mal) - sie lag bei '%s'."),
					ViewTargetReclaimCount,
					PC->GetViewTarget() ? *PC->GetViewTarget()->GetName() : TEXT("keins"));
			}
		}
	}

	// A paused world does not update the player camera manager at all - UWorld::Tick skips it
	// unless the controller opted into a full paused tick, which is protected and not ours to
	// flip. Without this the rig would keep solving into a view nobody ever reads: the blend-in
	// would stop at whatever fraction the pause landed on, and the camera would sit there for the
	// whole conversation. Only while we are the view target, and only when nobody else is already
	// doing it.
	if (Settings.bTickWhenPaused)
	{
		const UWorld* World = GetWorld();
		APlayerController* PC = OwningController.Get();

		if (World && World->IsPaused() && PC && PC->PlayerCameraManager
			&& !PC->ShouldPerformFullTickWhenPaused()
			&& (PC->GetViewTarget() == this || PC->PlayerCameraManager->PendingViewTarget.Target == this))
		{
			PC->PlayerCameraManager->UpdateCamera(Dt);
		}
	}
}

void AStoryCameraActor::SetOwnsViewTarget(bool bOwns)
{
	bOwnsViewTarget = bOwns;
	ViewTargetCheckTimer = 0.f;

	if (!bOwns)
	{
		ViewTargetReclaimCount = 0;
	}
}

void AStoryCameraActor::SetMouseDeflectionSuppressed(bool bSuppressed)
{
	bMouseDeflectionSuppressed = bSuppressed;

	// Dropping the anchor rather than keeping it: while suppressed the cursor is being used for
	// something else and will have travelled a long way. Differencing against where it was before a
	// minigame would hand the camera one enormous nudge on the frame the minigame ends.
	bHasLastMousePosition = false;
}

void AStoryCameraActor::TickMouseDeflection(float DeltaSeconds)
{
	const bool bEnabled = Settings.bAllowMouseDeflection && !bMouseDeflectionSuppressed;

	if (bEnabled)
	{
		if (APlayerController* PC = OwningController.Get())
		{
			float MouseX = 0.f;
			float MouseY = 0.f;

			// The cursor position, differenced by hand, rather than GetInputMouseDelta: the scene runs
			// in GameAndUI, where the viewport only holds mouse capture while a button is down, and
			// the mouse axes are only sampled under capture. GetInputMouseDelta would read a flat
			// zero for the whole scene unless the player happened to be dragging.
			//
			// The return value matters: when the cursor leaves the viewport the out-params are left
			// untouched, so ignoring it would difference against a stale position and hand the camera
			// one enormous nudge the moment the cursor came back.
			if (PC->GetMousePosition(MouseX, MouseY))
			{
				const FVector2D Current(MouseX, MouseY);

				if (bHasLastMousePosition)
				{
					FVector2D Travel = Current - LastMousePosition;

					// A viewport resize or a warped cursor produces one huge frame; clamp it rather
					// than letting it spend the whole deflection budget in a single tick.
					Travel.X = FMath::Clamp(Travel.X, -StoryCameraLocal::MaxMouseTravelPerFrame, StoryCameraLocal::MaxMouseTravelPerFrame);
					Travel.Y = FMath::Clamp(Travel.Y, -StoryCameraLocal::MaxMouseTravelPerFrame, StoryCameraLocal::MaxMouseTravelPerFrame);

					// A pixel of jitter is not an intention.
					if (Travel.SizeSquared() > 1.f)
					{
						const float DegreesPerPixel = FMath::Max(0.f, Settings.MouseDeflectionPer100Px) * 0.01f;

						MouseYawOffset += static_cast<float>(Travel.X) * DegreesPerPixel;

						// Screen Y grows downwards; pitch grows upwards.
						MousePitchOffset -= static_cast<float>(Travel.Y) * DegreesPerPixel;

						TimeSinceMouseMoved = 0.f;
					}
				}

				LastMousePosition = Current;
				bHasLastMousePosition = true;
			}
			else
			{
				// Cursor is outside the viewport. Drop the anchor so the next valid read starts a
				// fresh difference instead of jumping.
				bHasLastMousePosition = false;
			}
		}
	}
	else
	{
		bHasLastMousePosition = false;
	}

	const float MaxYaw = FMath::Max(0.f, Settings.MaxMouseYawDegrees);
	const float MaxPitch = FMath::Max(0.f, Settings.MaxMousePitchDegrees);

	MouseYawOffset = FMath::Clamp(MouseYawOffset, -MaxYaw, MaxYaw);
	MousePitchOffset = FMath::Clamp(MousePitchOffset, -MaxPitch, MaxPitch);

	TimeSinceMouseMoved += DeltaSeconds;

	// Suppressed deflection always decays, whatever the delay says: the player has been handed
	// something else to do with the mouse and the shot should be back on the speaker for it.
	const bool bReturning = !bEnabled || TimeSinceMouseMoved >= FMath::Max(0.f, Settings.MouseReturnDelaySeconds);

	if (bReturning && DeltaSeconds > 0.f)
	{
		const float Speed = FMath::Max(0.1f, Settings.MouseReturnSpeed);

		MouseYawOffset = FMath::FInterpTo(MouseYawOffset, 0.f, DeltaSeconds, Speed);
		MousePitchOffset = FMath::FInterpTo(MousePitchOffset, 0.f, DeltaSeconds, Speed);

		// FInterpTo never quite arrives, and a hundredth of a degree of permanent offset would keep
		// the shot subtly off the mark for the rest of the scene.
		if (FMath::Abs(MouseYawOffset) < 0.01f)
		{
			MouseYawOffset = 0.f;
		}
		if (FMath::Abs(MousePitchOffset) < 0.01f)
		{
			MousePitchOffset = 0.f;
		}
	}
}

void AStoryCameraActor::ReturnToPose(FVector WorldLocation, FRotator WorldRotation)
{
	ReturnLocation = WorldLocation;
	ReturnRotation = WorldRotation.GetNormalized();

	if (Settings.bKeepLevel)
	{
		ReturnRotation.Roll = 0.f;
	}

	bReturningToPose = true;
}

void AStoryCameraActor::TickReturn(float DeltaSeconds)
{
	// Reported as travelling for as long as it lasts, which is what keeps the sway at its
	// reduced strength: this is a deliberate move, and full handheld noise on top of one reads
	// as a wobble.
	bTravelling = true;
	bTurning = false;

	if (DeltaSeconds <= 0.f)
	{
		return;
	}

	FVector Next = FMath::VInterpTo(RigLocation, ReturnLocation, DeltaSeconds,
		FMath::Max(0.1f, Settings.MoveInterpSpeed));

	if (Settings.MaxMoveSpeed > 0.f)
	{
		const FVector Step = Next - RigLocation;
		const float MaxStep = Settings.MaxMoveSpeed * DeltaSeconds;

		if (Step.SizeSquared() > FMath::Square(MaxStep))
		{
			Next = RigLocation + Step.GetSafeNormal() * MaxStep;
		}
	}

	RigLocation = Next;

	// Eased rather than held: the way out was a turn as well as a move, and arriving at the old
	// spot still pointed at whatever the shot was pushed towards is only half a return.
	RigRotation = FMath::RInterpTo(RigRotation, ReturnRotation, DeltaSeconds,
		FMath::Max(0.1f, Settings.RotationInterpSpeed)).GetNormalized();

	if (Settings.bKeepLevel)
	{
		RigRotation.Roll = 0.f;
	}

	// Both interps approach asymptotically, so the arrival is a tolerance rather than an equality -
	// and the pose is snapped on the way out, or a fraction of a degree of leftover error would
	// hand the framing back from somewhere that is not quite where the shot started.
	const bool bArrived =
		FVector::DistSquared(RigLocation, ReturnLocation) <= FMath::Square(StoryCameraLocal::ReturnArrivalDistance)
		&& RigRotation.Equals(ReturnRotation, StoryCameraLocal::ReturnArrivalAngle);

	if (bArrived)
	{
		RigLocation = ReturnLocation;
		RigRotation = ReturnRotation;

		bReturningToPose = false;
		bTravelling = false;
	}
}

void AStoryCameraActor::TickTravel(const FVector& FocusLocation, float DeltaSeconds)
{
	if (!Settings.bMoveToSpeaker)
	{
		bTravelling = false;
		return;
	}

	const FVector ToFocus = FocusLocation - RigLocation;
	const float Distance = ToFocus.Size();

	if (Distance < StoryCameraLocal::MinFocusDistance)
	{
		// Sitting on top of the target. There is no direction to move along and no framing worth
		// defending; leave it to the level designer.
		bTravelling = false;
		return;
	}

	const float StopDistance = FMath::Max(1.f, Settings.StopDistance);
	const float Error = Distance - StopDistance;
	const float Hysteresis = FMath::Max(0.f, Settings.DistanceHysteresis);

	// VInterpTo approaches asymptotically and never overshoots, so a strict sign flip would only
	// latch once the remaining error fell below KINDA_SMALL_NUMBER - which, with a focus point that
	// moves every frame (a head socket on a breathing idle), is never. The camera would then report
	// "still travelling" for the whole scene and hold the sway at its reduced strength forever.
	const float ArrivalEpsilon = FMath::Max(1.f, Hysteresis * 0.25f);

	if (bTravelling)
	{
		if (bTravellingCloser ? (Error <= ArrivalEpsilon) : (Error >= -ArrivalEpsilon))
		{
			bTravelling = false;
		}
	}

	// The restart margin has to sit outside the arrival band, or a hysteresis of zero would have the
	// rig stop at ArrivalEpsilon and immediately start again on the next frame.
	const float RestartThreshold = FMath::Max(Hysteresis, ArrivalEpsilon * 2.f);

	// [KameraDiag] Der Fahrpfad hat bisher NICHTS protokolliert. "Die Kamera faehrt nicht" liess
	// sich deshalb nicht von "sie steht schon nah genug" unterscheiden - und genau das ist der
	// haeufigere Fall: losgefahren wird erst jenseits von StopDistance + RestartThreshold.
	// Gedrosselt auf eine Zeile je Sekunde, damit der Tick das Log nicht flutet.
	DiagLogTimer += DeltaSeconds;
	if (DiagLogTimer >= 1.f)
	{
		DiagLogTimer = 0.f;
		// Zusaetzlich die echte Weltposition und das Blickziel: der Rig-Abstand allein konnte
		// "Kamera faehrt" nicht von "Kamera faehrt, aber das Bild kommt von woanders" trennen.
		const APlayerController* PC = OwningController.Get();
		const AActor* Blickziel = PC ? PC->GetViewTarget() : nullptr;

		UE_LOG(LogStory, Warning,
			TEXT("[KameraDiag] Abstand=%.0f Fehler=%.0f faehrt=%d Actor=%s Blickziel=%s Welt=%s"),
			Distance, Error, bTravelling ? 1 : 0,
			*GetActorLocation().ToCompactString(),
			Blickziel ? *Blickziel->GetName() : TEXT("keins"),
			GetWorld() ? *GetWorld()->GetName() : TEXT("keine"));
	}

	if (!bTravelling)
	{
		if (Error > RestartThreshold)
		{
			bTravelling = true;
			bTravellingCloser = true;
		}
		else if (Settings.bAllowRetreat && Error < -RestartThreshold)
		{
			bTravelling = true;
			bTravellingCloser = false;
		}
	}

	if (!bTravelling || DeltaSeconds <= 0.f)
	{
		return;
	}

	const FVector Direction = ToFocus / Distance;
	FVector Desired = FocusLocation - Direction * StopDistance;

	if (Settings.bAvoidGeometry)
	{
		// Swept from the speaker outwards, not from the camera inwards: what matters is the first
		// thing that would come between the two, and starting at the focus means a camera that is
		// already behind a wall walks back out of it instead of being pinned there.
		if (const UWorld* World = GetWorld())
		{
			const float Radius = FMath::Max(1.f, Settings.GeometryProbeRadius);

			FCollisionQueryParams Params(SCENE_QUERY_STAT(StoryCameraDolly), /*bTraceComplex*/ false, this);
			if (const AActor* FocusOwner = FocusAvatar.Get())
			{
				Params.AddIgnoredActor(FocusOwner);
			}

			FHitResult Hit;
			if (World->SweepSingleByChannel(Hit, FocusLocation, Desired, FQuat::Identity, ECC_Camera,
				FCollisionShape::MakeSphere(Radius), Params))
			{
				Desired = Hit.Location;
			}
		}
	}

	FVector Next = FMath::VInterpTo(RigLocation, Desired, DeltaSeconds, FMath::Max(0.1f, Settings.MoveInterpSpeed));

	if (Settings.MaxMoveSpeed > 0.f)
	{
		const FVector Step = Next - RigLocation;
		const float MaxStep = Settings.MaxMoveSpeed * DeltaSeconds;

		if (Step.SizeSquared() > FMath::Square(MaxStep))
		{
			Next = RigLocation + Step.GetSafeNormal() * MaxStep;
		}
	}

	RigLocation = Next;
}

void AStoryCameraActor::TickTurn(const FVector& FocusLocation, float DeltaSeconds)
{
	if (!Settings.bAimAtSpeaker)
	{
		bTurning = false;
		return;
	}

	const FVector ToFocus = FocusLocation - RigLocation;
	if (ToFocus.SizeSquared() < FMath::Square(StoryCameraLocal::MinFocusDistance))
	{
		bTurning = false;
		return;
	}

	float StopThreshold = 0.f;
	float Hysteresis = 0.f;
	GetAimThresholds(StopThreshold, Hysteresis);

	const float Error = ComputeAimError(FocusLocation);

	if (bTurning)
	{
		if (Error <= StopThreshold)
		{
			bTurning = false;
		}
	}
	else if (Error > StopThreshold + Hysteresis)
	{
		bTurning = true;
	}

	if (!bTurning || DeltaSeconds <= 0.f)
	{
		return;
	}

	FRotator Desired = ToFocus.Rotation();
	if (Settings.bKeepLevel)
	{
		Desired.Roll = 0.f;
	}

	FRotator Next = FMath::RInterpTo(RigRotation, Desired, DeltaSeconds, FMath::Max(0.1f, Settings.RotationInterpSpeed));

	if (Settings.MaxRotationSpeed > 0.f)
	{
		const float MaxStep = Settings.MaxRotationSpeed * DeltaSeconds;
		const FRotator Step = (Next - RigRotation).GetNormalized();
		const float StepSize = FMath::Max3(FMath::Abs(Step.Pitch), FMath::Abs(Step.Yaw), FMath::Abs(Step.Roll));

		if (StepSize > MaxStep && StepSize > UE_SMALL_NUMBER)
		{
			const float Alpha = MaxStep / StepSize;
			Next = RigRotation + Step * Alpha;
		}
	}

	RigRotation = Next.GetNormalized();

	if (Settings.bKeepLevel)
	{
		RigRotation.Roll = 0.f;
	}
}

void AStoryCameraActor::GetAimThresholds(float& OutStop, float& OutHysteresis) const
{
	if (Settings.AimStopMode == EStoryCameraAimStop::ViewportFraction)
	{
		OutStop = FMath::Max(0.f, Settings.ViewportCentreTolerance);
		OutHysteresis = FMath::Max(0.f, Settings.ViewportHysteresis);
		return;
	}

	OutStop = FMath::Max(0.f, Settings.StopAngleDegrees);
	OutHysteresis = FMath::Max(0.f, Settings.AngleHysteresisDegrees);
}

float AStoryCameraActor::ComputeAimError(const FVector& FocusLocation) const
{
	const FVector ToFocus = (FocusLocation - RigLocation).GetSafeNormal();
	if (ToFocus.IsNearlyZero())
	{
		return 0.f;
	}

	// Measured against the rig, never against the actor: the actor carries the sway, and an aim
	// error that includes the sway would keep re-arming the pan the sway caused.
	const FVector Forward = RigRotation.Vector();

	if (Settings.AimStopMode == EStoryCameraAimStop::Angle)
	{
		const float Dot = FMath::Clamp(static_cast<float>(FVector::DotProduct(Forward, ToFocus)), -1.f, 1.f);
		return FMath::RadiansToDegrees(FMath::Acos(Dot));
	}

	// Viewport fraction: project the direction into the camera's own frame and compare against the
	// half-extents the field of view spans at unit depth. No viewport projection call, so the answer
	// is independent of whatever the camera manager is currently blending through.
	const FRotationMatrix Basis(RigRotation);
	const FVector Right = Basis.GetScaledAxis(EAxis::Y);
	const FVector Up = Basis.GetScaledAxis(EAxis::Z);

	const float Depth = static_cast<float>(FVector::DotProduct(Forward, ToFocus));
	if (Depth <= UE_KINDA_SMALL_NUMBER)
	{
		// Behind the camera. Any finite fraction would understate how wrong this is.
		return StoryCameraLocal::BehindCameraError;
	}

	const UCameraComponent* Camera = GetCameraComponent();
	const float FOV = Camera ? Camera->FieldOfView : 90.f;
	const float HalfWidth = FMath::Tan(FMath::DegreesToRadians(FMath::Clamp(FOV, 1.f, 170.f) * 0.5f));

	const float Aspect = GetViewportAspect();
	const float HalfHeight = Aspect > UE_KINDA_SMALL_NUMBER ? HalfWidth / Aspect : HalfWidth;

	const float X = static_cast<float>(FVector::DotProduct(Right, ToFocus)) / Depth;
	const float Y = static_cast<float>(FVector::DotProduct(Up, ToFocus)) / Depth;

	const float FractionX = HalfWidth > UE_KINDA_SMALL_NUMBER ? FMath::Abs(X) / HalfWidth : 0.f;
	const float FractionY = HalfHeight > UE_KINDA_SMALL_NUMBER ? FMath::Abs(Y) / HalfHeight : 0.f;

	// The larger of the two: a speaker centred horizontally but off the top of the screen is not
	// centred, and the whole point of this mode is to answer that question the way the player sees it.
	return FMath::Max(FractionX, FractionY);
}

float AStoryCameraActor::GetViewportAspect() const
{
	if (const UCameraComponent* Camera = GetCameraComponent())
	{
		if (Camera->bConstrainAspectRatio && Camera->AspectRatio > UE_KINDA_SMALL_NUMBER)
		{
			return Camera->AspectRatio;
		}
	}

	// The real viewport, because an unconstrained camera takes its aspect from whatever the window
	// happens to be. Falls through to 16:9 in a headless/uninitialised viewport.
	if (const APlayerController* PC = OwningController.Get())
	{
		if (const ULocalPlayer* LocalPlayer = PC->GetLocalPlayer())
		{
			if (LocalPlayer->ViewportClient)
			{
				FVector2D ViewportSize;
				LocalPlayer->ViewportClient->GetViewportSize(ViewportSize);

				if (ViewportSize.Y > UE_KINDA_SMALL_NUMBER)
				{
					// The player's own slice of the window; split screen halves it.
					const float Aspect = static_cast<float>(ViewportSize.X * LocalPlayer->Size.X)
						/ static_cast<float>(ViewportSize.Y * LocalPlayer->Size.Y);

					if (Aspect > UE_KINDA_SMALL_NUMBER)
					{
						return Aspect;
					}
				}
			}
		}
	}

	return 16.f / 9.f;
}
