#pragma once

#include "CoreMinimal.h"
#include "Character/Ragdoll/IMGRagdollDebugTypes.h"

#define IMG_RAGDOLL_DEBUG_ENABLED (!(UE_BUILD_SHIPPING || UE_BUILD_TEST))

class AActor;
class UWorld;
enum class ERagdollIssue : uint8;

namespace IMGRagdollDebug
{
#if IMG_RAGDOLL_DEBUG_ENABLED
using EStage = ERagdollDebugStage;
using EPhase = ERagdollDebugPhase;
using EPrimitive = ERagdollDebugPrimitive;
using FCommand = FRagdollDebugShape;

enum class ELifetime : uint8
{
	Snapshot,
	Live
};

struct FAbilitySnapshot
{
	FString Stage;
	FString AbilitySpec;
	FString AbilityClassPath;
	FString RecoveryWaitReason;
	int32 PredictionKey = 0;
	uint32 Session = 0;
	uint32 ImpactRevision = 0;
	uint32 Attempt = 0;
	float StableSeconds = 0.f;
	float RequiredStableTime = 0.f;
	float EffectiveMaxLinearSpeed = 0.f;
	float EffectiveMaxAngularSpeed = 0.f;
	bool bActive = false;
	bool bPredictedRecovery = false;
	bool bAwaitingAuthorityEnd = false;
};

// A synchronous observation stack; never retained by gameplay or SavedMove closures.
class FScope
{
public:
	FScope(const AActor* Actor, EPhase Phase);
	~FScope();
	FScope(const FScope&) = delete;
	FScope& operator=(const FScope&) = delete;

	const AActor* GetActor() const { return Actor.Get(); }
	EPhase GetPhase() const { return Phase; }

private:
	TWeakObjectPtr<const AActor> Actor;
	FScope* Previous = nullptr;
	EPhase Phase = EPhase::External;
};

void Startup();
void Shutdown();
bool IsEnabled();
bool IsObserving(const AActor* Actor);
void ReleaseActor(const AActor* Actor);
void FlushRecording();

void UpdateAbilitySnapshot(const AActor* Actor, const FAbilitySnapshot& InSnapshot);
void ClearAbilitySnapshot(const AActor* Actor);

void Event(
	const AActor* Actor,
	const TCHAR* Name,
	const FString& Detail,
	bool bWarning = false,
	EStage Stage = EStage::Lifecycle,
	const FString& AbilitySpec = FString(),
	int32 PredictionKey = 0);

void PlacementCandidate(
	const AActor* Actor,
	const FTransform& Transform,
	ERagdollIssue Issue,
	const FVector& BodyLocalOffset,
	const FVector& BodyLocation,
	bool bHasBodyLocation,
	const TCHAR* Label = TEXT("Placement"));

void Line(
	const UWorld* World,
	const FVector& Start,
	const FVector& End,
	const FColor& Color,
	float Thickness = 1.f,
	ELifetime Lifetime = ELifetime::Snapshot,
	EStage Stage = EStage::Movement);

void Arrow(
	const UWorld* World,
	const FVector& Start,
	const FVector& End,
	const FColor& Color,
	ELifetime Lifetime = ELifetime::Snapshot,
	EStage Stage = EStage::Movement);

void Point(
	const UWorld* World,
	const FVector& Location,
	const FColor& Color,
	float Size = 3.f,
	ELifetime Lifetime = ELifetime::Snapshot,
	EStage Stage = EStage::Movement);

void Sphere(
	const UWorld* World,
	const FVector& Center,
	float Radius,
	const FColor& Color,
	ELifetime Lifetime = ELifetime::Snapshot,
	EStage Stage = EStage::Movement);

void Capsule(
	const UWorld* World,
	const FVector& Center,
	float HalfHeight,
	float Radius,
	const FRotator& Rotation,
	const FColor& Color,
	ELifetime Lifetime = ELifetime::Snapshot,
	EStage Stage = EStage::Movement,
	const TCHAR* Purpose = TEXT(""));

void LimbContact(
	const AActor* Actor,
	const FVector& PreIKPos,
	const FVector* TargetPos,
	const FVector* ProbeStart,
	const FVector* ProbeEnd,
	float ProbeRadius,
	const FVector* HitPoint,
	const FVector* HitNormal,
	const FColor& ContactColor,
	const FColor& SideColor);

void GroundingProbe(
	const AActor* Actor,
	const FVector& Start,
	const FVector& End,
	float Radius,
	bool bHit,
	const FVector& HitPoint,
	const FVector& HitNormal);

void GroundingPlane(const AActor* Actor, const FVector& Origin, const FVector& Normal);
#endif
} // namespace IMGRagdollDebug
