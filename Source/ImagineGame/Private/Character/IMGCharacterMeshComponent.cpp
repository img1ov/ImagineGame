#include "Character/IMGCharacterMeshComponent.h"

#include "Animation/PoseSnapshot.h"
#include "Engine/SkeletalMesh.h"
#include "PhysicsEngine/BodyInstance.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(IMGCharacterMeshComponent)

void UIMGCharacterMeshComponent::RebaseFinalizedPose(const FTransform& PreviousComponentTransform, const FPoseSnapshot* Snapshot)
{
	check(IsInGameThread());
	if (GetNumComponentSpaceTransforms() == 0 || !PreviousComponentTransform.IsValid() || !GetComponentTransform().IsValid()
		|| (!Snapshot && PreviousComponentTransform.Equals(GetComponentTransform())))
	{
		return;
	}
	if (Snapshot && (!Snapshot->bIsValid || !GetSkeletalMeshAsset()
		|| Snapshot->SkeletalMeshName != GetSkeletalMeshAsset()->GetFName()
		|| Snapshot->LocalTransforms.Num() != GetNumComponentSpaceTransforms()))
	{
		return;
	}
	// A pending evaluation belongs to the previous frame; do not dispatch its events during a pose handoff.
	HandleExistingParallelEvaluationTask(/*bBlockOnTask=*/true, /*bPerformPostAnimEvaluation=*/false);
	TArray<FTransform>& RebasedPose = GetEditableComponentSpaceTransforms();
	RebasedPose = GetComponentSpaceTransforms();
	if (Snapshot)
	{
		const FReferenceSkeleton& Skeleton = GetSkeletalMeshAsset()->GetRefSkeleton();
		for (int32 Index = 0; Index < RebasedPose.Num(); ++Index)
		{
			const int32 Parent = Skeleton.GetParentIndex(Index);
			RebasedPose[Index] = Parent == INDEX_NONE ? Snapshot->LocalTransforms[Index]
				: Snapshot->LocalTransforms[Index] * RebasedPose[Parent];
		}
	}
	for (FTransform& Bone : RebasedPose)
	{
		Bone = (Bone * PreviousComponentTransform).GetRelativeTransform(GetComponentTransform());
		Bone.NormalizeRotation();
	}
	GetEditableBoneVisibilityStates() = GetBoneVisibilityStates();
	bNeedToFlipSpaceBaseBuffers = true;
	// Publish coordinates only. The skeletal override dispatches animation events, which were not evaluated here.
	USkinnedMeshComponent::FinalizeBoneTransform();
	// Re-sync bone/socket-attached children (e.g. backpacks/weapons) and follower meshes to the rebased pose
	// so they never spend a frame at OldBoneCS * NewMeshWorld before the next animation tick.
	UpdateChildTransforms(EUpdateTransformFlags::OnlyUpdateIfUsingSocket);
	RefreshFollowerComponents();
	InvalidateCachedBounds();
	UpdateBounds();
	MarkRenderTransformDirty();
	MarkRenderDynamicDataDirty();
}

bool UIMGCharacterMeshComponent::MoveComponentImpl(const FVector& Delta, const FQuat& NewRotation, bool bSweep,
	FHitResult* OutHit, EMoveComponentFlags MoveFlags, ETeleportType Teleport)
{
	if (PhysicsTransformUpdateMode == EPhysicsTransformUpdateMode::ComponentTransformIsKinematic
		&& Teleport == ETeleportType::None)
	{
		if (const FBodyInstance* RootBody = GetBodyInstance(); RootBody && RootBody->IsInstanceSimulatingPhysics())
		{
			// Move the animation target frame, leaving simulated bodies and their velocities in world space.
			MoveFlags |= MOVECOMP_SkipPhysicsMove;
		}
	}
	return Super::MoveComponentImpl(Delta, NewRotation, bSweep, OutHit, MoveFlags, Teleport);
}
