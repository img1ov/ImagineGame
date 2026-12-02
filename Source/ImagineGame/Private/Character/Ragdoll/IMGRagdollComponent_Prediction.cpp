#include "Character/Ragdoll/IMGRagdollComponent.h"

#include "Character/IMGCharacter.h"
#include "Character/IMGCharacterMeshComponent.h"
#include "Character/IMGCharacterMovementComponent.h"
#include "Components/SkeletalMeshComponent.h"

void UIMGRagdollComponent::DiscardRecoveryPrediction()
{
	RecoveryPrediction.Reset();
}

bool UIMGRagdollComponent::PredictRecovery(uint16 Session, uint32 Attempt, const FRagdollRecoverySelection& Selection)
{
	if (!IsRagdollAvailable() || !Character.IsValid() || Character->GetLocalRole() != ROLE_AutonomousProxy
		|| RecoveryPrediction.Attempt != 0 || Attempt == 0 || !IsRagdollBodyActive(Session))
	{
		return false;
	}
	FTransform Placement;
	ERagdollIssue Issue;
	if (!QueryRecovery(Session, Placement, Issue, Selection.BodyLocalOffset))
	{
		return false;
	}
	CaptureRestartPose();
	RecoveryPrediction.RestartPose = MoveTemp(RestartPose);
	RecoveryPrediction.Session = Session;
	RecoveryPrediction.Attempt = Attempt;
	RecoveryPrediction.Selection = Selection;
	if (!Movement->PredictRagdollRecovery(Session, Attempt, Placement, Selection.BodyLocalOffset))
	{
		RejectRecoveryPrediction(Session, Attempt);
		return false;
	}
	RecoveryPrediction.BodyPose = RecoveryHold.Snapshot;
	if (!PrepareRecoveryPresentation(Session, Attempt))
	{
		RejectRecoveryPrediction(Session, Attempt);
		return false;
	}
	return RecoveryPrediction.Matches(Session, Attempt);
}

bool UIMGRagdollComponent::HasRecoveryPrediction(uint16 Session) const
{
	return RecoveryPrediction.IsActive(Session);
}

bool UIMGRagdollComponent::AcceptRecoveryPrediction(
	uint16 Session, uint32 Attempt, const FRagdollRecoverySelection& Selection)
{
	if (!RecoveryPrediction.Matches(Session, Attempt)
		|| RecoveryPrediction.Selection.Montage != Selection.Montage
		|| !FMath::IsNearlyEqual(RecoveryPrediction.Selection.StartTime, Selection.StartTime, KINDA_SMALL_NUMBER)
		|| !FMath::IsNearlyEqual(RecoveryPrediction.Selection.PlayRate, Selection.PlayRate, KINDA_SMALL_NUMBER)
		|| !RecoveryPrediction.Selection.BodyLocalOffset.Equals(Selection.BodyLocalOffset, KINDA_SMALL_NUMBER))
	{
		return false;
	}
	DiscardRecoveryPrediction();
	return true;
}

void UIMGRagdollComponent::RejectRecoveryPrediction(uint16 Session, uint32 Attempt)
{
	if (!RecoveryPrediction.Matches(Session, Attempt))
	{
		return;
	}
	USkeletalMeshComponent* Mesh = Character.IsValid() ? Character->GetMesh() : nullptr;
	const bool bCanRestore = Mesh && RecoveryPrediction.RestartPose.Matches(Session, *Mesh);
	FRagdollPoseSnapshot BodyPose = MoveTemp(RecoveryPrediction.BodyPose);
	if (bCanRestore)
	{
		RestartPose = MoveTemp(RecoveryPrediction.RestartPose);
	}
	DiscardRecoveryPrediction();
	ClearRecoveryPose();
	if (LocalSession == Session)
	{
		bRecoveryNotified = false;
	}
	if (Movement.IsValid())
	{
		Movement->RejectRagdollRecoveryPrediction(Session, Attempt);
		ActiveState = Movement->GetRagdollMovementState();
	}
	if (!bTearingDown && IsRagdollAvailable() && ActiveState.Session == Session
		&& ActiveState.Phase == ERagdollPhase::Simulating)
	{
		ReconcileState();
		if (UIMGCharacterMeshComponent* CharacterMesh = Cast<UIMGCharacterMeshComponent>(Mesh);
			CharacterMesh && bCanRestore && Character->GetMesh() == Mesh && BodyPose.IsValid())
		{
			CharacterMesh->RebaseFinalizedPose(BodyPose.MeshWorldTransform, &BodyPose.Pose);
		}
	}
	if (!bTearingDown)
	{
		// Wake recovery listeners on the same frame when CMC state changes trigger rollback outside the GA.
		OnRecoveryApprovalUpdated.Broadcast();
	}
}

void UIMGRagdollComponent::PublishRejectedRecovery(uint16 Session, uint32 Attempt)
{
	if (!GetOwner() || !GetOwner()->HasAuthority() || Session != RecoveryApproval.Session
		|| Attempt == 0 || RecoveryApproval.bApproved || RecoveryApproval.bEnded
		|| static_cast<int32>(Attempt - RecoveryApproval.RejectedAttempt) <= 0)
	{
		return;
	}
	RecoveryApproval.RejectedAttempt = Attempt;
	GetOwner()->ForceNetUpdate();
}
