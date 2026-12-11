// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#include "Actors/StoryAvatarActor.h"

#include "Animation/AnimSequence.h"
#include "Animation/AnimSingleNodeInstance.h"
#include "Animation/BlendSpace.h"
#include "Animation/StoryAvatarAnimInstance.h"
#include "Blueprint/UserWidget.h"
#include "Components/SkeletalMeshComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Components/WidgetComponent.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/World.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Materials/MaterialInterface.h"
// EMaterialDomain / MD_Surface, used by the screen-prop domain check below.
#include "MaterialDomain.h"
#include "Settings/StoryModuleSettings.h"
#include "StoryLog.h"
#include "System/StoryStageSubsystem.h"
#include "Widgets/StoryCharacterSlotWidget.h"

namespace StoryAvatarLocal
{
	/** 1 px of draw size is 1 uu, so this is a 3 m panel - roughly a person, not a billboard. */
	constexpr float DefaultPortraitDrawSize = 300.f;

	/** Portrait class: the avatar's own, then the project default, then the built-in slot. */
	TSubclassOf<UStoryCharacterSlotWidget> ResolveSlotClass(TSubclassOf<UStoryCharacterSlotWidget> Preferred)
	{
		if (Preferred)
		{
			return Preferred;
		}

		if (const UStoryModuleSettings* Settings = UStoryModuleSettings::Get())
		{
			if (UClass* Configured = Settings->DefaultAvatarSlotWidgetClass.LoadSynchronous())
			{
				if (Configured->IsChildOf(UStoryCharacterSlotWidget::StaticClass()))
				{
					return Configured;
				}

				UE_LOG(LogStory, Warning, TEXT("DefaultAvatarSlotWidgetClass '%s' is not a UStoryCharacterSlotWidget."),
					*Configured->GetName());
			}
		}

		return UStoryCharacterSlotWidget::StaticClass();
	}
}

AStoryAvatarActor::AStoryAvatarActor()
{
	PrimaryActorTick.bCanEverTick = true;
	PrimaryActorTick.bStartWithTickEnabled = true;

	// Placed by a designer, identical on every machine, never spawned by the plugin. Nothing about
	// a portrait or a talk animation is worth a single replicated byte.
	bReplicates = false;

	AvatarRoot = CreateDefaultSubobject<USceneComponent>(TEXT("AvatarRoot"));
	SetRootComponent(AvatarRoot);

	CharacterMesh = CreateDefaultSubobject<USkeletalMeshComponent>(TEXT("CharacterMesh"));
	CharacterMesh->SetupAttachment(AvatarRoot);
	CharacterMesh->SetCollisionEnabled(ECollisionEnabled::NoCollision);

	// Pinned rather than left at the default. It is a config property any project can override in
	// DefaultEngine.ini, and it is what decides whether an off-screen avatar's bones (the camera
	// focus socket) and morph weights (the mouth) keep reaching the renderer. Anything else leaves
	// the mouth frozen on the frame the camera swings onto it.
	CharacterMesh->VisibilityBasedAnimTickOption = EVisibilityBasedAnimTickOption::AlwaysTickPoseAndRefreshBones;

	ScreenMesh = CreateDefaultSubobject<UStaticMeshComponent>(TEXT("ScreenMesh"));
	ScreenMesh->SetupAttachment(AvatarRoot);
	ScreenMesh->SetCollisionEnabled(ECollisionEnabled::NoCollision);

	PortraitWidget = CreateDefaultSubobject<UWidgetComponent>(TEXT("PortraitWidget"));
	PortraitWidget->SetupAttachment(AvatarRoot);
	PortraitWidget->SetWidgetSpace(EWidgetSpace::World);
	PortraitWidget->SetDrawSize(FVector2D(StoryAvatarLocal::DefaultPortraitDrawSize, StoryAvatarLocal::DefaultPortraitDrawSize));

	// Lifted so the panel hangs at head height rather than half-buried in the floor - the actor is
	// placed on the ground, and a portrait is centred on its component.
	PortraitWidget->SetRelativeLocation(FVector(0.f, 0.f, StoryAvatarLocal::DefaultPortraitDrawSize * 0.5f + 20.f));

	// The quad's normal is its local +X, so a portrait faces whatever the component is pointed at.
	// Two-sided because a camera that walks around a character must not find a hole where the face
	// was, and non-focusable because a portrait is scenery: it must never take the keyboard focus
	// the dialogue widget needs for click-to-advance.
	PortraitWidget->SetTwoSided(true);
	PortraitWidget->SetWindowFocusable(false);

	// The widget is only ticked as a side effect of being painted, and the paint stops the moment
	// the quad leaves the screen. The lip sync itself is driven from this actor's Tick (see
	// SetExternallyTicked), but the render target still has to be redrawn or the face the camera
	// pans back to would be the one it left behind.
	PortraitWidget->SetTickWhenOffscreen(true);
	PortraitWidget->SetTickMode(ETickMode::Enabled);

	FocusPoint = CreateDefaultSubobject<USceneComponent>(TEXT("FocusPoint"));
	FocusPoint->SetupAttachment(AvatarRoot);
	FocusPoint->SetRelativeLocation(FVector(0.f, 0.f, 160.f));
}

void AStoryAvatarActor::BeginPlay()
{
	Super::BeginPlay();

	// A dedicated server runs the conversation without ever seeing it: there is no viewport to
	// render a portrait into and no stage subsystem to register with. Ticking would only burn
	// cycles pushing material parameters nobody will ever look at.
	if (IsRunningDedicatedServer() || GetNetMode() == NM_DedicatedServer)
	{
		SetActorTickEnabled(false);
		return;
	}

	PrimaryActorTick.bTickEvenWhenPaused = bTickWhenPaused;

	if (CharacterMesh)
	{
		CharacterMesh->PrimaryComponentTick.bTickEvenWhenPaused = bTickWhenPaused;
	}

	if (PortraitWidget)
	{
		// Keeps the render target redrawing through a scene that paused the world. The component's
		// timing policy is real time by default, so the widget still gets a sane delta.
		PortraitWidget->PrimaryComponentTick.bTickEvenWhenPaused = bTickWhenPaused;
		PortraitWidget->SetVisibility(bShowPortrait && !bHidePortraitOutsideScenes);
	}

	// A morph target the mesh does not have is silently ignored by the engine - no warning, no
	// crash, just a mouth that never moves. Say so once, here, instead of leaving it to be found
	// in a recording.
	if (!MouthMorphTarget.IsNone() && CharacterMesh)
	{
		if (const USkeletalMesh* Mesh = CharacterMesh->GetSkeletalMeshAsset())
		{
			if (!Mesh->FindMorphTarget(MouthMorphTarget))
			{
				UE_LOG(LogStory, Warning,
					TEXT("Story avatar '%s': mesh '%s' has no morph target '%s'; the mouth will not move."),
					*GetName(), *Mesh->GetName(), *MouthMorphTarget.ToString());
			}
		}
	}

	// Same class of silent failure as the morph target: an unknown socket does not warn, it just
	// hands back the component transform - the character's feet - and the camera spends every
	// scene aiming at the floor.
	if (CharacterMesh && !FocusSocket.IsNone() && CharacterMesh->GetSkeletalMeshAsset()
		&& !CharacterMesh->DoesSocketExist(FocusSocket))
	{
		UE_LOG(LogStory, Warning,
			TEXT("Story avatar '%s': no socket or bone named '%s'; the camera will aim at the FocusPoint component instead."),
			*GetName(), *FocusSocket.ToString());
	}

	// A User Interface material cannot be put on a mesh - Slate's material shaders only compile for
	// that domain, and a mesh section needs Surface - so this is the mistake a designer makes once
	// per project. It renders as a black prop with no other clue.
	if (ScreenMaterialSlot >= 0 && ScreenMaterialOverride)
	{
		if (const UMaterial* BaseMaterial = ScreenMaterialOverride->GetMaterial())
		{
			if (BaseMaterial->MaterialDomain != MD_Surface)
			{
				UE_LOG(LogStory, Warning,
					TEXT("Story avatar '%s': ScreenMaterialOverride '%s' is not a Surface-domain material; the screen prop will not render it. Use a Surface copy of the portrait material with the same parameter names."),
					*GetName(), *ScreenMaterialOverride->GetName());
			}
		}
	}

	// Installed here rather than on the first line. The install re-initialises the mesh's animation,
	// which is a visible snap - and doing it as the scene opens would put that snap on screen at
	// exactly the moment the camera swings onto the face, which is the artefact this whole path
	// exists to remove. By the time any conversation starts the idle is already running.
	if (bUseBlendedAnimation && Animation.IdleAnim && !Animation.SpeakBlendSpace
		&& CharacterMesh && CharacterMesh->GetSkeletalMeshAsset() && !IsDrivenByForeignAnimGraph())
	{
		if (UStoryAvatarAnimInstance* StoryAnim = EnsureStoryAnimInstance())
		{
			StoryAnim->SetIdleAnimation(Animation.IdleAnim, Animation.PlayRate);
		}
	}

	if (UStoryStageSubsystem* Stage = UStoryStageSubsystem::Get(this))
	{
		Stage->RegisterAvatar(this);
	}
}

void AStoryAvatarActor::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
	// Before the teardown below: the subsystem must never hand out an avatar that is on its way
	// out, and the widget it owns is outered to the game instance rather than to this actor - it
	// would happily outlive the level.
	if (UStoryStageSubsystem* Stage = UStoryStageSubsystem::Get(this))
	{
		Stage->UnregisterAvatar(this);
	}

	// Handed back exactly as it was found. The mesh may well outlive this actor's involvement with
	// it - a pooled character, an actor re-registered by level streaming - and leaving somebody
	// else's rig on the plugin's anim instance would be a lasting change from a temporary one.
	if (bAnimationModeCaptured && CharacterMesh
		&& Cast<UStoryAvatarAnimInstance>(CharacterMesh->GetAnimInstance()) != nullptr)
	{
		CharacterMesh->SetAnimInstanceClass(PreviousAnimClass);
		CharacterMesh->SetAnimationMode(PreviousAnimationMode);
		bAnimationModeCaptured = false;
	}

	if (SlotWidget)
	{
		SlotWidget->OnSlotSpeakingChanged.RemoveDynamic(this, &AStoryAvatarActor::HandleSlotSpeakingChanged);

		// Cuts a voice-over that is still playing and closes the mouth on the material, which
		// matters because the MID may be referenced by a screen prop that outlives this actor.
		SlotWidget->EndSpeaking(true);
		SlotWidget->ResetLipSync();
	}

	Super::EndPlay(EndPlayReason);
}

void AStoryAvatarActor::Tick(float DeltaSeconds)
{
	Super::Tick(DeltaSeconds);

	if (!SlotWidget)
	{
		return;
	}

	// The slot's own NativeTick is off (SetExternallyTicked): a widget inside a widget component
	// only ticks on frames it is painted, and a mouth that stops moving because the camera looked
	// away is not a mouth, it is a bug.
	SlotWidget->TickPresentation(DeltaSeconds);

	if (!CharacterMesh || !CharacterMesh->GetSkeletalMeshAsset())
	{
		return;
	}

	if (!MouthMorphTarget.IsNone())
	{
		CharacterMesh->SetMorphTarget(MouthMorphTarget, SlotWidget->GetMouthOpen() * MouthMorphScale);
	}

	TickProceduralMotion(DeltaSeconds);

	// Blend-space avatars chase the speaking state rather than cutting to it. Only meaningful on
	// the single-node path; an Anim Blueprint owns its own blending.
	if (Animation.SpeakBlendSpace && CharacterMesh->GetAnimationMode() == EAnimationMode::AnimationSingleNode)
	{
		if (UAnimSingleNodeInstance* SingleNode = CharacterMesh->GetSingleNodeInstance())
		{
			BlendSpaceAlpha = FMath::FInterpTo(BlendSpaceAlpha, bSpeaking ? 1.f : 0.f, DeltaSeconds,
				FMath::Max(0.5f, Animation.BlendSpaceInterpSpeed));

			SingleNode->SetBlendSpacePosition(FVector(BlendSpaceAlpha, 0.f, 0.f));
		}
	}
}

// ---------------------------------------------------------------------------------------------
// Scene lifetime
// ---------------------------------------------------------------------------------------------

void AStoryAvatarActor::EnterScene(const FStoryCharacterRow& InCharacterRow)
{
	UStoryCharacterSlotWidget* Slot = EnsureSlotWidget();
	if (!Slot)
	{
		return;
	}

	// Set before SetupCharacter so the first line of the scene is already spatialised. A null
	// attachment restores the flat 2D playback the on-screen portraits use.
	USceneComponent* VoiceAnchor = nullptr;
	if (bSpatialiseVoice)
	{
		VoiceAnchor = (CharacterMesh && CharacterMesh->GetSkeletalMeshAsset())
			? static_cast<USceneComponent*>(CharacterMesh)
			: static_cast<USceneComponent*>(FocusPoint);
	}
	Slot->SetVoiceAttachment(VoiceAnchor, VoiceAttenuation);

	Slot->SetupCharacter(SpeakerId, InCharacterRow);

	// After SetupCharacter, never before: binding the lip-sync driver to a new character clears
	// its mirror list, so a mirror registered earlier would be dropped on the floor.
	ApplyScreenMaterial();

	SetPresentationVisible(true);

	bSpeaking = false;
	BlendSpaceAlpha = 0.f;
	ApplyAnimation(false);

	if (!bInScene)
	{
		bInScene = true;
		OnAvatarSceneChanged(true);
	}
}

void AStoryAvatarActor::LeaveScene()
{
	if (!bInScene)
	{
		return;
	}

	bInScene = false;

	if (SlotWidget)
	{
		// The hard stop. EndSpeaking(false) elsewhere lets a voice ring out past its line; here the
		// scene is over and anything still playing has to go with it.
		SlotWidget->EndSpeaking(true);
		SlotWidget->SetActiveSpeaker(false);
		SlotWidget->ResetLipSync();
	}

	if (CharacterMesh && !MouthMorphTarget.IsNone() && CharacterMesh->GetSkeletalMeshAsset())
	{
		CharacterMesh->SetMorphTarget(MouthMorphTarget, 0.f);
	}

	bSpeaking = false;
	BlendSpaceAlpha = 0.f;
	ApplyAnimation(false);

	SetPresentationVisible(!bHidePortraitOutsideScenes);

	OnAvatarSceneChanged(false);
}

// ---------------------------------------------------------------------------------------------
// Queries
// ---------------------------------------------------------------------------------------------

float AStoryAvatarActor::GetEmotionValue() const
{
	return SlotWidget ? SlotWidget->GetEmotionValue() : 0.f;
}

float AStoryAvatarActor::GetMouthOpen() const
{
	return SlotWidget ? SlotWidget->GetMouthOpen() : 0.f;
}

FVector AStoryAvatarActor::GetFocusLocation() const
{
	if (CharacterMesh && !FocusSocket.IsNone() && CharacterMesh->DoesSocketExist(FocusSocket))
	{
		// A socket read before the pose has been evaluated hands back the identity transform, which
		// would aim the camera at the world origin. The component-space array is empty until the
		// first evaluation, so it doubles as the "are the bones real yet" test - and the location is
		// checked as well, because a bone transform can come back as identity on its own.
		if (CharacterMesh->GetComponentSpaceTransforms().Num() > 0)
		{
			const FVector SocketLocation = CharacterMesh->GetSocketLocation(FocusSocket);

			if (!SocketLocation.IsNearlyZero())
			{
				return SocketLocation;
			}
		}
	}

	if (FocusPoint)
	{
		return FocusPoint->GetComponentLocation();
	}

	return GetActorLocation();
}

// ---------------------------------------------------------------------------------------------
// Internals
// ---------------------------------------------------------------------------------------------

UStoryCharacterSlotWidget* AStoryAvatarActor::EnsureSlotWidget()
{
	if (SlotWidget)
	{
		return SlotWidget;
	}

	UWorld* World = GetWorld();

	// No viewport, no Slate, nothing to render into. The authority of a dedicated server runs the
	// conversation without ever seeing it.
	if (!World || World->bIsTearingDown || IsRunningDedicatedServer())
	{
		return nullptr;
	}

	const TSubclassOf<UStoryCharacterSlotWidget> SlotClass = StoryAvatarLocal::ResolveSlotClass(PortraitWidgetClass);

	// The world form, not the player-controller form: on a networked client a level-placed actor's
	// BeginPlay usually runs before the local controller exists, and the controller overload hard
	// requires one. The widget is outered to the game instance, which is why EndPlay releases it
	// by hand rather than trusting the level to take it down.
	SlotWidget = CreateWidget<UStoryCharacterSlotWidget>(World, SlotClass);
	if (!SlotWidget)
	{
		UE_LOG(LogStory, Warning, TEXT("Story avatar '%s': could not create its portrait slot widget."), *GetName());
		return nullptr;
	}

	SlotWidget->SetExternallyTicked(true);
	SlotWidget->OnSlotSpeakingChanged.AddUniqueDynamic(this, &AStoryAvatarActor::HandleSlotSpeakingChanged);

	// Exactly once, ever. Every SetWidget call re-creates the component's virtual window and leaks
	// the previous one into Slate's registry for the lifetime of the process, and it silently
	// replaces the quad's material instance along the way.
	if (bShowPortrait && PortraitWidget)
	{
		PortraitWidget->SetWidget(SlotWidget);

		// After SetWidget, because that is what turns the slot into Slate - and the portrait has to
		// fill the quad here. On a panel standing in the room the quad already *is* the frame, so a
		// thumbnail centred in a padded box with a caption underneath wastes most of the face.
		SlotWidget->ApplyPortraitPresentation(/*bFillFrame=*/ true, bShowNameOnPortrait, PortraitWidget->GetDrawSize());
	}

	return SlotWidget;
}

bool AStoryAvatarActor::TickProceduralMotion(float DeltaSeconds)
{
	if (!bProceduralMotionWhenUnanimated || !CharacterMesh)
	{
		return false;
	}

	// Only for a mesh that would otherwise stand perfectly still. An Anim Blueprint or an authored
	// idle is always left alone - a plugin that quietly shakes somebody else's animation is worse
	// than one that does nothing.
	//
	// The mode alone is not the test: a SkeletalMeshComponent defaults to AnimationBlueprint mode
	// with **no anim class set**, which animates nothing. Asking only for the mode excluded exactly
	// the case this function exists for, and the first build produced no motion at all.
	const bool bHasAnimBlueprint =
		CharacterMesh->GetAnimationMode() == EAnimationMode::AnimationBlueprint
		&& CharacterMesh->GetAnimClass() != nullptr;

	const bool bDrivenElsewhere =
		bHasAnimBlueprint
		|| Animation.IdleAnim != nullptr
		|| Animation.SpeakBlendSpace != nullptr;

	if (bDrivenElsewhere)
	{
		return false;
	}

	if (!bMeshRestCaptured)
	{
		MeshRestLocation = CharacterMesh->GetRelativeLocation();
		MeshRestRotation = CharacterMesh->GetRelativeRotation();
		bMeshRestCaptured = true;
	}

	ProceduralPhase += DeltaSeconds;

	// Eased rather than switched: a character that snaps into motion the instant a line starts
	// reads as a glitch, not as somebody beginning to talk.
	ProceduralSpeakBlend = FMath::FInterpTo(ProceduralSpeakBlend, bSpeaking ? 1.f : 0.f, DeltaSeconds, 3.5f);

	const float Amount = FMath::Max(IdleMotionAmount, 0.f)
		* FMath::Lerp(1.f, FMath::Max(SpeakMotionAmount, 1.f), ProceduralSpeakBlend);

	// Three rates that do not divide into each other, so the loop never lands on itself and the
	// motion does not read as a metronome.
	const float Breath = FMath::Sin(ProceduralPhase * 1.13f);
	const float SwayA  = FMath::Sin(ProceduralPhase * 0.67f);
	const float SwayB  = FMath::Sin(ProceduralPhase * 0.41f + 1.7f);

	// While speaking there is a faster nod on top - that is the part a viewer reads as talking.
	const float Nod = FMath::Sin(ProceduralPhase * 5.9f) * ProceduralSpeakBlend;

	const FVector Offset(
		SwayB * 0.35f * Amount,
		SwayA * 0.45f * Amount,
		(Breath * 0.6f + Nod * 0.5f) * Amount);

	const FRotator Twist(
		(Breath * 0.35f + Nod * 1.10f) * Amount,   // Pitch: Atmen und Nicken
		SwayA * 0.55f * Amount,                    // Yaw:   leichtes Drehen
		SwayB * 0.30f * Amount);                   // Roll:  Gewichtsverlagerung

	CharacterMesh->SetRelativeLocationAndRotation(MeshRestLocation + Offset, MeshRestRotation + Twist);

	// Verbose, weil es pro Frame feuert. Ohne diese Zeile ist die Bewegung nicht nachweisbar:
	// ein Standbild zeigt sie nicht, und eine Frame-Differenz ertrinkt in Raumlicht und
	// Temporal-AA (beides gemessen). Aufruf: -LogCmds="LogStory Verbose".
	UE_LOG(LogStory, Verbose,
		TEXT("[Story] Avatar '%s' procedural: offset (%.2f, %.2f, %.2f) twist (%.2f, %.2f, %.2f) speak %.2f"),
		*SpeakerId.ToString(), Offset.X, Offset.Y, Offset.Z,
		Twist.Pitch, Twist.Yaw, Twist.Roll, ProceduralSpeakBlend);

	return true;
}

void AStoryAvatarActor::HandleSlotSpeakingChanged(bool bIsSpeaking)
{
	if (bSpeaking == bIsSpeaking)
	{
		return;
	}

	bSpeaking = bIsSpeaking;

	if (bIsSpeaking)
	{
		// Advanced per line rather than per scene, so a character with several takes does not spend
		// a long conversation looping one of them.
		++SpeakAnimCursor;
	}

	ApplyAnimation(bIsSpeaking);

	OnAvatarSpeakingChanged(bIsSpeaking);
}

void AStoryAvatarActor::ApplyScreenMaterial()
{
	if (!ScreenMesh || ScreenMaterialSlot < 0 || !ScreenMaterialOverride || !SlotWidget)
	{
		return;
	}

	ScreenMID = UMaterialInstanceDynamic::Create(ScreenMaterialOverride, this);
	if (!ScreenMID)
	{
		UE_LOG(LogStory, Warning, TEXT("Story avatar '%s': could not instance the screen material."), *GetName());
		return;
	}

	ScreenMesh->SetMaterial(ScreenMaterialSlot, ScreenMID);

	// The same parameters as the portrait, written by the same driver on the same frame. The two
	// materials cannot be the same asset - a UMG brush needs the User Interface domain and a mesh
	// slot needs Surface - so what is shared is the parameter names, not the material.
	SlotWidget->AddLipSyncMirror(ScreenMID);
}

bool AStoryAvatarActor::IsDrivenByForeignAnimGraph() const
{
	if (!CharacterMesh)
	{
		return false;
	}

	// Our own instance is not "somebody else's graph" - it is the thing this actor installed.
	UClass* AnimClass = CharacterMesh->AnimClass;
	if (AnimClass && AnimClass != UStoryAvatarAnimInstance::StaticClass())
	{
		return true;
	}

	// Custom mode means a third system is evaluating the pose; hands off there too.
	if (CharacterMesh->GetAnimationMode() == EAnimationMode::AnimationCustomMode)
	{
		return true;
	}

	// "Use Animation Asset" in the details panel is a deliberate choice as much as an Anim
	// Blueprint is - a shopkeeper polishing a glass is somebody's ambient loop, and replacing it
	// the first time that character speaks would leave it replaced for the rest of the level.
	if (!bOverrideAuthoredAnimation
		&& CharacterMesh->GetAnimationMode() == EAnimationMode::AnimationSingleNode
		&& CharacterMesh->AnimationData.AnimToPlay != nullptr)
	{
		return true;
	}

	return false;
}

void AStoryAvatarActor::ApplyAnimation(bool bIsSpeaking)
{
	if (!CharacterMesh || !CharacterMesh->GetSkeletalMeshAsset())
	{
		return;
	}

	// A mesh running its own graph is the user's, not ours. PlayAnimation would force the component
	// into single-node mode, and that clears the anim instance outright - the Anim Blueprint would
	// be gone for the rest of the level. Such a mesh reads IsSpeaking()/GetEmotionValue() instead.
	if (IsDrivenByForeignAnimGraph())
	{
		return;
	}

	// The one path that actually cross-fades, and therefore the default: the idle runs underneath
	// the whole time and the talk animation is blended over it as a montage. Everything below is
	// either an explicit blend-space choice or the old cut, kept for meshes with no idle to blend
	// from. Precedence, top to bottom: foreign anim graph, blend space, built-in blend, hard cut.
	if (bUseBlendedAnimation && Animation.IdleAnim && !Animation.SpeakBlendSpace)
	{
		if (UStoryAvatarAnimInstance* StoryAnim = EnsureStoryAnimInstance())
		{
			StoryAnim->SetIdleAnimation(Animation.IdleAnim, Animation.PlayRate);

			if (bIsSpeaking)
			{
				UAnimSequence* Speak = nullptr;
				if (Animation.SpeakAnims.Num() > 0)
				{
					Speak = Animation.SpeakAnims[FMath::Abs(SpeakAnimCursor) % Animation.SpeakAnims.Num()];
				}

				StoryAnim->StartSpeaking(Speak, Animation.BlendSeconds, Animation.BlendSeconds, Animation.PlayRate);
			}
			else
			{
				StoryAnim->StopSpeaking(Animation.BlendSeconds);
			}

			return;
		}
	}

	if (Animation.SpeakBlendSpace)
	{
		// Set once and then driven by position from Tick; re-playing it every line would restart
		// the blend and undo the smoothing it exists for.
		if (CharacterMesh->GetSingleNodeInstance() == nullptr
			|| CharacterMesh->GetSingleNodeInstance()->GetAnimationAsset() != Animation.SpeakBlendSpace)
		{
			CharacterMesh->PlayAnimation(Animation.SpeakBlendSpace, true);
			CharacterMesh->SetPlayRate(Animation.PlayRate);
		}

		return;
	}

	UAnimSequence* Next = nullptr;

	if (bIsSpeaking && Animation.SpeakAnims.Num() > 0)
	{
		const int32 Index = FMath::Abs(SpeakAnimCursor) % Animation.SpeakAnims.Num();
		Next = Animation.SpeakAnims[Index];
	}
	else if (!bIsSpeaking)
	{
		Next = Animation.IdleAnim;
	}

	if (!Next)
	{
		// Nothing authored for this state. Leaving whatever is playing alone beats snapping the
		// character to its reference pose.
		return;
	}

	CharacterMesh->PlayAnimation(Next, true);
	CharacterMesh->SetPlayRate(Animation.PlayRate);
}

UStoryAvatarAnimInstance* AStoryAvatarActor::EnsureStoryAnimInstance()
{
	if (!CharacterMesh)
	{
		return nullptr;
	}

	if (UStoryAvatarAnimInstance* Existing = Cast<UStoryAvatarAnimInstance>(CharacterMesh->GetAnimInstance()))
	{
		return Existing;
	}

	// Remembered before the first install so the mesh can be handed back exactly as it was found.
	if (!bAnimationModeCaptured)
	{
		PreviousAnimationMode = CharacterMesh->GetAnimationMode();
		PreviousAnimClass = CharacterMesh->AnimClass;
		bAnimationModeCaptured = true;
	}

	// Installed once and left alone. SetAnimInstanceClass re-runs InitAnim, so calling it every line
	// would restart the idle - and the whole point of this path is that the idle never restarts.
	CharacterMesh->SetAnimationMode(EAnimationMode::AnimationBlueprint);
	CharacterMesh->SetAnimInstanceClass(UStoryAvatarAnimInstance::StaticClass());

	return Cast<UStoryAvatarAnimInstance>(CharacterMesh->GetAnimInstance());
}

void AStoryAvatarActor::SetPresentationVisible(bool bVisible)
{
	if (PortraitWidget)
	{
		PortraitWidget->SetVisibility(bShowPortrait && bVisible);
	}

	// ScreenMesh is deliberately left alone: it is a prop a designer placed, and geometry that
	// vanishes between conversations is a worse surprise than a dark screen.
}
