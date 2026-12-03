#pragma once

#include "CoreMinimal.h"
#include "IMGRagdollDebugTypes.generated.h"

UENUM()
enum class ERagdollDebugStage : uint8
{
	Ability,
	Body,
	Movement,
	Placement,
	Recovery,
	Grounding,
	Network,
	Replay,
	Lifecycle
};

UENUM()
enum class ERagdollDebugPhase : uint8
{
	External,
	Entry,
	Settling,
	Selection,
	Prediction,
	Placement,
	Recovery,
	Transition,
	Replication,
	Replay,
	Lifecycle
};

UENUM()
enum class ERagdollDebugPrimitive : uint8
{
	Line,
	Arrow,
	Point,
	Sphere,
	Capsule
};

USTRUCT()
struct IMAGINEGAME_API FRagdollDebugShape
{
	GENERATED_BODY()

	UPROPERTY(VisibleAnywhere, Category = "Geometry")
	ERagdollDebugPrimitive Primitive = ERagdollDebugPrimitive::Line;
	UPROPERTY(VisibleAnywhere, Category = "Geometry")
	ERagdollDebugStage Stage = ERagdollDebugStage::Movement;
	UPROPERTY(VisibleAnywhere, Category = "Geometry")
	FVector Start = FVector::ZeroVector;
	UPROPERTY(VisibleAnywhere, Category = "Geometry")
	FVector End = FVector::ZeroVector;
	UPROPERTY(VisibleAnywhere, Category = "Geometry")
	FRotator Rotation = FRotator::ZeroRotator;
	UPROPERTY(VisibleAnywhere, Category = "Geometry")
	FColor Color = FColor::White;
	UPROPERTY(VisibleAnywhere, Category = "Geometry")
	float Size = 1.f;
	UPROPERTY(VisibleAnywhere, Category = "Geometry")
	float Radius = 0.f;
	UPROPERTY(VisibleAnywhere, Category = "Geometry")
	float Thickness = 0.f;
	UPROPERTY(VisibleAnywhere, Category = "Geometry")
	uint32 Session = 0;
	UPROPERTY(VisibleAnywhere, Category = "Geometry")
	uint32 Attempt = 0;
	UPROPERTY(VisibleAnywhere, Category = "Geometry")
	FString Purpose;
};
IMAGINEGAME_API FArchive& operator<<(FArchive& Ar, FRagdollDebugShape& Value);

USTRUCT()
struct IMAGINEGAME_API FRagdollDebugEvent
{
	GENERATED_BODY()

	UPROPERTY(VisibleAnywhere, Category = "Event")
	FString Name;
	UPROPERTY(VisibleAnywhere, Category = "Event")
	FString Detail;
	UPROPERTY(VisibleAnywhere, Category = "Event")
	ERagdollDebugPhase Phase = ERagdollDebugPhase::External;
	UPROPERTY(VisibleAnywhere, Category = "Event")
	ERagdollDebugStage Stage = ERagdollDebugStage::Lifecycle;
	UPROPERTY(VisibleAnywhere, Category = "Event")
	double Time = 0.0;
	UPROPERTY(VisibleAnywhere, Category = "Identity")
	uint32 Session = 0;
	UPROPERTY(VisibleAnywhere, Category = "Identity")
	uint32 MovementRevision = 0;
	UPROPERTY(VisibleAnywhere, Category = "Identity")
	uint32 Attempt = 0;
	UPROPERTY(VisibleAnywhere, Category = "Identity")
	uint32 ImpactRevision = 0;
	UPROPERTY(VisibleAnywhere, Category = "Identity")
	uint32 BodyReferenceSequence = 0;
	UPROPERTY(VisibleAnywhere, Category = "Identity")
	FString AbilitySpec;
	UPROPERTY(VisibleAnywhere, Category = "Identity")
	int32 PredictionKey = 0;
	UPROPERTY(VisibleAnywhere, Category = "Identity")
	int32 MontageInstance = 0;
	UPROPERTY(VisibleAnywhere, Category = "Event")
	bool bWarning = false;
	UPROPERTY(VisibleAnywhere, Category = "Event")
	bool bActive = false;
};
IMAGINEGAME_API FArchive& operator<<(FArchive& Ar, FRagdollDebugEvent& Value);

USTRUCT()
struct IMAGINEGAME_API FRagdollDebugPlacement
{
	GENERATED_BODY()

	UPROPERTY(VisibleAnywhere, Category = "Placement")
	uint32 Session = 0;
	UPROPERTY(VisibleAnywhere, Category = "Placement")
	uint32 Attempt = 0;
	UPROPERTY(VisibleAnywhere, Category = "Placement")
	ERagdollDebugPhase Phase = ERagdollDebugPhase::Placement;
	UPROPERTY(VisibleAnywhere, Category = "Placement")
	FString Label;
	UPROPERTY(VisibleAnywhere, Category = "Placement")
	FString Issue;
	UPROPERTY(VisibleAnywhere, Category = "Placement")
	bool bAccepted = false;
	UPROPERTY(VisibleAnywhere, Category = "Placement")
	FTransform Transform = FTransform::Identity;
	UPROPERTY(VisibleAnywhere, Category = "Placement")
	FVector BodyLocalOffset = FVector::ZeroVector;
	UPROPERTY(VisibleAnywhere, Category = "Placement")
	FVector BodyLocation = FVector::ZeroVector;
	UPROPERTY(VisibleAnywhere, Category = "Placement")
	FVector MatchedBodyLocation = FVector::ZeroVector;
};
IMAGINEGAME_API FArchive& operator<<(FArchive& Ar, FRagdollDebugPlacement& Value);

USTRUCT()
struct IMAGINEGAME_API FRagdollDebugFrame
{
	GENERATED_BODY()

	// Trace metadata
	UPROPERTY(VisibleAnywhere, Category = "Trace")
	uint64 Cycle = 0;
	UPROPERTY(VisibleAnywhere, Category = "Trace")
	uint64 ActorId = 0;
	UPROPERTY(VisibleAnywhere, Category = "Trace")
	double Time = 0.0;
	UPROPERTY(VisibleAnywhere, Category = "Trace")
	float DeltaSeconds = 0.f;
	UPROPERTY(VisibleAnywhere, Category = "Trace")
	uint64 Frame = 0;
	UPROPERTY(VisibleAnywhere, Category = "Trace")
	int32 Dropped = 0;

	// Identity
	UPROPERTY(VisibleAnywhere, Category = "Identity")
	FString Actor;
	UPROPERTY(VisibleAnywhere, Category = "Identity")
	FString World;
	UPROPERTY(VisibleAnywhere, Category = "Identity")
	int32 Role = 0;
	UPROPERTY(VisibleAnywhere, Category = "Identity")
	int32 NetMode = 0;
	UPROPERTY(VisibleAnywhere, Category = "Identity")
	uint32 Session = 0;
	UPROPERTY(VisibleAnywhere, Category = "Identity")
	uint32 MovementRevision = 0;
	UPROPERTY(VisibleAnywhere, Category = "Identity")
	uint32 ImpactRevision = 0;
	UPROPERTY(VisibleAnywhere, Category = "Identity")
	uint32 RecoveryAttempt = 0;
	UPROPERTY(VisibleAnywhere, Category = "Identity")
	uint32 RejectedAttempt = 0;
	UPROPERTY(VisibleAnywhere, Category = "Identity")
	uint32 BodyReferenceSequence = 0;
	UPROPERTY(VisibleAnywhere, Category = "Identity")
	FString AbilitySpec;
	UPROPERTY(VisibleAnywhere, Category = "Identity")
	int32 PredictionKey = 0;
	UPROPERTY(VisibleAnywhere, Category = "Identity")
	int32 MontageInstance = 0;

	// GA & Recovery
	UPROPERTY(VisibleAnywhere, Category = "Recovery")
	bool bActive = false;
	UPROPERTY(VisibleAnywhere, Category = "Recovery")
	FString GAStage;
	UPROPERTY(VisibleAnywhere, Category = "Recovery")
	bool bPredictedRecovery = false;
	UPROPERTY(VisibleAnywhere, Category = "Recovery")
	bool bApproved = false;
	UPROPERTY(VisibleAnywhere, Category = "Recovery")
	bool bSkipMontage = false;
	UPROPERTY(VisibleAnywhere, Category = "Recovery")
	bool bAwaitingAuthorityEnd = false;
	UPROPERTY(VisibleAnywhere, Category = "Recovery")
	float StableSeconds = 0.f;
	UPROPERTY(VisibleAnywhere, Category = "Recovery")
	float RequiredStableTime = 0.f;
	UPROPERTY(VisibleAnywhere, Category = "Recovery")
	float EffectiveMaxLinearSpeed = 0.f;
	UPROPERTY(VisibleAnywhere, Category = "Recovery")
	float EffectiveMaxAngularSpeed = 0.f;
	UPROPERTY(VisibleAnywhere, Category = "Recovery")
	FString RecoveryWaitReason;
	UPROPERTY(VisibleAnywhere, Category = "Recovery")
	FString Montage;
	UPROPERTY(VisibleAnywhere, Category = "Recovery")
	FString MontageAssetPath;
	UPROPERTY(VisibleAnywhere, Category = "Recovery")
	FString AbilityClassPath;
	UPROPERTY(VisibleAnywhere, Category = "Recovery")
	float MontagePosition = 0.f;
	UPROPERTY(VisibleAnywhere, Category = "Recovery")
	float MontageLength = 0.f;
	UPROPERTY(VisibleAnywhere, Category = "Recovery")
	float MontagePhase = 0.f;

	// Body & Physics
	UPROPERTY(VisibleAnywhere, Category = "Body")
	bool bBodyActive = false;
	UPROPERTY(VisibleAnywhere, Category = "Body")
	FString BodyIssue;
	UPROPERTY(VisibleAnywhere, Category = "Body")
	bool bFaceUp = false;
	UPROPERTY(VisibleAnywhere, Category = "Body")
	FVector PelvisLocation = FVector::ZeroVector;
	UPROPERTY(VisibleAnywhere, Category = "Body")
	FVector PelvisLinearVelocity = FVector::ZeroVector;
	UPROPERTY(VisibleAnywhere, Category = "Body")
	float PelvisAngularSpeed = 0.f;
	UPROPERTY(VisibleAnywhere, Category = "Body")
	float BoneSpeed = 0.f;
	UPROPERTY(VisibleAnywhere, Category = "Body")
	bool bHasCenterOfMass = false;
	UPROPERTY(VisibleAnywhere, Category = "Body")
	FVector CenterOfMass = FVector::ZeroVector;
	UPROPERTY(VisibleAnywhere, Category = "Body")
	bool bHasCenterOfMassVelocity = false;
	UPROPERTY(VisibleAnywhere, Category = "Body")
	FVector CenterOfMassVelocity = FVector::ZeroVector;
	UPROPERTY(VisibleAnywhere, Category = "Body")
	FVector OwnerCorrectionRemaining = FVector::ZeroVector;
	UPROPERTY(VisibleAnywhere, Category = "Body")
	float RecoveryPoseWeight = 0.f;
	UPROPERTY(VisibleAnywhere, Category = "Body")
	float TimeToImpact = 0.f;
	UPROPERTY(VisibleAnywhere, Category = "Body")
	FString InjuryState;

	// Movement & Placement
	UPROPERTY(VisibleAnywhere, Category = "Movement")
	FString Phase;
	UPROPERTY(VisibleAnywhere, Category = "Movement")
	FString MovementMode;
	UPROPERTY(VisibleAnywhere, Category = "Movement")
	FVector Location = FVector::ZeroVector;
	UPROPERTY(VisibleAnywhere, Category = "Movement")
	FVector Velocity = FVector::ZeroVector;
	UPROPERTY(VisibleAnywhere, Category = "Movement")
	FString MovementIssue;
	UPROPERTY(VisibleAnywhere, Category = "Movement")
	FString EndReason;
	UPROPERTY(VisibleAnywhere, Category = "Movement")
	bool bExternalTransition = false;
	UPROPERTY(VisibleAnywhere, Category = "Movement")
	bool bHasApprovedPlacement = false;
	UPROPERTY(VisibleAnywhere, Category = "Movement")
	FTransform ApprovedPlacement = FTransform::Identity;

	// Collections
	UPROPERTY(VisibleAnywhere, Category = "Events")
	TArray<FRagdollDebugEvent> Events;
	UPROPERTY(VisibleAnywhere, Category = "Placement")
	TArray<FRagdollDebugPlacement> Placements;
	UPROPERTY(VisibleAnywhere, Category = "Geometry")
	TArray<FRagdollDebugShape> Geometry;
};
IMAGINEGAME_API FArchive& operator<<(FArchive& Ar, FRagdollDebugFrame& Value);

namespace IMGRagdollDebugSerialization
{
IMAGINEGAME_API FArchive& SerializeFrame(FArchive& Ar, FRagdollDebugFrame& Value, uint8 Version);
} // namespace IMGRagdollDebugSerialization

class UWorld;
namespace IMGRagdollDebugPresentation
{
IMAGINEGAME_API bool IsShown();
IMAGINEGAME_API void Clear(UWorld* World);
IMAGINEGAME_API void Draw(UWorld* World, const FRagdollDebugFrame& Frame);
} // namespace IMGRagdollDebugPresentation
