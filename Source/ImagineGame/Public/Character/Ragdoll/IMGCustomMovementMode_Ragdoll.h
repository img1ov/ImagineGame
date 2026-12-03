#pragma once

#include "Character/Ragdoll/IMGRagdollTypes.h"

class UIMGCharacterMovementComponent;
struct FCollisionQueryParams;
struct FCollisionResponseParams;

/** Capsule movement only. Does not depend on the coordinator, body driver or animation. */
class IMAGINEGAME_API FIMGCustomMovementMode_Ragdoll
{
public:
	void Enter(UIMGCharacterMovementComponent& Movement);
	void Exit(UIMGCharacterMovementComponent& Movement);
	void AcquireOrientation(UIMGCharacterMovementComponent& Movement);
	void ReleaseOrientation(UIMGCharacterMovementComponent& Movement);
	void Simulate(UIMGCharacterMovementComponent& Movement, float DeltaTime);
	void DrawDebug(const UIMGCharacterMovementComponent& Movement) const;

	bool FindRecoveryTransform(
		const UIMGCharacterMovementComponent& Movement,
		FTransform& OutTransform,
		ERagdollIssue& OutIssue,
		const FVector& BodyLocalOffset) const;

	bool FindExitTransform(
		const UIMGCharacterMovementComponent& Movement,
		FTransform& OutTransform,
		ERagdollIssue& OutIssue) const;

	bool ValidatePlacementInput(const UIMGCharacterMovementComponent& Movement,
		const FTransform& Transform, ERagdollIssue& OutIssue, const FVector& BodyLocalOffset) const;

	bool ValidateTransitionTransform(
		const UIMGCharacterMovementComponent& Movement,
		const FTransform& Transform,
		bool bRequireFloor,
		ERagdollIssue& OutIssue,
		const FVector& BodyLocalOffset) const;

	void ApplyRecoveryTransform(UIMGCharacterMovementComponent& Movement, const FTransform& Transform);

	FRagdollMovementInput Input;

private:
	bool ValidateFollowTarget(
		const UIMGCharacterMovementComponent& Movement,
		const FRagdollRepState& State,
		FVector& OutPelvisLocation,
		FVector& OutTargetLocation,
		ERagdollIssue& OutIssue) const;
	bool IsFollowPathBlocked(const UIMGCharacterMovementComponent& Movement,
		const FVector& PreviousPelvis, const FVector& PelvisLocation) const;
	bool ResolveWalkableFloorPosition(
		const UIMGCharacterMovementComponent& Movement, const FQuat& Rotation,
		const FCollisionQueryParams& Query, const FCollisionResponseParams& Responses,
		FVector& InOutPosition, ERagdollIssue& OutIssue,
		const FVector* CeilingReference = nullptr) const;
	void NormalizeStance(UIMGCharacterMovementComponent& Movement);
	bool GetBodyLocation(
		const UIMGCharacterMovementComponent& Movement,
		FVector& OutLocation,
		ERagdollIssue& OutIssue) const;

	bool FindPlacement(
		const UIMGCharacterMovementComponent& Movement,
		bool bRequireFloor,
		FTransform& OutTransform,
		ERagdollIssue& OutIssue,
		const FVector& BodyLocalOffset) const;

	bool ValidatePlacement(
		const UIMGCharacterMovementComponent& Movement,
		const FTransform& Transform,
		bool bRequireFloor,
		ERagdollIssue& OutIssue,
		const FVector& BodyLocalOffset) const;

	bool ValidatePlacementWithContext(
		const UIMGCharacterMovementComponent& Movement,
		const struct FRagdollPlacementContext& Context,
		const FTransform& Transform,
		bool bRequireFloor,
		bool bSkipFloorSweep,
		ERagdollIssue& OutIssue,
		const FVector& BodyLocalOffset) const;

	// Saved capsule collision state
	FCollisionResponseContainer SavedResponses;
	FName SavedProfile;
	ECollisionEnabled::Type SavedCollisionEnabled = ECollisionEnabled::QueryAndPhysics;
	bool bOwnsCapsuleCollision = false;

	// Saved controller rotation flags
	bool bOwnsOrientation = false;
	bool bSavedControllerYaw = false;
	bool bSavedControllerPitch = false;
	bool bSavedControllerRoll = false;
};
