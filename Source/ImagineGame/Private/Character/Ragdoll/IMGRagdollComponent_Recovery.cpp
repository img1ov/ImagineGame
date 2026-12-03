#include "Character/Ragdoll/IMGRagdollComponent.h"
#include "Character/Ragdoll/IMGRagdollDebug.h"

#include "AbilitySystem/IMGAbilitySystemComponent.h"
#include "Animation/AnimInstance.h"
#include "Character/IMGCharacterMovementComponent.h"
#include "Character/IMGPawnExtensionComponent.h"
#include "Components/SkeletalMeshComponent.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/World.h"
#include "GameFramework/Character.h"
#include "IMGLogChannels.h"
#include "Templates/UnrealTemplate.h"

double UIMGRagdollComponent::GetRagdollServerTime() const
{
	return IMGRagdoll::GetServerTime(GetOwner());
}

void UIMGRagdollComponent::InitializeRecoveryPresentation()
{
	if (bTearingDown || RecoveryPresentation.bReleasing)
	{
		return;
	}
	UIMGPawnExtensionComponent* Extension = UIMGPawnExtensionComponent::FindPawnExtensionComponent(GetOwner());
	if (RecoveryPresentation.PawnExtension.Get() != Extension)
	{
		ReleaseRecoveryPresentation();
		RecoveryPresentation.PawnExtension = Extension;
		if (Extension)
		{
			Extension->OnAbilitySystemUninitialized_Register(
				FSimpleMulticastDelegate::FDelegate::CreateUObject(this, &ThisClass::HandleRecoveryASCUninitialized));
			Extension->OnAbilitySystemInitialized_RegisterAndCall(
				FSimpleMulticastDelegate::FDelegate::CreateUObject(this, &ThisClass::HandleRecoveryASCInitialized));
		}
	}
}

void UIMGRagdollComponent::HandleRecoveryASCInitialized()
{
	if (const UIMGPawnExtensionComponent* Extension = RecoveryPresentation.PawnExtension.Get())
	{
		BindRecoveryAbilitySystem(Extension->GetIMGAbilitySystemComponent());
	}
}

bool UIMGRagdollComponent::BindRecoveryAbilitySystem(UIMGAbilitySystemComponent* ASC)
{
	if (bTearingDown || RecoveryPresentation.bReleasing || !IsRegistered() || !IsActive() ||
		!IsValid(ASC) || ASC->GetAvatarActor() != GetOwner())
	{
		return false;
	}
	if (RecoveryPresentation.ASC.Get() != ASC)
	{
		HandleRecoveryASCUninitialized();
		RecoveryPresentation.ASC = ASC;
	}
	if (GetOwner()->GetLocalRole() == ROLE_SimulatedProxy && !RecoveryPresentation.MontagePrerequisite.IsValid())
	{
		RecoveryPresentation.MontagePrerequisite = ASC->RegisterReplicatedMontagePrerequisite(
			GetOwner(), TEXT("Ragdoll"), FIMGReplicatedMontagePrerequisite::CreateUObject(
				this, &ThisClass::CheckRecoveryMontagePrerequisite));
	}
	ASC->RetryReplicatedMontage();
	return GetOwner()->GetLocalRole() != ROLE_SimulatedProxy || RecoveryPresentation.MontagePrerequisite.IsValid();
}

void UIMGRagdollComponent::HandleRecoveryASCUninitialized()
{
	if (RecoveryPresentation.bReleasing)
	{
		return;
	}
	TGuardValue<bool> Releasing(RecoveryPresentation.bReleasing, true);
	if (UIMGAbilitySystemComponent* ASC = RecoveryPresentation.ASC.Get())
	{
		ASC->UnregisterReplicatedMontagePrerequisite(RecoveryPresentation.MontagePrerequisite);
	}
	RecoveryPresentation.MontagePrerequisite.Reset();
	RecoveryPresentation.ASC.Reset();
	ClearRecoveryPose();
}

void UIMGRagdollComponent::ReleaseRecoveryPresentation()
{
	HandleRecoveryASCUninitialized();
	if (UIMGPawnExtensionComponent* Extension = RecoveryPresentation.PawnExtension.Get())
	{
		Extension->UnregisterAbilitySystemDelegates(this);
	}
	RecoveryPresentation.PawnExtension.Reset();
}

void UIMGRagdollComponent::FinishRecoveryPoseBlend()
{
	if (!RecoveryPresentation.bOverridesMeshTick)
	{
		return;
	}
	RecoveryPresentation.bOverridesMeshTick = false;
	if (USkeletalMeshComponent* Mesh = RecoveryPresentation.Mesh.Get(); Mesh && Movement.IsValid() &&
		Movement->GetRagdollMovementSession() == RecoveryPresentation.PreparedSession &&
		Movement->GetRagdollMovementPhase() != ERagdollPhase::Simulating && Character.IsValid() &&
		Character->GetMesh() == Mesh && Mesh->GetAnimInstance() == RecoveryPresentation.AnimInstance.Get())
	{
		if (Mesh->VisibilityBasedAnimTickOption == EVisibilityBasedAnimTickOption::AlwaysTickPoseAndRefreshBones)
		{
			Mesh->VisibilityBasedAnimTickOption = static_cast<EVisibilityBasedAnimTickOption>(RecoveryPresentation.SavedVisibilityTick);
		}
		if (!RecoveryPresentation.bSavedMeshTick && Mesh->IsComponentTickEnabled())
		{
			Mesh->SetComponentTickEnabled(false);
		}
	}
	RecoveryPresentation.PoseBlendStartTime = -1.0;
}

void UIMGRagdollComponent::ClearRecoveryPose()
{
	FinishRecoveryPoseBlend();
	// Named snapshots belong to the AnimInstance. A Slot/state transition may still consume this one
	// after our blend timer expires; the next installed snapshot replaces it in place.
	RecoveryPresentation.Mesh.Reset();
	RecoveryPresentation.AnimInstance.Reset();
	RecoveryPresentation.PreparedSession = 0;
	RecoveryPresentation.PreparedAttempt = 0;
	RecoveryPresentation.PoseBlendStartTime = -1.0;
	RecoveryPresentation.bHasPose = false;
}

void UIMGRagdollComponent::BeginRecoverySession(uint16 Session, int16 ActivationKey, double EarliestServerTime)
{
	if (!GetOwner() || !GetOwner()->HasAuthority() || !IsRagdollAvailable() ||
		Session == 0 || Session != GetRagdollSession() || !FMath::IsFinite(EarliestServerTime))
	{
		return;
	}
	ClearRecoveryPose();
	RecoveryApproval = FRagdollRecoveryRepState();
	RecoveryApproval.Session = Session;
	RecoveryApproval.ActivationKey = ActivationKey;
	RecoveryApproval.EarliestRecoveryServerTime = EarliestServerTime;
	GetOwner()->ForceNetUpdate();
}

void UIMGRagdollComponent::DelayRecoverySession(uint16 Session, double EarliestServerTime)
{
	if (GetOwner() && GetOwner()->HasAuthority() && Session == RecoveryApproval.Session &&
		!RecoveryApproval.bApproved && !RecoveryApproval.bEnded && FMath::IsFinite(EarliestServerTime))
	{
		++RecoveryApproval.ImpactRevision;
		RecoveryApproval.EarliestRecoveryServerTime = FMath::Max(
			RecoveryApproval.EarliestRecoveryServerTime, EarliestServerTime);
		GetOwner()->ForceNetUpdate();
	}
}

bool UIMGRagdollComponent::PublishApprovedRecovery(
	uint16 Session, uint32 Attempt, const FRagdollRecoverySelection& Selection)
{
	if (!GetOwner() || !GetOwner()->HasAuthority() || Session == 0 ||
		Session != RecoveryApproval.Session || RecoveryApproval.bEnded || RecoveryApproval.bApproved || Attempt == 0 ||
		GetRagdollSession() != Session || GetRagdollPhase() != ERagdollPhase::Recovering)
	{
		return false;
	}
	RecoveryApproval.Attempt = Attempt;
	RecoveryApproval.Selection = Selection;
	RecoveryApproval.bSkipMontage = Selection.Montage == nullptr;
	RecoveryApproval.bApproved = true;
	RecoveryApproval.PlaybackServerTime = GetRagdollServerTime();
	GetOwner()->ForceNetUpdate();
#if IMG_RAGDOLL_DEBUG_ENABLED
	if (IMGRagdollDebug::IsObserving(GetOwner()))
	{
		IMGRagdollDebug::FScope Scope(GetOwner(), IMGRagdollDebug::EPhase::Recovery);
		IMGRagdollDebug::Event(GetOwner(), TEXT("RecoveryApproved"),
			FString::Printf(TEXT("Session=%u Attempt=%u Montage=%s Skip=%d"),
				Session, Attempt, *GetNameSafe(Selection.Montage.Get()), RecoveryApproval.bSkipMontage ? 1 : 0),
			false, IMGRagdollDebug::EStage::Recovery);
	}
#endif
	return true;
}

bool UIMGRagdollComponent::PublishRecoveryMontageInstance(uint16 Session, uint32 Attempt, uint8 PlayInstanceId)
{
	if (!GetOwner() || !GetOwner()->HasAuthority() || Session != RecoveryApproval.Session ||
		Attempt != RecoveryApproval.Attempt || !RecoveryApproval.bApproved || RecoveryApproval.bEnded ||
		RecoveryApproval.bSkipMontage)
	{
		return false;
	}
	RecoveryApproval.MontagePlayInstanceId = PlayInstanceId;
	RecoveryApproval.bHasMontageInstance = true;
	RecoveryApproval.PlaybackServerTime = GetRagdollServerTime();
	GetOwner()->ForceNetUpdate();
#if IMG_RAGDOLL_DEBUG_ENABLED
	if (IMGRagdollDebug::IsObserving(GetOwner()))
	{
		IMGRagdollDebug::FScope Scope(GetOwner(), IMGRagdollDebug::EPhase::Recovery);
		IMGRagdollDebug::Event(GetOwner(), TEXT("RecoveryMontageInstance"),
			FString::Printf(TEXT("Session=%u Attempt=%u Instance=%u"), Session, Attempt, PlayInstanceId),
			false, IMGRagdollDebug::EStage::Recovery);
	}
#endif
	return true;
}

void UIMGRagdollComponent::EndRecoverySession(uint16 Session)
{
	if (Session == 0 || Session != RecoveryApproval.Session)
	{
		return;
	}
	if (GetOwner() && GetOwner()->HasAuthority() && Session != 0 && Session == RecoveryApproval.Session)
	{
		RecoveryApproval.bEnded = true;
		GetOwner()->ForceNetUpdate();
	}
	// Keep the preparation identity until replacement so a normal end cannot look like a skipped recovery.
	if (RecoveryPresentation.PreparedSession == Session && !HasActiveRecoveryPoseBlend())
	{
		FinishRecoveryPoseBlend();
	}
}

bool UIMGRagdollComponent::HasActiveRecoveryPoseBlend() const
{
	return RecoveryPresentation.bHasPose
		&& RecoveryPresentation.PoseBlendStartTime >= 0.0
		&& RecoveryPresentation.AnimInstance.IsValid()
		&& RecoveryPresentation.Mesh.IsValid()
		&& GetRecoveryPoseWeight() > 0.f;
}

bool UIMGRagdollComponent::InstallRecoveryPoseSnapshot(
	uint16 Session, uint32 Attempt, bool bReleaseHold, bool bRequireAnimInstance)
{
	if (RecoveryPresentation.bPreparing || RecoveryPresentation.bReleasing || !Character.IsValid())
	{
		return false;
	}

	TGuardValue<bool> Preparing(RecoveryPresentation.bPreparing, true);
	USkeletalMeshComponent* Mesh = Character->GetMesh();
	UAnimInstance* Anim = Mesh ? Mesh->GetAnimInstance() : nullptr;
	const bool bCanBlendPose = IsValid(Anim)
		&& !RecoveryPoseName.IsNone()
		&& FMath::IsFinite(RecoveryPoseBlendTime)
		&& RecoveryPoseBlendTime > 0.f;
	if (!bCanBlendPose)
	{
		if (bRequireAnimInstance)
		{
			return false;
		}
		return !bReleaseHold || ReleaseRecoveryHold(Session);
	}

	ClearRecoveryPose();
	FRagdollPoseSnapshot Pose;
	bool bHasPose = false;
	if (bReleaseHold)
	{
		bHasPose = GetRecoveryPose(Session, Pose);
		if (!bHasPose && (Mesh->IsAnySimulatingPhysics() || Mesh->bPauseAnims || !Mesh->GetAttachParent()))
		{
			return false;
		}
	}
	else if (RecoveryHold.Snapshot.IsValid() && Mesh->GetSkeletalMeshAsset() == RecoveryHold.MeshAsset.Get())
	{
		Pose = RecoveryHold.Snapshot;
		bHasPose = true;
	}

	// An invalid/empty local snapshot cannot blend, but must not block the no-montage fallback.
	bHasPose = bHasPose && Pose.IsValid() && Pose.Pose.LocalTransforms.IsValidIndex(0)
		&& Pose.Pose.BoneNames.Num() == Pose.Pose.LocalTransforms.Num();

	if (bReleaseHold && !ReleaseRecoveryHold(Session))
	{
		return false;
	}

	const bool bStillValid = !bTearingDown && IsRegistered() && IsActive()
		&& Character.IsValid() && IsValid(Mesh) && IsValid(Anim)
		&& Character->GetMesh() == Mesh
		&& Mesh->GetAnimInstance() == Anim
		&& GetRagdollSession() == Session && !ActiveState.bExternalTransition
		&& (bReleaseHold
			? (IsRagdollAvailable() && GetRagdollPhase() == ERagdollPhase::Recovering
				&& ((RecoveryApproval.Session == Session && RecoveryApproval.Attempt == Attempt
					&& RecoveryApproval.bApproved && !RecoveryApproval.bEnded)
					|| (RecoveryPrediction.Matches(Session, Attempt)
						&& Movement->HasRagdollRecoveryPrediction(Session))))
			: GetRagdollPhase() == ERagdollPhase::Inactive);
	if (!bStillValid)
	{
		return false;
	}

	if (bHasPose)
	{
		// SnapshotPose stores the root in the detached mesh frame. Push the mesh-frame rebase only onto
		// PelvisBone (leaving root at Identity and non-simulated IK roots such as ik_foot_root undisturbed)
		// so local-space pose blending cannot double-spin root + pelvis or swing FootPlacement IK targets.
		const FTransform OldRootInNewMesh =
			(Pose.Pose.LocalTransforms[0] * Pose.MeshWorldTransform).GetRelativeTransform(Mesh->GetComponentTransform());
		const USkeletalMesh* MeshAsset = Mesh->GetSkeletalMeshAsset();
		bHasPose = !OldRootInNewMesh.ContainsNaN() && IsValid(MeshAsset);
		if (bHasPose)
		{
			const FReferenceSkeleton& RefSkeleton = MeshAsset->GetRefSkeleton();
			const int32 PelvisIndex = RefSkeleton.FindBoneIndex(PelvisBone);
			bool bRebasedPelvis = false;
			if (Pose.Pose.LocalTransforms.Num() == RefSkeleton.GetNum()
				&& Pose.Pose.LocalTransforms.IsValidIndex(PelvisIndex)
				&& PelvisIndex > 0
				&& RefSkeleton.GetParentIndex(PelvisIndex) == 0)
			{
				FTransform RebasedPelvis = Pose.Pose.LocalTransforms[PelvisIndex] * OldRootInNewMesh;
				RebasedPelvis.NormalizeRotation();
				bHasPose = !RebasedPelvis.ContainsNaN();
				if (bHasPose)
				{
					Pose.Pose.LocalTransforms[PelvisIndex] = RebasedPelvis;
					bRebasedPelvis = true;
				}
			}
			if (bHasPose)
			{
				Pose.Pose.LocalTransforms[0] = bRebasedPelvis ? FTransform::Identity : OldRootInNewMesh;
				Pose.Pose.LocalTransforms[0].NormalizeRotation();
				// AddPoseSnapshot resets an existing entry. Populate once, after all handoff callbacks have returned.
				FPoseSnapshot& Installed = Anim->AddPoseSnapshot(RecoveryPoseName);
				Installed = MoveTemp(Pose.Pose);
				Installed.SnapshotName = RecoveryPoseName;
			}
		}
	}

	RecoveryPresentation.PreparedSession = Session;
	RecoveryPresentation.PreparedAttempt = Attempt;
	RecoveryPresentation.Mesh = Mesh;
	RecoveryPresentation.AnimInstance = Anim;
	RecoveryPresentation.bHasPose = bHasPose;
	RecoveryPresentation.PoseBlendStartTime = bHasPose && GetWorld() ? GetWorld()->GetTimeSeconds() : -1.0;
	RecoveryPresentation.SavedVisibilityTick = static_cast<uint8>(Mesh->VisibilityBasedAnimTickOption);
	RecoveryPresentation.bSavedMeshTick = Mesh->IsComponentTickEnabled();
	if (bHasPose || bRequireAnimInstance)
	{
		RecoveryPresentation.bOverridesMeshTick = true;
		Mesh->VisibilityBasedAnimTickOption = EVisibilityBasedAnimTickOption::AlwaysTickPoseAndRefreshBones;
		Mesh->SetComponentTickEnabled(true);
	}
	if (bHasPose && !bTearingDown && IsRegistered() && IsActive())
	{
		SetExecutionTickEnabled(true);
	}
	return true;
}

bool UIMGRagdollComponent::PrepareRecoveryPresentation(uint16 Session, uint32 Attempt)
{
	const bool bPredicted = RecoveryPrediction.Matches(Session, Attempt)
		&& Movement.IsValid() && Movement->HasRagdollRecoveryPrediction(Session);
	if (RecoveryPresentation.bPreparing || RecoveryPresentation.bReleasing || !IsRagdollAvailable() ||
		!Movement.IsValid() || !Movement->IsRagdollRecoveryReady() ||
		Session != GetRagdollSession() ||
		Session != Movement->GetRagdollMovementSession() ||
		(!bPredicted && (Session != RecoveryApproval.Session || Attempt != RecoveryApproval.Attempt
			|| !RecoveryApproval.bApproved || RecoveryApproval.bEnded)))
	{
		return false;
	}
	if (RecoveryPresentation.PreparedSession == Session && RecoveryPresentation.PreparedAttempt == Attempt &&
		RecoveryPresentation.AnimInstance.IsValid() && Character->GetMesh() == RecoveryPresentation.Mesh.Get() &&
		Character->GetMesh()->GetAnimInstance() == RecoveryPresentation.AnimInstance.Get())
	{
		return true;
	}
	// Fallback (bSkipMontage) still installs the pose snapshot when an AnimInstance exists, but never blocks headless servers.
	return InstallRecoveryPoseSnapshot(Session, Attempt, /*bReleaseHold=*/true,
		/*bRequireAnimInstance=*/bPredicted ? RecoveryPrediction.Selection.Montage != nullptr : !RecoveryApproval.bSkipMontage);
}

float UIMGRagdollComponent::GetRecoveryPoseWeight() const
{
	const UWorld* World = GetWorld();
	const double Now = World ? World->GetTimeSeconds() : -1.0;
	if (!RecoveryPresentation.bHasPose
		|| RecoveryPresentation.PoseBlendStartTime < 0.0
		|| Now < RecoveryPresentation.PoseBlendStartTime
		|| !FMath::IsFinite(RecoveryPoseBlendTime)
		|| RecoveryPoseBlendTime <= 0.f)
	{
		return 0.f;
	}
	const float Alpha = FMath::Clamp(
		static_cast<float>((Now - RecoveryPresentation.PoseBlendStartTime) / static_cast<double>(RecoveryPoseBlendTime)),
		0.f, 1.f);
	// Smoothstep avoids a derivative kink at the start and end of the floor-to-recovery blend.
	return 1.f - Alpha * Alpha * (3.f - 2.f * Alpha);
}

void UIMGRagdollComponent::OnRep_RecoveryApproval()
{
	const bool bMatchingPrediction = RecoveryPresentation.PreparedSession != 0
		&& RecoveryPrediction.Matches(RecoveryPresentation.PreparedSession, RecoveryPresentation.PreparedAttempt)
		&& RecoveryApproval.Session == RecoveryPrediction.Session
		&& !RecoveryApproval.bApproved && !RecoveryApproval.bEnded;
	const bool bSessionReplaced = RecoveryPresentation.PreparedSession != 0
		&& !bMatchingPrediction
		&& (RecoveryPresentation.PreparedSession != RecoveryApproval.Session
			|| (!RecoveryApproval.bEnded && RecoveryPresentation.PreparedAttempt != RecoveryApproval.Attempt));
	if (bSessionReplaced)
	{
		ClearRecoveryPose();
	}
	if (UIMGAbilitySystemComponent* ASC = RecoveryPresentation.ASC.Get())
	{
		ASC->RetryReplicatedMontage();
	}
	OnRecoveryApprovalUpdated.Broadcast();
}

void UIMGRagdollComponent::UpdateRecoveryPresentation()
{
	if (RecoveryPresentation.PoseBlendStartTime >= 0.0 && !HasActiveRecoveryPoseBlend())
	{
		FinishRecoveryPoseBlend();
		if (!bTearingDown && IsRegistered() && IsActive() && Movement.IsValid())
		{
			SetExecutionTickEnabled(ActiveState.Phase != ERagdollPhase::Inactive
				|| LocalSession != 0
				|| BodySessionState.Session != 0);
		}
	}
	if (RecoveryApproval.bEnded)
	{
		return;
	}
	if (RecoveryApproval.bApproved && RecoveryApproval.bSkipMontage
		&& ActiveState.Phase == ERagdollPhase::Recovering)
	{
		// Simulated proxies do not run the ability or receive a montage callback for this branch.
		PrepareRecoveryPresentation(RecoveryApproval.Session, RecoveryApproval.Attempt);
		return;
	}
	if (UIMGAbilitySystemComponent* ASC = RecoveryPresentation.ASC.Get(); ASC && RecoveryApproval.bApproved &&
		!RecoveryApproval.bSkipMontage && !ASC->MatchesReplicatedMontageInstance(
			RecoveryApproval.Selection.Montage, RecoveryApproval.MontagePlayInstanceId))
	{
		ASC->RetryReplicatedMontage();
	}
}

FIMGReplicatedMontagePrerequisiteResult UIMGRagdollComponent::CheckRecoveryMontagePrerequisite(
	const UAnimMontage* Montage, uint8 PlayInstanceId)
{
	if (!Montage)
	{
		return {};
	}
	const bool bMatchingAsset = RecoveryApproval.Selection.Montage == Montage;
	const bool bLiveRagdoll = GetRagdollPhase() != ERagdollPhase::Inactive
		&& Movement.IsValid() && Movement->MovementMode != MOVE_None;
	const bool bMatchingInstance = bMatchingAsset && RecoveryApproval.bHasMontageInstance &&
		RecoveryApproval.MontagePlayInstanceId == PlayInstanceId;
	if (RecoveryApproval.bApproved && !RecoveryApproval.bEnded && !RecoveryApproval.bSkipMontage
		&& !RecoveryApproval.Selection.Montage && Movement.IsValid() && Movement->MovementMode != MOVE_None)
	{
		return {EIMGReplicatedMontageReadiness::Waiting, -1.f, TEXT("RagdollMontageReference")};
	}
	if (!bMatchingAsset && RecoveryApproval.Session == GetRagdollSession()
		&& ((RecoveryApproval.bApproved && (RecoveryApproval.Selection.Montage || RecoveryApproval.bSkipMontage))
			|| RecoveryApproval.bEnded))
	{
		// The known recovery result cannot own a different montage from another execution.
		return {};
	}
	if (!bMatchingInstance || (bLiveRagdoll && GetRagdollSession() != RecoveryApproval.Session))
	{
		// Montage replication may beat its approval. The live ragdoll session owns the handoff, not an asset list.
		if (bLiveRagdoll || (bMatchingAsset && RecoveryApproval.bApproved && !RecoveryApproval.bEnded))
		{
			return {EIMGReplicatedMontageReadiness::Waiting, -1.f, TEXT("RagdollApproval")};
		}
		return {};
	}
	if (RecoveryApproval.bEnded ||
		(GetRagdollSession() == RecoveryApproval.Session && GetRagdollPhase() == ERagdollPhase::Inactive))
	{
		const UIMGAbilitySystemComponent* ASC = RecoveryPresentation.ASC.Get();
		const USkeletalMeshComponent* Mesh = Character.IsValid() ? Character->GetMesh() : nullptr;
		const UAnimInstance* Anim = Mesh ? Mesh->GetAnimInstance() : nullptr;
		const bool bCanFinishRecovery = GetRagdollSession() == RecoveryApproval.Session && Movement.IsValid() &&
			Movement->MovementMode != MOVE_None && (GetRagdollPhase() != ERagdollPhase::Inactive ||
				ActiveState.EndReason == ERagdollEndReason::Recovered || ActiveState.EndReason == ERagdollEndReason::Interrupted);
		if (bCanFinishRecovery && ASC && ASC->MatchesReplicatedMontageInstance(Montage, PlayInstanceId) &&
			Anim && Anim->GetInstanceForMontage(Montage))
		{
			// Terminal approval may arrive before the montage stop; preserve only the already-playing instance.
			return {EIMGReplicatedMontageReadiness::Ready, RecoveryApproval.Selection.StartTime, NAME_None};
		}
		return {EIMGReplicatedMontageReadiness::Discard, -1.f, TEXT("RagdollEnded")};
	}
	if (!RecoveryApproval.bApproved || RecoveryApproval.bSkipMontage)
	{
		return {EIMGReplicatedMontageReadiness::Waiting, -1.f, TEXT("RagdollApproval")};
	}
	if (!PrepareRecoveryPresentation(RecoveryApproval.Session, RecoveryApproval.Attempt))
	{
		return {EIMGReplicatedMontageReadiness::Waiting, -1.f, TEXT("RagdollPoseOrMovement")};
	}
	return {EIMGReplicatedMontageReadiness::Ready, RecoveryApproval.Selection.StartTime, NAME_None};
}
