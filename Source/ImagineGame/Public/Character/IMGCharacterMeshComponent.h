#pragma once

#include "Components/SkeletalMeshComponent.h"

#include "IMGCharacterMeshComponent.generated.h"

#define UE_API IMAGINEGAME_API

struct FPoseSnapshot;

/** Character-owned target frame; per-body simulation does not own this component's movement. */
UCLASS(MinimalAPI)
class UIMGCharacterMeshComponent : public USkeletalMeshComponent
{
	GENERATED_BODY()

public:
	/** Publish the existing pose in a new component frame without evaluating animation or moving bodies. */
	UE_API void RebaseFinalizedPose(const FTransform& PreviousComponentTransform, const FPoseSnapshot* Snapshot = nullptr);

protected:
	UE_API virtual bool MoveComponentImpl(const FVector& Delta, const FQuat& NewRotation, bool bSweep,
		FHitResult* OutHit, EMoveComponentFlags MoveFlags, ETeleportType Teleport) override;
};

#undef UE_API
