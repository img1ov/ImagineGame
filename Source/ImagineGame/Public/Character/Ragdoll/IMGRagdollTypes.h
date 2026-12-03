#pragma once

#include "CoreMinimal.h"
#include "Animation/PoseSnapshot.h"
#include "Engine/EngineTypes.h"
#include "Engine/NetSerialization.h"
#include "IMGRagdollTypes.generated.h"

class UAnimMontage;
class AActor;

namespace IMGRagdoll
{
	IMAGINEGAME_API double GetServerTime(const AActor* Actor);
}

UENUM(BlueprintType)
enum class ERagdollPhase : uint8
{
	Inactive,
	Simulating,
	/** Movement input lock after safe placement; the caller explicitly completes recovery. */
	Recovering
};

UENUM(BlueprintType)
enum class ERagdollInjuryState : uint8
{
	None,
	Limp,
	Stunned,
	HeadFace UMETA(DisplayName = "Head_Face"),
	HeadBack UMETA(DisplayName = "Head_Back"),
	BodyFront UMETA(DisplayName = "Body_Front"),
	Groin
};

/** Local animation facts. Gameplay supplies roll intent and injury; these values do not drive movement. */
USTRUCT(BlueprintType)
struct IMAGINEGAME_API FRagdollAnimationProperties
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "Ragdoll")
	int32 Session = 0;

	UPROPERTY(BlueprintReadOnly, Category = "Ragdoll")
	ERagdollPhase Phase = ERagdollPhase::Inactive;

	UPROPERTY(BlueprintReadOnly, Category = "Ragdoll", meta = (ForceUnits = "cm/s"))
	float Speed = 0.f;

	/** World velocity of PresentationSettings.VelocityBone (spine_05 by default); Speed is its 3D magnitude. */
	UPROPERTY(BlueprintReadOnly, Category = "Ragdoll", meta = (ForceUnits = "cm/s"))
	FVector BoneVelocity = FVector::ZeroVector;

	/** Mass-weighted center of valid skeletal rigid bodies, in local-world coordinates. */
	UPROPERTY(BlueprintReadOnly, Category = "Ragdoll", meta = (ForceUnits = "cm"))
	FVector CenterOfMass = FVector::ZeroVector;

	/** World COM displacement per second, excluding this executor's explicit body translations. */
	UPROPERTY(BlueprintReadOnly, Category = "Ragdoll", meta = (ForceUnits = "cm/s"))
	FVector CenterOfMassVelocity = FVector::ZeroVector;

	/** Local world clock of this PostPhysics sample; not a replicated/server timestamp. */
	UPROPERTY(BlueprintReadOnly, Category = "Ragdoll", meta = (ForceUnits = "s"))
	double SampleTime = -1.0;

	UPROPERTY(BlueprintReadOnly, Category = "Ragdoll")
	bool bHasCenterOfMass = false;

	/** Requires two consecutive valid frames of the same body; false is not a stationary sample. */
	UPROPERTY(BlueprintReadOnly, Category = "Ragdoll")
	bool bHasCenterOfMassVelocity = false;

	/** End time of the first blocked prediction step; the horizon when no step hits (GASP semantics). */
	UPROPERTY(BlueprintReadOnly, Category = "Ragdoll", meta = (ForceUnits = "s"))
	float TimeToImpact = 0.f;

	/** Normalized rolling intent, not an angle or angular velocity. */
	UPROPERTY(BlueprintReadOnly, Category = "Ragdoll")
	float RollAmount = 0.f;

	/** X = yaw, Y = pitch, in degrees relative to the prediction origin. */
	UPROPERTY(BlueprintReadOnly, Category = "Ragdoll")
	FVector2D ImpactDirection = FVector2D::ZeroVector;

	UPROPERTY(BlueprintReadOnly, Category = "Ragdoll")
	ERagdollInjuryState InjuryState = ERagdollInjuryState::None;

	/** Valid BoneVelocity/Speed sample; independent of COM validity. False without an active physical velocity body. */
	UPROPERTY(BlueprintReadOnly, Category = "Ragdoll")
	bool bHasBodyData = false;

	UPROPERTY(BlueprintReadOnly, Category = "Ragdoll")
	bool bHasPredictionData = false;

	/** A valid prediction may run to its horizon without hitting anything. */
	UPROPERTY(BlueprintReadOnly, Category = "Ragdoll")
	bool bHasPredictedImpact = false;
};

USTRUCT(BlueprintType)
struct IMAGINEGAME_API FRagdollPresentationSettings
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Ragdoll")
	FName VelocityBone = TEXT("spine_05");

	/** Missing/None socket uses VelocityBone's frame; no socket is required on another skeleton. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Ragdoll")
	FName TraceOriginSocket = TEXT("RagdollTrace");

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Ragdoll", meta = (ClampMin = "0", ClampMax = "100", ForceUnits = "cm"))
	float TraceRadius = 20.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Ragdoll", meta = (ClampMin = "0.01", ClampMax = "3", ForceUnits = "s"))
	float PredictionTime = 1.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Ragdoll", meta = (ClampMin = "1", ClampMax = "30", ForceUnits = "Hz"))
	float PredictionFrequency = 10.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Ragdoll")
	TEnumAsByte<ECollisionChannel> TraceChannel = ECC_PhysicsBody;
};

UENUM(BlueprintType)
enum class ERagdollEndReason : uint8
{
	Recovered,
	Interrupted,
	MovementChanged,
	Unavailable,
	Transferred
};

UENUM(BlueprintType)
enum class ERagdollIssue : uint8
{
	None,
	Unavailable,
	SessionMismatch,
	InvalidTarget,
	MissingTarget,
	ExpiredTarget,
	TargetTooFar,
	TargetPathBlocked,
	InputSourceBusy,
	RecoveryTooFast,
	NoFloor,
	UnwalkableFloor,
	PlacementBlocked,
	PlacementPathBlocked,
	ExitBlocked
};

UENUM(BlueprintType)
enum class ERagdollBodyIssue : uint8
{
	None,
	WaitingForBodyReference,
	BodyNotReady,
	ExecutionUnavailable,
	ExecutionNotReady,
	BodyAttachmentTakenOver,
	BodyResourcesChanged,
	TransitionSuperseded,
	MissingPelvisBody,
	BodyStartFailed,
	BodyHandedOff,
	InvalidPhysicsControlComponent,
	MissingPhysicsControlComponent,
	PhysicsControlComponentBusy,
	PhysicsControlSetupFailed,
	PhysicsControlResourceLost
};

inline bool IsWaitingRagdollBodyIssue(ERagdollBodyIssue Issue)
{
	return Issue == ERagdollBodyIssue::WaitingForBodyReference
		|| Issue == ERagdollBodyIssue::BodyNotReady;
}

UENUM()
enum class ERagdollTargetStatus : uint8
{
	Missing,
	Ready,
	Expired
};

USTRUCT(BlueprintType)
struct IMAGINEGAME_API FRagdollSettings
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Movement", meta = (ClampMin = "0", ForceUnits = "cm"))
	float FloorClearance = 2.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Movement", meta = (ClampMin = "1", ForceUnits = "cm/s"))
	float MaxFollowSpeed = 4000.0f;

	/** Reject a remote body's target outside this distance from the authoritative capsule. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Network", meta = (ClampMin = "1", ForceUnits = "cm"))
	float MaxTargetDistance = 500.0f;

	/** Live capture/query age limit; saved input validity is preserved during replay. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Network", meta = (ClampMin = "0.01", ForceUnits = "s"))
	float MaxTargetAge = 0.25f;

	/** Admission-to-first-owner-move deadline; established input uses GetNetworkReferenceMaxAge(). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Network", meta = (ClampMin = "0.01", ForceUnits = "s"))
	float EntryInputTimeout = 2.0f;

	/** Validate the body-anchor path; the dormant capsule may extend through the floor. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Network")
	bool bValidateTargetPath = true;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Recovery", meta = (ClampMin = "1", ForceUnits = "cm"))
	float RecoveryTraceDistance = 200.0f;

	/** Zero permits recovery at any capsule speed. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Recovery", meta = (ClampMin = "0", ForceUnits = "cm/s"))
	float MaxRecoverySpeed = 200.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Recovery", meta = (ClampMin = "0", ForceUnits = "cm"))
	float RecoverySearchRadius = 160.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Recovery", meta = (ClampMin = "1", ClampMax = "4"))
	int32 RecoverySearchRings = 3;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Recovery", meta = (ClampMin = "4", ClampMax = "16"))
	int32 RecoverySearchSamples = 12;

	bool NetSerialize(FArchive& Ar, UPackageMap* Map, bool& bOutSuccess);
	bool IsValid() const;
	float GetEffectiveFloorClearance(float MaxFloorDist) const;
	/** Network silence/reference budget, separate from local sample freshness; no additional wire fields. */
	float GetNetworkReferenceMaxAge() const;
};

/** Input parameters for transitioning out of free ragdoll into an approved external movement mode. */
USTRUCT(BlueprintType)
struct IMAGINEGAME_API FRagdollTransitionRequest
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Transition")
	FTransform Transform = FTransform::Identity;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Transition")
	TEnumAsByte<EMovementMode> TargetMode = MOVE_None;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Transition")
	uint8 TargetCustomMode = 0;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Transition")
	FVector CarryVelocity = FVector::ZeroVector;

	/** Matched follow point in the proposed capsule's unit-scale space. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Transition")
	FVector BodyLocalOffset = FVector::ZeroVector;

	bool IsValid() const;
};

/** Frozen local pose and spatial facts handed off to recovery or external-transition animation. */
USTRUCT(BlueprintType)
struct IMAGINEGAME_API FRagdollPoseSnapshot
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "Pose")
	FPoseSnapshot Pose;

	UPROPERTY(BlueprintReadOnly, Category = "Pose")
	FTransform MeshWorldTransform = FTransform::Identity;

	UPROPERTY(BlueprintReadOnly, Category = "Pose")
	FVector PelvisWorldLocation = FVector::ZeroVector;

	UPROPERTY(BlueprintReadOnly, Category = "Pose")
	float FacingYaw = 0.0f;

	UPROPERTY(BlueprintReadOnly, Category = "Pose")
	bool bFaceUp = false;

	bool IsValid() const
	{
		return Pose.bIsValid
			&& !MeshWorldTransform.ContainsNaN()
			&& !PelvisWorldLocation.ContainsNaN()
			&& FMath::IsFinite(FacingYaw);
	}
};

/** A zero-origin body target, saved and replayed with the move that consumes it. */
USTRUCT()
struct IMAGINEGAME_API FRagdollMovementInput
{
	GENERATED_BODY()

	UPROPERTY()
	uint16 Session = 0;

	UPROPERTY()
	FVector_NetQuantize10 PelvisLocation = FVector::ZeroVector;

	UPROPERTY()
	FVector_NetQuantize10 PelvisVelocity = FVector::ZeroVector;

	/** Signed capsule-center height above the pelvis, captured once at body entry. */
	UPROPERTY()
	float CapsuleHeightOffset = 0.f;

	UPROPERTY()
	uint16 FacingYaw = 0;

	UPROPERTY()
	bool bFaceUp = false;

	UPROPERTY()
	ERagdollTargetStatus Status = ERagdollTargetStatus::Missing;

	bool IsValid() const
	{
		return Session != 0
			&& Status == ERagdollTargetStatus::Ready
			&& !FVector(PelvisLocation).ContainsNaN()
			&& !FVector(PelvisVelocity).ContainsNaN()
			&& FMath::IsFinite(CapsuleHeightOffset);
	}

	bool NetSerialize(FArchive& Ar, UPackageMap* Map, bool& bOutSuccess);
};

template <>
struct TStructOpsTypeTraits<FRagdollMovementInput> : TStructOpsTypeTraitsBase2<FRagdollMovementInput>
{
	enum { WithNetSerializer = true };
};

/** Accepted movement anchor for body presentation. Wire positions use zero origin; the CMC getter returns local-world positions. */
USTRUCT(BlueprintType)
struct IMAGINEGAME_API FRagdollBodyReference
{
	GENERATED_BODY()

	UPROPERTY()
	uint16 Session = 0;

	UPROPERTY()
	uint16 MovementRevision = 0;

	UPROPERTY()
	uint32 Sequence = 0;

	UPROPERTY(BlueprintReadOnly)
	double ServerTime = 0.0;

	/** Native move correlation only; negative for server-controlled movement. */
	UPROPERTY(BlueprintReadOnly)
	float ClientTimeStamp = -1.f;

	UPROPERTY(BlueprintReadOnly)
	FVector_NetQuantize10 PelvisLocation = FVector::ZeroVector;

	UPROPERTY(BlueprintReadOnly)
	FVector_NetQuantize10 CapsuleLocation = FVector::ZeroVector;

	/** Accepted pelvis velocity; capsule placement/lift is never a physical body velocity. */
	UPROPERTY(BlueprintReadOnly)
	FVector_NetQuantize10 Velocity = FVector::ZeroVector;

	UPROPERTY(BlueprintReadOnly)
	float FacingYaw = 0.f;

	UPROPERTY(BlueprintReadOnly)
	bool bFaceUp = false;

	UPROPERTY(BlueprintReadOnly)
	ERagdollIssue Issue = ERagdollIssue::MissingTarget;

	bool IsValid() const;
	bool NetSerialize(FArchive& Ar, UPackageMap* Map, bool& bOutSuccess);
};

template <>
struct TStructOpsTypeTraits<FRagdollBodyReference> : TStructOpsTypeTraitsBase2<FRagdollBodyReference>
{
	enum { WithNetSerializer = true };
};

/** Ordered movement contract; capsule transforms continue to use CMC replication. */
USTRUCT()
struct IMAGINEGAME_API FRagdollRepState
{
	GENERATED_BODY()

	UPROPERTY()
	FRagdollSettings Settings;

	UPROPERTY()
	uint16 Revision = 0;

	UPROPERTY()
	uint16 Session = 0;

	UPROPERTY()
	ERagdollPhase Phase = ERagdollPhase::Inactive;

	UPROPERTY()
	ERagdollEndReason EndReason = ERagdollEndReason::Recovered;

	UPROPERTY()
	FVector_NetQuantize100 AnchorLocation = FVector::ZeroVector;

	UPROPERTY()
	FVector_NetQuantize10 InitialVelocity = FVector::ZeroVector;

	/** Autonomous entry adds the approved impulse to its current predicted movement velocity. */
	UPROPERTY()
	FVector_NetQuantize10 LaunchVelocityDelta = FVector::ZeroVector;

	/** Server clock of this session's launch; late resource binding must not replay an old launch velocity. */
	UPROPERTY()
	double StartServerTime = 0.0;

	UPROPERTY()
	uint16 FacingYaw = 0;

	UPROPERTY()
	bool bFaceUp = false;

	/** Retain approved recovery/exit placement when lifecycle updates coalesce in replication. */
	UPROPERTY()
	bool bHasRecovery = false;

	/** Retained completed transfer; late cleanup of the ragdoll session cannot own the receiving action. */
	UPROPERTY()
	bool bExternalTransition = false;

	UPROPERTY()
	TEnumAsByte<EMovementMode> TransitionMode = MOVE_None;

	UPROPERTY()
	uint8 TransitionCustomMode = 0;

	UPROPERTY()
	FVector_NetQuantize10 TransitionVelocity = FVector::ZeroVector;

	bool NetSerialize(FArchive& Ar, UPackageMap* Map, bool& bOutSuccess);
};

template <>
struct TStructOpsTypeTraits<FRagdollRepState> : TStructOpsTypeTraitsBase2<FRagdollRepState>
{
	enum { WithNetSerializer = true };
};

/** Selection output; authority rebuilds placement from accepted body facts and validates the matching offset. */
USTRUCT(BlueprintType)
struct IMAGINEGAME_API FRagdollRecoverySelection
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Recovery")
	TObjectPtr<UAnimMontage> Montage = nullptr;
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Recovery")
	float StartTime = 0.f;
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Recovery")
	float PlayRate = 1.f;

	/** Matched follow point in unit-scale capsule space. Authority rechecks its bounds and placement geometry. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Recovery")
	FVector BodyLocalOffset = FVector::ZeroVector;

	bool GetPlaybackPosition(double ElapsedSeconds, float& OutPosition, float& OutRemainingSeconds) const;
};

USTRUCT(BlueprintType)
struct IMAGINEGAME_API FRagdollRecoveryContext
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "Recovery")
	int32 Session = 0;
	UPROPERTY(BlueprintReadOnly, Category = "Recovery")
	bool bFaceUp = false;
	UPROPERTY(BlueprintReadOnly, Category = "Recovery")
	FTransform Placement = FTransform::Identity;
	/** Provisional zero-offset query only. Authority always rebuilds placement using the selected offset. */
	UPROPERTY(BlueprintReadOnly, Category = "Recovery")
	bool bHasPlacement = false;
	UPROPERTY(BlueprintReadOnly, Category = "Recovery")
	FVector LinearVelocity = FVector::ZeroVector;
	UPROPERTY(BlueprintReadOnly, Category = "Recovery")
	FVector AngularVelocityRadians = FVector::ZeroVector;
	UPROPERTY(BlueprintReadOnly, Category = "Recovery")
	float StableSeconds = 0.f;

	/** Local cached facts captured before selection; no new physics sampling or network authority. */
	UPROPERTY(BlueprintReadOnly, Category = "Recovery")
	FRagdollAnimationProperties RagdollProperties;
};

/** Presentation approval only. CMC remains the sole replicated movement lifecycle. Keep native FRepLayout. */
USTRUCT()
struct IMAGINEGAME_API FRagdollRecoveryRepState
{
	GENERATED_BODY()

	UPROPERTY()
	uint16 Session = 0;
	UPROPERTY()
	int16 ActivationKey = 0;
	UPROPERTY()
	uint32 ImpactRevision = 0;
	UPROPERTY()
	uint32 Attempt = 0;
	UPROPERTY()
	uint32 RejectedAttempt = 0;
	UPROPERTY()
	FRagdollRecoverySelection Selection;
	UPROPERTY()
	double EarliestRecoveryServerTime = 0.0;
	UPROPERTY()
	double PlaybackServerTime = 0.0;
	UPROPERTY()
	uint8 MontagePlayInstanceId = 0;
	UPROPERTY()
	bool bApproved = false;
	UPROPERTY()
	bool bSkipMontage = false;
	UPROPERTY()
	bool bHasMontageInstance = false;
	UPROPERTY()
	bool bEnded = false;
};
