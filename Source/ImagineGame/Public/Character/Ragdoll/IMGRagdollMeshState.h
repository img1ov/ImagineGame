#pragma once

#include "Character/Ragdoll/IMGRagdollComponent.h"
#include "Components/SkeletalMeshComponent.h"
#include "PhysicsEngine/ConstraintInstance.h"

/** Internal mesh/body restoration snapshot; kept private so public headers stay free of skeletal/constraint includes. */
struct UIMGRagdollComponent::FSavedMeshBodyState
{
	TWeakObjectPtr<USceneComponent> AttachParent;
	FName AttachSocket;
	FTransform RelativeTransform = FTransform::Identity;
	FVector CharacterMeshOffset = FVector::ZeroVector;
	FName CollisionProfile;
	FCollisionResponseContainer CollisionResponses;
	TEnumAsByte<ECollisionEnabled::Type> CollisionEnabled = ECollisionEnabled::NoCollision;
	TEnumAsByte<ECollisionChannel> CollisionObjectType = ECC_Pawn;
	EVisibilityBasedAnimTickOption VisibilityTickOption = EVisibilityBasedAnimTickOption::OnlyTickPoseWhenRendered;
	TEnumAsByte<EPhysicsTransformUpdateMode::Type> PhysicsTransformUpdateMode = EPhysicsTransformUpdateMode::SimulationUpatesComponentTransform;
	bool bMeshTickEnabled = false;
	bool bPauseAnims = false;
	bool bBlendPhysics = false;
	bool bEnableUpdateRateOptimizations = false;
	bool bDedicatedServerPhysics = false;
	bool bNoSkeletonUpdate = false;
	TArray<FSavedBodyInstanceState> Bodies;
	TArray<TPair<int32, FConstraintProfileProperties>> ConstraintProfiles;

	static void CaptureBodies(USkeletalMeshComponent& Mesh, TArray<FSavedBodyInstanceState>& OutBodies);
	void Capture(USkeletalMeshComponent& Mesh, const ACharacter& OwnerCharacter);
	void Restore(
		USkeletalMeshComponent& Mesh,
		const ACharacter* OwnerCharacter,
		FName ExpectedCollisionProfile,
		bool bRestoreBodies) const;
	static void RefreshPhysicsBlending(USkeletalMeshComponent& Mesh);
	void Reset();
};
