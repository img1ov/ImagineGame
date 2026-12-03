#include "Character/Ragdoll/IMGRagdollComponent.h"
#include "Character/Ragdoll/IMGRagdollDebug.h"
#include "Character/Ragdoll/IMGRagdollMeshState.h"

#include "AbilitySystem/IMGAbilitySystemComponent.h"
#include "Character/IMGCharacterMovementComponent.h"
#include "Components/SkeletalMeshComponent.h"
#include "Cosmetics/IMGPawnComponent_CharacterParts.h"
#include "GameFramework/Character.h"
#include "IMGLogChannels.h"
#include "Net/UnrealNetwork.h"
#include "PhysicsEngine/BodyInstance.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(IMGRagdollComponent)

namespace IMGRagdollCoordinator
{
	constexpr double MinTorsoPlanarDistanceSq = 1.0;
}

void UIMGRagdollComponent::FExternalTransitionTracker::ObserveSession(uint16 Session)
{
	if (ObservedSession != Session)
	{
		ObservedSession = Session;
		ReadyRevision = 0;
		ReleasedRevision = 0;
	}
}

void UIMGRagdollComponent::FExternalTransitionTracker::Reset()
{
	ObservedSession = 0;
	ReadyRevision = 0;
	ReleasedRevision = 0;
}

UIMGRagdollComponent::UIMGRagdollComponent(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	SetIsReplicatedByDefault(true);
	bAutoActivate = true;
	PrimaryComponentTick.bCanEverTick = true;
	PrimaryComponentTick.bStartWithTickEnabled = false;
	PrimaryComponentTick.TickGroup = TG_PostPhysics;
	BodyPrePhysicsTick.bCanEverTick = true;
	BodyPrePhysicsTick.bStartWithTickEnabled = false;
	BodyPrePhysicsTick.TickGroup = TG_PrePhysics;
	BodyFrameTick.bCanEverTick = true;
	BodyFrameTick.bStartWithTickEnabled = false;
	BodyFrameTick.TickGroup = TG_PrePhysics;
}

UIMGRagdollComponent::~UIMGRagdollComponent() = default;

void UIMGRagdollComponent::RegisterComponentTickFunctions(bool bRegister)
{
	Super::RegisterComponentTickFunctions(bRegister);
	if (bRegister)
	{
		if (SetupActorComponentTickFunction(&BodyFrameTick))
		{
			BodyFrameTick.Target = this;
		}
		if (SetupActorComponentTickFunction(&BodyPrePhysicsTick))
		{
			BodyPrePhysicsTick.Target = this;
		}
		PrimaryComponentTick.AddPrerequisite(this, BodyPrePhysicsTick);
	}
	else
	{
		PrimaryComponentTick.RemovePrerequisite(this, BodyPrePhysicsTick);
		BodyPrePhysicsTick.UnRegisterTickFunction();
		BodyFrameTick.UnRegisterTickFunction();
	}
}

void UIMGRagdollComponent::SetExecutionTickEnabled(bool bEnabled)
{
	bEnabled |= ShouldRunDefaultBodySimulation() || HasActiveRecoveryPoseBlend();
	SetComponentTickEnabled(bEnabled);
	BodyPrePhysicsTick.SetTickFunctionEnable(bEnabled);
	BodyFrameTick.SetTickFunctionEnable(bEnabled && ActiveState.Phase == ERagdollPhase::Simulating);
}

UIMGRagdollComponent* UIMGRagdollComponent::FindRagdollComponent(const AActor* Actor)
{
	if (!IsValid(Actor))
	{
		return nullptr;
	}

	TInlineComponentArray<UIMGRagdollComponent*, 4> Components;
	Actor->GetComponents(Components);
	for (UIMGRagdollComponent* Component : Components)
	{
		if (IsValid(Component)
			&& Component->IsRegistered()
			&& Component->IsActive()
			&& !Component->IsBeingDestroyed()
			&& Component->Movement.IsValid())
		{
			return Component;
		}
	}
	return nullptr;
}

void UIMGRagdollComponent::BeginPlay()
{
	Initialize();
	Super::BeginPlay();
	if (IsRegistered() && !IsBeingDestroyed() && !Movement.IsValid())
	{
		Initialize();
	}
}

void UIMGRagdollComponent::OnRegister()
{
	Super::OnRegister();
	if (HasBegunPlay())
	{
		Initialize();
	}
}

bool UIMGRagdollComponent::Initialize()
{
	if (bTearingDown
		|| !IsRegistered()
		|| !IsActive()
		|| IsBeingDestroyed()
		|| !GetOwner()
		|| GetOwner()->IsActorBeingDestroyed())
	{
		return false;
	}

	ACharacter* OwnerCharacter = Cast<ACharacter>(GetOwner());
	UIMGCharacterMovementComponent* OwnerMovement = OwnerCharacter
		? Cast<UIMGCharacterMovementComponent>(OwnerCharacter->GetCharacterMovement())
		: nullptr;
	if (!IsValid(OwnerMovement) || OwnerMovement->IsBeingDestroyed())
	{
		return false;
	}

	TInlineComponentArray<UIMGRagdollComponent*, 4> Components;
	GetOwner()->GetComponents(Components);
	for (const UIMGRagdollComponent* Other : Components)
	{
		if (Other != this && Other->Movement.IsValid() && !Other->bTearingDown)
		{
			return false;
		}
	}

	if (Movement.IsValid() && Movement.Get() != OwnerMovement)
	{
		TearDown();
		if (!IsRegistered()
			|| !IsActive()
			|| IsBeingDestroyed()
			|| !IsValid(OwnerMovement)
			|| !IsValid(OwnerCharacter)
			|| OwnerCharacter->IsActorBeingDestroyed())
		{
			return false;
		}
	}

	Character = OwnerCharacter;
	Movement = OwnerMovement;
	OwnerMovement->OnRagdollMovementUpdated.AddUniqueDynamic(this, &ThisClass::HandleMovementUpdated);
	if (!CapsuleCorrectionHandle.IsValid())
	{
		CapsuleCorrectionHandle = OwnerMovement->RagdollCapsuleCorrection.AddUObject(this, &ThisClass::HandleCapsuleCorrection);
	}
	AddTickPrerequisiteComponent(OwnerMovement);
	BodyPrePhysicsTick.AddPrerequisite(OwnerMovement, OwnerMovement->PrimaryComponentTick);
	BodyFrameTick.AddPrerequisite(OwnerMovement, OwnerMovement->PrimaryComponentTick);
	RefreshMeshObservation(/*bForcePartsLookup=*/true);
	InitializeRecoveryPresentation();
	HandleMovementUpdated();
	return true;
}

void UIMGRagdollComponent::Activate(bool bReset)
{
	Super::Activate(bReset);
	if (HasBegunPlay())
	{
		Initialize();
	}
}

void UIMGRagdollComponent::Deactivate()
{
	TearDown();
#if IMG_RAGDOLL_DEBUG_ENABLED
	IMGRagdollDebug::ReleaseActor(GetOwner());
#endif
	Super::Deactivate();
}

void UIMGRagdollComponent::OnRep_IsActive()
{
	Super::OnRep_IsActive();
	if (IsActive() && HasBegunPlay())
	{
		Initialize();
	}
	else if (!IsActive())
	{
		TearDown();
#if IMG_RAGDOLL_DEBUG_ENABLED
		IMGRagdollDebug::ReleaseActor(GetOwner());
#endif
	}
}

void UIMGRagdollComponent::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
	TearDown();
#if IMG_RAGDOLL_DEBUG_ENABLED
	IMGRagdollDebug::ReleaseActor(GetOwner());
#endif
	Super::EndPlay(EndPlayReason);
}

void UIMGRagdollComponent::OnUnregister()
{
	TearDown();
#if IMG_RAGDOLL_DEBUG_ENABLED
	IMGRagdollDebug::ReleaseActor(GetOwner());
#endif
	Super::OnUnregister();
}

void UIMGRagdollComponent::TearDown()
{
	if (bTearingDown)
	{
		return;
	}

	TGuardValue<bool> TearDownGuard(bTearingDown, true);
	const bool bPreserveTeardownMovement = IsBeingDestroyed()
		|| !GetOwner()
		|| GetOwner()->IsActorBeingDestroyed()
		|| !Movement.IsValid()
		|| Movement->IsBeingDestroyed()
		|| Movement->MovementMode == MOVE_None;
	if (bPreserveTeardownMovement)
	{
		DiscardRecoveryPrediction();
	}
	else
	{
		RejectRecoveryPrediction(RecoveryPrediction.Session, RecoveryPrediction.Attempt);
	}
	ReleaseRecoveryPresentation();
	const bool bPendingTransition = ActiveState.bExternalTransition
		&& TransitionTracker.ReleasedRevision != ActiveState.Revision
		&& (BodySessionState.Session != 0 || TransitionTracker.ReadyRevision == ActiveState.Revision);

	SetExecutionTickEnabled(false);

	if (Movement.IsValid())
	{
		const int32 InputSession = Movement->GetRagdollMovementSession();
		Movement->OnRagdollMovementUpdated.RemoveDynamic(this, &ThisClass::HandleMovementUpdated);
		Movement->RagdollCapsuleCorrection.Remove(CapsuleCorrectionHandle);
		RemoveTickPrerequisiteComponent(Movement.Get());
		BodyPrePhysicsTick.RemovePrerequisite(Movement.Get(), Movement->PrimaryComponentTick);
		BodyFrameTick.RemovePrerequisite(Movement.Get(), Movement->PrimaryComponentTick);

		// Removing a coordinator must not terminate a session started by another caller.
		// Retain our cached target until the owned session has checked its safe exit.
		if (GetOwner() && GetOwner()->HasAuthority() && OwnedSession != 0)
		{
			Movement->StopRagdollMovement(ERagdollEndReason::Unavailable, OwnedSession);
		}
		if (Movement.IsValid())
		{
			Movement->ClearRagdollFollowTarget(this, InputSession);
		}
	}

	CapsuleCorrectionHandle.Reset();
	const bool bKeepBody = bKeepBodyWhenMovementDisabled && Movement.IsValid() && Movement->MovementMode == MOVE_None;
	ReleaseBody(bKeepBody, bKeepBody);
	ReleaseBodyResources();

	RestartPose.Reset();
	BodyStartFailure.Reset();
	TransitionTracker.Reset();
	if (LocalSession != 0 || bPendingTransition)
	{
		SetBodyIssue(ERagdollBodyIssue::ExecutionUnavailable);
	}
	OwnedSession = 0;

	if (SampledMesh.IsValid())
	{
		SampledMesh->UnregisterOnPhysicsCreatedDelegate(PhysicsCreatedHandle);
		RemoveTickPrerequisiteComponent(SampledMesh.Get());
		BodyPrePhysicsTick.RemovePrerequisite(SampledMesh.Get(), SampledMesh->PrimaryComponentTick);
		SampledMesh->PrimaryComponentTick.RemovePrerequisite(this, BodyFrameTick);
	}
	PhysicsCreatedHandle.Reset();

	if (ObservedParts.IsValid())
	{
		ObservedParts->OnCharacterPartsChanged.RemoveDynamic(this, &ThisClass::HandleCharacterPartsChanged);
	}
	ObservedParts.Reset();
	SampledMesh.Reset();
	Movement.Reset();
	Character.Reset();

	ActiveState.Phase = ERagdollPhase::Inactive;
	EndLocalSession(ERagdollEndReason::Unavailable);
	RefreshRagdollPresentation(0.f);
}

bool UIMGRagdollComponent::IsRagdollAvailable() const
{
	return !bTearingDown
		&& IsRegistered()
		&& IsActive()
		&& !IsBeingDestroyed()
		&& Character.IsValid()
		&& Movement.IsValid()
		&& Character->GetCharacterMovement() == Movement.Get()
		&& !Character->IsActorBeingDestroyed()
		&& !Movement->IsBeingDestroyed()
		&& Movement->IsRegistered()
		&& Movement->IsActive()
		&& Movement->UpdatedComponent
		&& Movement->MovementMode != MOVE_None
		&& !Movement->UpdatedComponent->IsSimulatingPhysics();
}

bool UIMGRagdollComponent::StartRagdoll(FVector AdditionalVelocity)
{
	if (bTransitioning || !IsRagdollAvailable() || !GetOwner()->HasAuthority())
	{
		return false;
	}
	if (!IsRagdollReady())
	{
		SetBodyIssue(ERagdollBodyIssue::ExecutionNotReady);
		return false;
	}

	const TWeakObjectPtr<UIMGCharacterMovementComponent> StartedMovement = Movement;
	const uint16 PreviousSession = Movement->GetRagdollMovementState().Session;
	bool bStarted = false;
	{
		TGuardValue<bool> Transition(bTransitioning, true);
		bStarted = Movement->StartRagdollMovement(Settings, AdditionalVelocity);
	}
	if (!StartedMovement.IsValid())
	{
		return false;
	}

	const uint16 Session = StartedMovement->GetRagdollMovementState().Session;
	if (bStarted && Session != PreviousSession)
	{
		if (!IsRagdollAvailable() || Movement != StartedMovement)
		{
			StartedMovement->StopRagdollMovement(ERagdollEndReason::Unavailable, Session);
			return false;
		}
		OwnedSession = Session;
	}

	// Immediately reconcile so authority/listen hosts enter body simulation and sample on the entry frame.
	if (bStarted && IsRagdollAvailable())
	{
		ReconcileState();
		if (IsRagdollAvailable())
		{
			SampleTarget();
		}
	}

	return bStarted
		&& IsRagdollAvailable()
		&& ActiveState.Session == Session
		&& ActiveState.Phase == ERagdollPhase::Simulating;
}

bool UIMGRagdollComponent::BeginRecovery(int32 ExpectedSession)
{
	if (bTransitioning
		|| !IsRagdollAvailable()
		|| !GetOwner()->HasAuthority()
		|| ExpectedSession == 0
		|| ExpectedSession != ActiveState.Session
		|| ActiveState.Phase != ERagdollPhase::Simulating)
	{
		return false;
	}

	TGuardValue<bool> Transition(bTransitioning, true);
	return Movement->RecoverRagdollMovement(ExpectedSession);
}

bool UIMGRagdollComponent::QueryRecovery(
	int32 ExpectedSession,
	FTransform& OutTransform,
	ERagdollIssue& OutIssue,
	FVector BodyLocalOffset) const
{
	OutTransform = FTransform::Identity;
	OutIssue = ERagdollIssue::Unavailable;
	return IsRagdollAvailable() && Movement->QueryRagdollRecovery(ExpectedSession, OutTransform, OutIssue, BodyLocalOffset);
}

bool UIMGRagdollComponent::BeginRecoveryAt(int32 ExpectedSession, const FTransform& Transform, FVector BodyLocalOffset)
{
	if (bTransitioning || !IsRagdollAvailable() || !GetOwner()->HasAuthority())
	{
		return false;
	}

	TGuardValue<bool> Transition(bTransitioning, true);
	return Movement->RecoverRagdollMovementAt(ExpectedSession, Transform, BodyLocalOffset);
}

bool UIMGRagdollComponent::AbortRagdoll(int32 ExpectedSession, bool bForce)
{
	return ExpectedSession != 0
		&& Movement.IsValid()
		&& Movement->StopRagdollMovement(
			bForce ? ERagdollEndReason::Unavailable : ERagdollEndReason::Interrupted,
			ExpectedSession);
}

bool UIMGRagdollComponent::BeginTransitionAt(
	int32 ExpectedSession,
	const FRagdollTransitionRequest& Request,
	int32& OutTransitionRevision)
{
	OutTransitionRevision = 0;
	if (bTransitioning || !IsRagdollAvailable() || !GetOwner()->HasAuthority())
	{
		return false;
	}

	TGuardValue<bool> Transition(bTransitioning, true);
	return Movement->TransitionRagdollMovementAt(ExpectedSession, Request, OutTransitionRevision);
}

bool UIMGRagdollComponent::QueryTransition(
	int32 ExpectedSession,
	const FRagdollTransitionRequest& Request,
	ERagdollIssue& OutIssue) const
{
	OutIssue = ERagdollIssue::Unavailable;
	return IsRagdollAvailable() && Movement->QueryRagdollTransition(ExpectedSession, Request, OutIssue);
}

bool UIMGRagdollComponent::IsTransitionReady(int32 ExpectedSession, int32 ExpectedRevision) const
{
	return IsRagdollAvailable() && Movement->IsRagdollTransitionReady(ExpectedSession, ExpectedRevision);
}

bool UIMGRagdollComponent::GetTransitionMovement(
	int32 ExpectedSession,
	int32 ExpectedRevision,
	TEnumAsByte<EMovementMode>& OutMode,
	uint8& OutCustomMode,
	FVector& OutVelocity) const
{
	OutMode = MOVE_None;
	OutCustomMode = 0;
	OutVelocity = FVector::ZeroVector;
	if (!IsRagdollAvailable()
		|| ExpectedSession == 0
		|| ExpectedSession != ActiveState.Session
		|| ExpectedRevision == 0
		|| ExpectedRevision != ActiveState.Revision
		|| !ActiveState.bExternalTransition)
	{
		return false;
	}

	OutMode = ActiveState.TransitionMode;
	OutCustomMode = ActiveState.TransitionCustomMode;
	OutVelocity = ActiveState.TransitionVelocity;
	return true;
}

void UIMGRagdollComponent::ReconcileExternalTransition()
{
	const uint16 Session = ActiveState.Session;
	const uint16 Revision = ActiveState.Revision;
	const auto IsCurrentTransition = [this, Session, Revision]()
	{
		return !bTearingDown
			&& IsRegistered()
			&& IsActive()
			&& !IsBeingDestroyed()
			&& Character.IsValid()
			&& Movement.IsValid()
			&& ActiveState.Session == Session
			&& ActiveState.Revision == Revision
			&& ActiveState.bExternalTransition;
	};

	if (BodySessionState.Session != 0 && BodySessionState.Session != Session)
	{
		EndLocalSession(ERagdollEndReason::Interrupted);
	}
	if (!IsCurrentTransition())
	{
		return;
	}

	if (!IsRagdollAvailable())
	{
		EndLocalSession(ERagdollEndReason::Unavailable);
		if (!IsCurrentTransition())
		{
			return;
		}
		TransitionTracker.ReleasedRevision = Revision;
		TransitionTracker.ReadyRevision = Revision;
		SetBodyIssue(ERagdollBodyIssue::ExecutionUnavailable);
		if (IsCurrentTransition())
		{
			SetExecutionTickEnabled(false);
		}
		return;
	}

	if (!ValidateActiveBodyAttachmentAndResources() || !IsCurrentTransition())
	{
		return;
	}

	if (!IsTransitionReady(Session, Revision))
	{
		const bool bTargetMode = Movement->MovementMode == ActiveState.TransitionMode
			&& (Movement->MovementMode != MOVE_Custom || Movement->CustomMovementMode == ActiveState.TransitionCustomMode);
		// A retained body does not prove native movement has received this transition yet.
		const bool bCanDetectSupersession = TransitionTracker.ReadyRevision == Revision || Character->HasAuthority();
		if (bCanDetectSupersession && !Movement->IsRagdollMovementMode() && !bTargetMode)
		{
			// Native movement has already handed control to a different action. Do not retain a frozen old body.
			EndLocalSession(ERagdollEndReason::Transferred);
			if (!IsCurrentTransition())
			{
				return;
			}
			TransitionTracker.ReleasedRevision = Revision;
			TransitionTracker.ReadyRevision = Revision;
			SetBodyIssue(ERagdollBodyIssue::TransitionSuperseded);
			if (!IsCurrentTransition())
			{
				return;
			}
		}
		if (IsRegistered() && IsActive())
		{
			SetExecutionTickEnabled(BodySessionState.Session != 0);
		}
		return;
	}

	if (TransitionTracker.ReadyRevision != Revision)
	{
		if (TransitionTracker.ReleasedRevision != Revision)
		{
			PrepareBodyRecovery();
		}
		if (!IsCurrentTransition())
		{
			return;
		}
		TransitionTracker.ReadyRevision = Revision;
		const uint16 EndedSession = LocalSession;
		LocalSession = 0;
		OwnedSession = 0;
		bStartedNotified = false;
		bRecoveryNotified = false;
		// Stop the old ability's work before the receiver starts animation. Neither callback owns capsule movement.
		if (EndedSession != 0)
		{
			OnRagdollEnded.Broadcast(EndedSession, ERagdollEndReason::Transferred);
		}
		if (!IsTransitionReady(Session, Revision) || TransitionTracker.ReleasedRevision == Revision)
		{
			return;
		}
		OnTransitionReady.Broadcast(Session, Revision);
	}

	if (!IsRegistered()
		|| !IsActive()
		|| !Movement.IsValid()
		|| ActiveState.Session != Session
		|| ActiveState.Revision != Revision)
	{
		return;
	}
	SetExecutionTickEnabled(BodySessionState.Session != 0);
}

void UIMGRagdollComponent::CompleteRecovery(int32 ExpectedSession, bool bInterrupted)
{
	if (Movement.IsValid())
	{
		Movement->CompleteRagdollRecovery(ExpectedSession, bInterrupted);
	}
}

void UIMGRagdollComponent::HandleMovementUpdated()
{
	if (bTearingDown || !IsRegistered() || !IsActive() || !Movement.IsValid())
	{
		return;
	}
	if (!Movement->IsRegistered() || Movement->IsBeingDestroyed())
	{
		TearDown();
		return;
	}

	const int32 PreviousPresentationSession = RagdollProperties.Session;
	const ERagdollPhase PreviousPresentationPhase = RagdollProperties.Phase;
	ActiveState = Movement->GetRagdollMovementState();
	if (RecoveryPrediction.Attempt != 0 && ActiveState.Session == RecoveryPrediction.Session
		&& ActiveState.Phase == ERagdollPhase::Simulating
		&& !Movement->HasRagdollRecoveryPrediction(RecoveryPrediction.Session))
	{
		RejectRecoveryPrediction(RecoveryPrediction.Session, RecoveryPrediction.Attempt);
	}
	else if (RecoveryPrediction.Attempt != 0
		&& (ActiveState.Session != RecoveryPrediction.Session || ActiveState.Phase == ERagdollPhase::Inactive))
	{
		DiscardRecoveryPrediction();
	}
	TransitionTracker.ObserveSession(ActiveState.Session);
	if (!ShouldRunDefaultBodySimulation())
	{
		StopDefaultBodySimulation();
	}

	if (ActiveState.bExternalTransition || OwnedSession != ActiveState.Session)
	{
		OwnedSession = 0;
	}

	if (!Movement->IsActive())
	{
		EndLocalSession(ERagdollEndReason::Unavailable);
		SetExecutionTickEnabled(false);
		return;
	}

	const bool bNeedTick = (ActiveState.Phase != ERagdollPhase::Inactive
			|| LocalSession != 0
			|| BodySessionState.Session != 0
			|| HasActiveRecoveryPoseBlend()
			|| (ActiveState.bExternalTransition
				&& TransitionTracker.ReadyRevision != ActiveState.Revision
				&& Movement->IsRagdollTransitionReady(ActiveState.Session, ActiveState.Revision)))
		&& Movement.IsValid()
		&& IsRegistered()
		&& IsActive()
		&& !bTearingDown;
	SetExecutionTickEnabled(bNeedTick);
	if (Character.IsValid() && !Character->bClientUpdating && ActiveState.Phase == ERagdollPhase::Simulating
		&& Movement->IsRagdollMovementMode())
	{
		// Take over the current pose before normal animation can react to the dormant capsule reset.
		ReconcileState();
		SampleTarget();
	}
	else if (ActiveState.Phase == ERagdollPhase::Recovering)
	{
		ReconcileState();
	}
	if (PreviousPresentationSession != ActiveState.Session || PreviousPresentationPhase != ActiveState.Phase)
	{
		RefreshRagdollPresentation(0.f);
		if (UIMGAbilitySystemComponent* ASC = RecoveryPresentation.ASC.Get())
		{
			ASC->RetryReplicatedMontage();
		}
	}
}

void UIMGRagdollComponent::EndLocalSession(ERagdollEndReason Reason)
{
	const uint16 EndedSession = LocalSession;
	const uint16 StateSession = ActiveState.Session;
	const uint16 StateRevision = ActiveState.Revision;
	const auto IsCurrentEnd = [this, EndedSession, StateSession, StateRevision]()
	{
		return LocalSession == EndedSession && ActiveState.Session == StateSession && ActiveState.Revision == StateRevision;
	};
	const bool bKeepBody = bKeepBodyWhenMovementDisabled && Movement.IsValid() && Movement->MovementMode == MOVE_None;
	const bool bCaptureFallbackBlend = Reason == ERagdollEndReason::Recovered
		&& !bKeepBody
		&& !bTearingDown
		&& LocalSession != 0
		&& RecoveryPresentation.PreparedSession != LocalSession;
	if (bCaptureFallbackBlend && HasCurrentBody() && !BodySessionState.bRecovering)
	{
		// Coalesced Recovering -> Recovered updates can still blend out smoothly from the live floor pose.
		PrepareBodyRecovery();
		if (!IsCurrentEnd())
		{
			return;
		}
	}
	ReleaseBody(bKeepBody, bKeepBody);
	if (!IsCurrentEnd())
	{
		return;
	}
	if (bCaptureFallbackBlend && RecoveryHold.Snapshot.IsValid())
	{
		InstallRecoveryPoseSnapshot(LocalSession, RecoveryApproval.Attempt, /*bReleaseHold=*/false, /*bRequireAnimInstance=*/false);
		if (!IsCurrentEnd())
		{
			return;
		}
	}
	RecoveryHold.Reset();
	LocalSession = 0;
	bStartedNotified = false;
	bRecoveryNotified = false;
	RefreshRagdollPresentation(0.f);
	if (EndedSession != 0)
	{
		OnRagdollEnded.Broadcast(EndedSession, Reason);
	}
}

bool UIMGRagdollComponent::ValidateActiveBodyAttachmentAndResources()
{
	const uint16 Session = ActiveState.Session;
	const uint16 Revision = ActiveState.Revision;
	const auto IsCurrent = [this, Session, Revision]()
	{
		return !bTearingDown && IsRegistered() && IsActive() && !IsBeingDestroyed()
			&& Character.IsValid() && Movement.IsValid() && Movement->IsActive()
			&& ActiveState.Session == Session && ActiveState.Revision == Revision;
	};
	if (BodySessionState.Session != 0 && BodySessionState.Mesh.IsValid() && BodySessionState.Mesh->GetAttachParent())
	{
		BodySessionState.HandedOffSession = BodySessionState.Session;
		ReleaseBody(/*bKeepPhysics=*/true);
		SetBodyIssue(ERagdollBodyIssue::BodyAttachmentTakenOver);
		if (!IsCurrent())
		{
			return false;
		}
	}
	if (BodySessionState.Session != 0 && (!HasCurrentBody() || (!BodySessionState.bRecovering && !IsBodySimulationValid())))
	{
		ReleaseBody();
		SetBodyIssue(ERagdollBodyIssue::BodyResourcesChanged);
	}
	return IsCurrent();
}

void UIMGRagdollComponent::ReconcileState()
{
	if (bReconciling
		|| bTearingDown
		|| !Character.IsValid()
		|| !Movement.IsValid()
		|| !Movement->IsActive()
		|| Character->bClientUpdating)
	{
		return;
	}

	TGuardValue<bool> ReconcileGuard(bReconciling, true);
	TGuardValue<bool> Transition(bTransitioning, true);

	if (ActiveState.bExternalTransition && ActiveState.Phase == ERagdollPhase::Inactive)
	{
		ReconcileExternalTransition();
		return;
	}

	if (ActiveState.Phase == ERagdollPhase::Inactive && Movement->IsRagdollMovementMode())
	{
		return;
	}

	if (LocalSession != ActiveState.Session)
	{
		BodyStartFailure.Reset();
		if (BodySessionState.HandedOffSession != ActiveState.Session)
		{
			BodySessionState.HandedOffSession = 0;
		}
		const USkeletalMeshComponent* Mesh = Character->GetMesh();
		if (!Mesh || !RestartPose.Matches(ActiveState.Session, *Mesh))
		{
			RestartPose.Reset();
			if (ActiveState.Phase == ERagdollPhase::Simulating)
			{
				CaptureRestartPose();
			}
		}
		EndLocalSession(ERagdollEndReason::Interrupted);
		if (bTearingDown || !Movement.IsValid() || !IsRegistered() || !IsActive())
		{
			return;
		}
		if (ActiveState.Phase != ERagdollPhase::Inactive)
		{
			LocalSession = ActiveState.Session;
		}
	}

	if (!ValidateActiveBodyAttachmentAndResources())
	{
		return;
	}

	if (ActiveState.Phase == ERagdollPhase::Simulating
		&& IsRagdollAvailable()
		&& Movement->IsRagdollMovementMode()
		&& (ShouldExecuteBody() ? EnsureBody() : true)
		&& !bStartedNotified)
	{
		bStartedNotified = true;
		OnRagdollStarted.Broadcast(LocalSession);
	}

	if (bTearingDown || !Movement.IsValid() || !Movement->IsActive() || !IsRegistered() || !IsActive())
	{
		return;
	}

	if (ActiveState.Phase == ERagdollPhase::Recovering && IsRagdollAvailable())
	{
		PrepareBodyRecovery();
	}
	if (ActiveState.Phase == ERagdollPhase::Recovering
		&& IsRagdollAvailable()
		&& Movement->IsRagdollRecoveryReady()
		&& !bRecoveryNotified)
	{
		bRecoveryNotified = true;
		OnRecoveryStarted.Broadcast(LocalSession);
	}

	if (bTearingDown || !Movement.IsValid())
	{
		return;
	}

	if (ActiveState.Phase == ERagdollPhase::Inactive)
	{
		OwnedSession = 0;
		EndLocalSession(ActiveState.EndReason);
		SetExecutionTickEnabled(false);
	}
}

void UIMGRagdollComponent::ComputePoseFacing(const USkeletalMeshComponent& Mesh, float& OutFacingYaw, bool& bOutFaceUp) const
{
	OutFacingYaw = Character.IsValid() ? Character->GetActorRotation().Yaw : 0.0f;
	bOutFaceUp = false;

	const int32 PelvisIndex = Mesh.GetBoneIndex(PelvisBone);
	const int32 OrientationIndex = Mesh.GetBoneIndex(OrientationBone);
	if (PelvisIndex == INDEX_NONE || OrientationIndex == INDEX_NONE || !Movement.IsValid())
	{
		return;
	}

	const FVector Pelvis = Mesh.GetBoneTransform(PelvisIndex).GetLocation();
	const FTransform Orientation = Mesh.GetBoneTransform(OrientationIndex);
	const FVector Up = -Movement->GetGravityDirection();
	FVector ChestWorld = FVector::ZeroVector;
	if (!FaceUpAxis.ContainsNaN())
	{
		ChestWorld = Orientation.GetRotation().RotateVector(FaceUpAxis.GetSafeNormal());
		bOutFaceUp = FVector::DotProduct(ChestWorld, Up) > 0.0f;
	}

	const FVector TorsoPlanar = FVector::VectorPlaneProject(Orientation.GetLocation() - Pelvis, Up);
	if (TorsoPlanar.SizeSquared() > IMGRagdollCoordinator::MinTorsoPlanarDistanceSq)
	{
		const FVector Facing = (bOutFaceUp && bInvertFacingWhenFaceUp ? -TorsoPlanar : TorsoPlanar).GetSafeNormal();
		if (!Facing.IsNearlyZero())
		{
			OutFacingYaw = Facing.Rotation().Yaw;
			return;
		}
	}

	// Upright or wall-slumped torsos have near-zero horizontal spine span; fall back to chest forward.
	const FVector ChestPlanar = FVector::VectorPlaneProject(ChestWorld, Up).GetSafeNormal();
	if (!ChestPlanar.IsNearlyZero())
	{
		OutFacingYaw = ChestPlanar.Rotation().Yaw;
	}
}

bool UIMGRagdollComponent::GetRagdollFollowTarget_Implementation(FTransform& OutTarget, bool& bFaceUp) const
{
	OutTarget = FTransform::Identity;
	bFaceUp = false;
	if (!IsRagdollBodyActive(ActiveState.Session))
	{
		return false;
	}

	OutTarget = Character->GetActorTransform();
	const USkeletalMeshComponent* Mesh = Character->GetMesh();
	if (!IsValid(Mesh) || Mesh->GetNumComponentSpaceTransforms() <= 0)
	{
		return false;
	}

	const FBodyInstance* PelvisBody = Mesh->GetBodyInstance(PelvisBone);
	if (!PelvisBody || !PelvisBody->IsValidBodyInstance() || !PelvisBody->IsInstanceSimulatingPhysics())
	{
		return false;
	}

	const FVector Pelvis = PelvisBody->GetUnrealWorldTransform().GetLocation();
	if (Pelvis.ContainsNaN())
	{
		return false;
	}

	// Physics already contains applied translations; only the unconsumed owner correction belongs in input.
	OutTarget.SetLocation(Pelvis + GetBodyMovementOffset());

	// An optional orientation bone must not disable a valid position sample.
	float FacingYaw = OutTarget.Rotator().Yaw;
	ComputePoseFacing(*Mesh, FacingYaw, bFaceUp);
	OutTarget.SetRotation(FRotator(0.0f, FacingYaw, 0.0f).Quaternion());
	return !OutTarget.ContainsNaN();
}

void UIMGRagdollComponent::SampleTarget()
{
	if (!IsRagdollAvailable()
		|| ActiveState.Phase != ERagdollPhase::Simulating
		|| Character->bClientUpdating
		|| !IsBodyInputProducer())
	{
		return;
	}

	const uint16 Session = ActiveState.Session;
	FTransform Target;
	bool bFaceUp = false;
	const bool bProvided = GetRagdollFollowTarget(Target, bFaceUp);
	if (!IsRagdollAvailable() || ActiveState.Session != Session || ActiveState.Phase != ERagdollPhase::Simulating)
	{
		return;
	}

	FVector LinearVelocity;
	FVector AngularVelocity;
	const bool bMeasured = bProvided && GetRagdollBodyMotion(LinearVelocity, AngularVelocity);
	if (!IsRagdollAvailable() || ActiveState.Session != Session || ActiveState.Phase != ERagdollPhase::Simulating)
	{
		return;
	}
	const bool bSubmitted = bMeasured && Movement->SubmitRagdollFollowTarget(
		Target, LinearVelocity, BodySessionState.CapsuleHeightOffset, bFaceUp, this, Session);
	if (bMeasured && UE_LOG_ACTIVE(LogIMG, Verbose))
	{
		const USkeletalMeshComponent* Mesh = Character->GetMesh();
		const FBodyInstance* Pelvis = Mesh ? Mesh->GetBodyInstance(PelvisBone) : nullptr;
		if (Pelvis && Pelvis->IsValidBodyInstance())
		{
			UE_LOG(LogIMG, Verbose,
				TEXT("[Ragdoll][Sample] Actor=%s Role=%d Session=%u RawPelvis=%s Correction=%s SubmittedPelvis=%s Capsule=%s Accepted=%d"),
				*GetPathNameSafe(Character.Get()), static_cast<int32>(Character->GetLocalRole()), Session,
				*Pelvis->GetUnrealWorldTransform().GetLocation().ToCompactString(),
				*GetBodyMovementOffset().ToCompactString(), *Target.GetLocation().ToCompactString(),
				*Movement->UpdatedComponent->GetComponentLocation().ToCompactString(), bSubmitted);
		}
	}
	if (!bSubmitted)
	{
		Movement->ClearRagdollFollowTarget(this, Session);
	}
}

bool UIMGRagdollComponent::GetRagdollBodyMotion_Implementation(
	FVector& OutLinearVelocity,
	FVector& OutAngularVelocityRadians) const
{
	OutLinearVelocity = FVector::ZeroVector;
	OutAngularVelocityRadians = FVector::ZeroVector;
	if (!IsRagdollBodyActive(ActiveState.Session))
	{
		return false;
	}

	const USkeletalMeshComponent* Mesh = Character->GetMesh();
	if (!IsValid(Mesh) || Mesh->GetBoneIndex(PelvisBone) == INDEX_NONE || !Mesh->IsSimulatingPhysics(PelvisBone))
	{
		return false;
	}

	const FBodyInstance* PelvisBody = Mesh->GetBodyInstance(PelvisBone);
	if (!PelvisBody || !PelvisBody->IsValidBodyInstance())
	{
		return false;
	}
	const FVector Pelvis = PelvisBody->GetUnrealWorldTransform().GetLocation();
	OutLinearVelocity = PelvisBody->GetUnrealWorldVelocityAtPoint(Pelvis);
	OutAngularVelocityRadians = PelvisBody->GetUnrealWorldAngularVelocityInRadians();
	if (OutLinearVelocity.ContainsNaN() || OutAngularVelocityRadians.ContainsNaN())
	{
		OutLinearVelocity = FVector::ZeroVector;
		OutAngularVelocityRadians = FVector::ZeroVector;
		return false;
	}
	return true;
}

ERagdollIssue UIMGRagdollComponent::GetRagdollMovementIssue() const
{
	return Movement.IsValid() ? Movement->GetRagdollMovementIssue() : ERagdollIssue::Unavailable;
}

bool UIMGRagdollComponent::IsFaceUp() const
{
	if (Movement.IsValid())
	{
		const FRagdollMovementInput Input = Movement->GetRagdollMovementInput();
		if (Input.IsValid() && Input.Session == ActiveState.Session)
		{
			return Input.bFaceUp;
		}
		FRagdollBodyReference Reference;
		if (Movement->GetRagdollBodyReference(ActiveState.Session, Reference))
		{
			return Reference.bFaceUp;
		}
	}
	return ActiveState.bFaceUp;
}

void UIMGRagdollComponent::GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const
{
	Super::GetLifetimeReplicatedProps(OutLifetimeProps);
	DOREPLIFETIME(UIMGRagdollComponent, RecoveryApproval);
	DOREPLIFETIME_CONDITION(UIMGRagdollComponent, PelvisBone, COND_InitialOnly);
	DOREPLIFETIME_CONDITION(UIMGRagdollComponent, OrientationBone, COND_InitialOnly);
	DOREPLIFETIME_CONDITION(UIMGRagdollComponent, FaceUpAxis, COND_InitialOnly);
}

void UIMGRagdollComponent::TickPrePhysics(float DeltaTime)
{
	RefreshMeshObservation();
	if (bTearingDown || !Movement.IsValid() || !Movement->IsActive() || !IsRegistered() || !IsActive())
	{
		return;
	}
	if (!ShouldRunDefaultBodySimulation())
	{
		StopDefaultBodySimulation();
	}

	ReconcileState();
	if (BodySessionState.bRecovering && HasCurrentBody())
	{
		BodySessionState.Mesh->SetWorldTransform(
			RecoveryHold.Snapshot.MeshWorldTransform, false, nullptr, ETeleportType::TeleportPhysics);
	}

	if (IsRagdollBodyActive(ActiveState.Session))
	{
		UpdateBodyCorrection(DeltaTime);
		if (IsRagdollBodyActive(ActiveState.Session))
		{
			UpdateBodySimulation(DeltaTime);
		}
	}
	else if (ShouldRunDefaultBodySimulation())
	{
		UpdateDefaultBodySimulation(DeltaTime);
	}
}

void UIMGRagdollComponent::TickPostPhysics(float DeltaTime)
{
	UpdateRecoveryPresentation();
	RefreshMeshObservation();
	if (bTearingDown || !Movement.IsValid() || !Movement->IsActive() || !IsRegistered() || !IsActive())
	{
		RefreshRagdollPresentation(0.f);
		return;
	}

	if (BodySessionState.bRecovering && HasCurrentBody())
	{
		BodySessionState.Mesh->SetWorldTransform(
			RecoveryHold.Snapshot.MeshWorldTransform, false, nullptr, ETeleportType::TeleportPhysics);
	}
	else if (IsRagdollAvailable())
	{
		SampleTarget();
	}
	RefreshRagdollPresentation(DeltaTime);
}

void UIMGRagdollComponent::TickComponent(
	float DeltaTime,
	ELevelTick TickType,
	FActorComponentTickFunction* ThisTickFunction)
{
	if (TickType != LEVELTICK_All)
	{
		return;
	}
	if (ThisTickFunction == &PrimaryComponentTick)
	{
		Super::TickComponent(DeltaTime, TickType, ThisTickFunction);
	}

	if (!Character.IsValid()
		|| !Movement.IsValid()
		|| !Movement->IsRegistered()
		|| Character->GetCharacterMovement() != Movement.Get())
	{
		TearDown();
		return;
	}

	if (ThisTickFunction == &BodyFrameTick)
	{
		UpdateBodyReferenceFrame();
	}
	else if (ThisTickFunction == &BodyPrePhysicsTick)
	{
		TickPrePhysics(DeltaTime);
	}
	else
	{
		TickPostPhysics(DeltaTime);
	}
}
