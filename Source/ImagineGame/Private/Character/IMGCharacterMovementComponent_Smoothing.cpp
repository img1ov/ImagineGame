#include "Character/IMGCharacterMovementComponent.h"

#include "Components/CapsuleComponent.h"
#include "Components/SkeletalMeshComponent.h"
#include "GameFramework/Character.h"
#include "HAL/IConsoleManager.h"

namespace IMGMovementSmoothing
{
	static TAutoConsoleVariable<bool> CVarAutonomousMeshSmoothing(
		TEXT("IMG.Movement.AutonomousMeshSmoothing"),
		true,
		TEXT("Smooth bounded post-replay corrections on the owning client's character mesh."),
		ECVF_Default);

	constexpr double AutonomousMeshSmoothingSmallDistance = 40.0;
	constexpr double AutonomousMeshSmoothingMaxDistance = 200.0;
	constexpr double AutonomousMeshSmoothingTimeConstant = 0.08;
	constexpr double AutonomousMeshSmoothingMaxTimeConstant = 0.14;
	constexpr double RootMotionMeshSmoothingSmallDistance = 20.0;
	constexpr double RootMotionMeshSmoothingMaxDistance = 80.0;
	constexpr double RootMotionMeshSmoothingTimeConstant = 0.06;
	constexpr double RootMotionMeshSmoothingMaxTimeConstant = 0.10;
	constexpr double AutonomousMeshSmoothingTolerance = 0.1;
	static_assert(AutonomousMeshSmoothingMaxDistance > AutonomousMeshSmoothingSmallDistance
		&& AutonomousMeshSmoothingSmallDistance >= 0.0);
	static_assert(AutonomousMeshSmoothingTimeConstant > 0.0
		&& AutonomousMeshSmoothingMaxTimeConstant >= AutonomousMeshSmoothingTimeConstant);
	static_assert(RootMotionMeshSmoothingMaxDistance > RootMotionMeshSmoothingSmallDistance
		&& RootMotionMeshSmoothingSmallDistance >= 0.0);
	static_assert(RootMotionMeshSmoothingTimeConstant > 0.0
		&& RootMotionMeshSmoothingMaxTimeConstant >= RootMotionMeshSmoothingTimeConstant);
}

void FAutonomousMeshSmoothingState::ResetTracking()
{
	Mesh.Reset();
	PreCorrectionLocation.Reset();
	WorldOffset = FVector::ZeroVector;
	bRootMotionCorrection = false;
}

void UIMGCharacterMovementComponent::SmoothClientPosition(float DeltaSeconds)
{
	if (!HasValidData() || NetworkSmoothingMode == ENetworkSmoothingMode::Disabled)
	{
		return;
	}

	const USkeletalMeshComponent* Mesh = CharacterOwner->GetMesh();
	if (Mesh && Mesh->GetAttachParent() != UpdatedComponent)
	{
		// Detached mesh (ragdoll or recovery pose hold) must never receive capsule-relative smoothing as world coords.
		SmoothClientPosition_Interpolate(DeltaSeconds);
		if (NetworkSmoothingMode == ENetworkSmoothingMode::Linear)
		{
			if (const FNetworkPredictionData_Client_Character* ClientData = GetPredictionData_Client_Character())
			{
				if (!UpdatedComponent->GetComponentQuat().Equals(ClientData->MeshRotationOffset, 1e-6f))
				{
					UpdatedComponent->SetWorldRotation(ClientData->MeshRotationOffset);
				}
			}
		}
		return;
	}

	Super::SmoothClientPosition(DeltaSeconds);
}

void UIMGCharacterMovementComponent::ResetRagdollMeshSmoothing(int32 ExpectedSession)
{
	USkeletalMeshComponent* Mesh = HasValidData() ? CharacterOwner->GetMesh() : nullptr;
	if (!Mesh || Mesh->GetAttachParent() != UpdatedComponent || Mesh->IsSimulatingPhysics()
		|| ExpectedSession == 0 || ExpectedSession != ActiveRagdollState.Session
		|| ActiveRagdollState.Phase == ERagdollPhase::Simulating || CharacterOwner->bClientUpdating)
	{
		return;
	}
	ResetAutonomousMeshSmoothing();
	if (!HasPredictionData_Client())
	{
		return;
	}
	FNetworkPredictionData_Client_Character* ClientData = GetPredictionData_Client_Character();
	// The pose bridge already compensates the capsule rebase; do not apply it again as a mesh offset.
	ClientData->MeshTranslationOffset = FVector::ZeroVector;
	ClientData->OriginalMeshTranslationOffset = FVector::ZeroVector;
	const FQuat Rotation = NetworkSmoothingMode == ENetworkSmoothingMode::Linear
		? UpdatedComponent->GetComponentQuat() : FQuat::Identity;
	ClientData->MeshRotationOffset = Rotation;
	ClientData->OriginalMeshRotationOffset = Rotation;
	ClientData->MeshRotationTarget = Rotation;
	bNetworkSmoothingComplete = true;
}

void UIMGCharacterMovementComponent::OnClientCorrectionReceived(
	FNetworkPredictionData_Client_Character& ClientData,
	float TimeStamp,
	FVector NewLocation,
	FVector NewVelocity,
	FMovementBaseInterfaceData* NewMovementBaseInterfaceData,
	FName NewBaseBoneName,
	bool bHasBase,
	bool bBaseRelativePosition,
	uint8 ServerMovementMode,
	FVector ServerGravityDirection)
{
	const FCharacterMoveResponseDataContainer& Response = GetMoveResponseDataContainer();
	USkeletalMeshComponent* Mesh = GetAutonomousSmoothingMesh();
	TEnumAsByte<EMovementMode> ServerMode(MOVE_None), ServerGroundMode(MOVE_None);
	uint8 ServerCustomMode = 0;
	UnpackNetworkMovementMode(ServerMovementMode, ServerMode, ServerCustomMode, ServerGroundMode);
	const bool bCompatibleRootMotionMode = ServerMode == MovementMode
		&& (ServerMode == MOVE_Flying || ServerMode == MOVE_Walking || ServerMode == MOVE_NavWalking || ServerMode == MOVE_Falling);
	const bool bAllowCorrectionSmoothing = Mesh
		&& !Response.bRootMotionSourceCorrection
		&& (!Response.bRootMotionMontageCorrection || bCompatibleRootMotionMode);
	if (bAllowCorrectionSmoothing)
	{
		if (AutonomousMeshSmoothing.Mesh.Get() != Mesh)
		{
			ResetAutonomousMeshSmoothing();
			AutonomousMeshSmoothing.Mesh = Mesh;
		}
		AutonomousMeshSmoothing.bRootMotionCorrection |= Response.bRootMotionMontageCorrection || IsFlying();
		// Several corrections can arrive before a single replay. Keep the original displayed position.
		if (!AutonomousMeshSmoothing.PreCorrectionLocation.IsSet())
		{
			AutonomousMeshSmoothing.PreCorrectionLocation = UpdatedComponent->GetComponentLocation();
		}
	}
	else
	{
		if (GetMovementNetDiagnosticsLevel() >= 1)
		{
			UE_LOG(LogIMGMovementNet, Log,
				TEXT("[AutonomousMeshCorrectionSkipped] Actor=%s Mode=%u ServerMode=%u EligibleMesh=%d MontageCorrection=%d SourceCorrection=%d"),
				*GetPathNameSafe(CharacterOwner.Get()), static_cast<uint8>(MovementMode), static_cast<uint8>(ServerMode),
				Mesh != nullptr, Response.bRootMotionMontageCorrection, Response.bRootMotionSourceCorrection);
		}
		ResetAutonomousMeshSmoothing();
	}

	Super::OnClientCorrectionReceived(
		ClientData, TimeStamp, NewLocation, NewVelocity,
		NewMovementBaseInterfaceData, NewBaseBoneName, bHasBase,
		bBaseRelativePosition, ServerMovementMode, ServerGravityDirection);
}

USkeletalMeshComponent* UIMGCharacterMovementComponent::GetAutonomousSmoothingMesh() const
{
	if (!IMGMovementSmoothing::CVarAutonomousMeshSmoothing.GetValueOnGameThread()
		|| !HasValidData()
		|| !IsRegistered()
		|| !IsActive()
		|| IsBeingDestroyed()
		|| CharacterOwner->IsActorBeingDestroyed()
		|| CharacterOwner->GetLocalRole() != ROLE_AutonomousProxy
		|| !CharacterOwner->IsLocallyControlled()
		|| (!IsMovingOnGround() && !IsFalling() && !IsFlying())
		|| ActiveRagdollState.Phase != ERagdollPhase::Inactive
		|| (ActiveRagdollState.bHasRecovery && RagdollRuntime.RecoveryAppliedSession != ActiveRagdollState.Session)
		|| UpdatedComponent != CharacterOwner->GetCapsuleComponent()
		|| UpdatedComponent->IsSimulatingPhysics()
		|| HasRootMotionSources())
	{
		return nullptr;
	}

	USkeletalMeshComponent* Mesh = CharacterOwner->GetMesh();
	if (!IsValid(Mesh)
		|| !Mesh->IsRegistered()
		|| Mesh->IsBeingDestroyed()
		|| Mesh->GetAttachParent() != UpdatedComponent
		|| Mesh->IsUsingAbsoluteLocation()
		|| (Mesh->IsAnySimulatingPhysics()
			&& Mesh->PhysicsTransformUpdateMode != EPhysicsTransformUpdateMode::ComponentTransformIsKinematic))
	{
		return nullptr;
	}
	return Mesh;
}

void UIMGCharacterMovementComponent::FinishAutonomousMeshCorrection()
{
	if (!AutonomousMeshSmoothing.PreCorrectionLocation.IsSet())
	{
		return;
	}

	const USkeletalMeshComponent* Mesh = GetAutonomousSmoothingMesh();
	if (!Mesh || Mesh != AutonomousMeshSmoothing.Mesh.Get())
	{
		ResetAutonomousMeshSmoothing();
		return;
	}

	const FVector PostReplayDelta = UpdatedComponent->GetComponentLocation() - AutonomousMeshSmoothing.PreCorrectionLocation.GetValue();
	AutonomousMeshSmoothing.PreCorrectionLocation.Reset();

	const bool bRootMotionSmoothing = AutonomousMeshSmoothing.bRootMotionCorrection || IsFlying();
	const double MaxDistance = bRootMotionSmoothing
		? IMGMovementSmoothing::RootMotionMeshSmoothingMaxDistance
		: IMGMovementSmoothing::AutonomousMeshSmoothingMaxDistance;
	const bool bSmoothCorrection = !PostReplayDelta.ContainsNaN()
		&& PostReplayDelta.SizeSquared() <= FMath::Square(MaxDistance);
	if (bSmoothCorrection)
	{
		AutonomousMeshSmoothing.WorldOffset = (AutonomousMeshSmoothing.WorldOffset - PostReplayDelta)
			.GetClampedToMaxSize(MaxDistance);
	}
	else
	{
		AutonomousMeshSmoothing.WorldOffset = FVector::ZeroVector;
		AutonomousMeshSmoothing.bRootMotionCorrection = false;
	}

	if (GetMovementNetDiagnosticsLevel() >= 1)
	{
		UE_LOG(LogIMGMovementNet, Log,
			TEXT("[AutonomousMeshCorrection] Actor=%s PostReplayDelta=%s MeshOffset=%s WithinLimit=%d Limit=%.0f RootMotion=%d"),
			*GetPathNameSafe(CharacterOwner.Get()),
			*PostReplayDelta.ToCompactString(),
			*AutonomousMeshSmoothing.WorldOffset.ToCompactString(),
			bSmoothCorrection, MaxDistance, bRootMotionSmoothing);
	}
}

FVector UIMGCharacterMovementComponent::GetAutonomousCorrectionOffset() const
{
	const USkeletalMeshComponent* Mesh = GetAutonomousSmoothingMesh();
	return Mesh && Mesh == AutonomousMeshSmoothing.Mesh.Get()
		? AutonomousMeshSmoothing.WorldOffset : FVector::ZeroVector;
}

void UIMGCharacterMovementComponent::DecayAutonomousMeshOffset(float DeltaTime)
{
	if (!AutonomousMeshSmoothing.PreCorrectionLocation.IsSet()
		&& !AutonomousMeshSmoothing.WorldOffset.IsZero()
		&& DeltaTime > 0.f)
	{
		const bool bRootMotionSmoothing = AutonomousMeshSmoothing.bRootMotionCorrection || IsFlying();
		const double SmallDistance = bRootMotionSmoothing
			? IMGMovementSmoothing::RootMotionMeshSmoothingSmallDistance
			: IMGMovementSmoothing::AutonomousMeshSmoothingSmallDistance;
		const double MaxDistance = bRootMotionSmoothing
			? IMGMovementSmoothing::RootMotionMeshSmoothingMaxDistance
			: IMGMovementSmoothing::AutonomousMeshSmoothingMaxDistance;
		const double MinTimeConstant = bRootMotionSmoothing
			? IMGMovementSmoothing::RootMotionMeshSmoothingTimeConstant
			: IMGMovementSmoothing::AutonomousMeshSmoothingTimeConstant;
		const double MaxTimeConstant = bRootMotionSmoothing
			? IMGMovementSmoothing::RootMotionMeshSmoothingMaxTimeConstant
			: IMGMovementSmoothing::AutonomousMeshSmoothingMaxTimeConstant;
		const double DistanceAlpha = FMath::Clamp(
			(AutonomousMeshSmoothing.WorldOffset.Size() - SmallDistance) / (MaxDistance - SmallDistance),
			0.0, 1.0);
		// Preserve the short response for small errors while giving larger corrections time to settle.
		const double TimeConstant = FMath::Lerp(MinTimeConstant, MaxTimeConstant, DistanceAlpha);
		AutonomousMeshSmoothing.WorldOffset *= FMath::Exp(-DeltaTime / TimeConstant);
	}
}

void UIMGCharacterMovementComponent::ApplyAutonomousMeshOffset()
{
	if (!AutonomousMeshSmoothing.AppliedRelativeOffset.IsZero())
	{
		return;
	}

	if (!AutonomousMeshSmoothing.PreCorrectionLocation.IsSet()
		&& AutonomousMeshSmoothing.WorldOffset.IsNearlyZero(IMGMovementSmoothing::AutonomousMeshSmoothingTolerance))
	{
		AutonomousMeshSmoothing.Mesh.Reset();
		AutonomousMeshSmoothing.WorldOffset = FVector::ZeroVector;
		AutonomousMeshSmoothing.bRootMotionCorrection = false;
		return;
	}

	USkeletalMeshComponent* Mesh = GetAutonomousSmoothingMesh();
	if (!Mesh || Mesh != AutonomousMeshSmoothing.Mesh.Get())
	{
		ResetAutonomousMeshSmoothing();
		return;
	}

	const FTransform ParentTransform = UpdatedComponent->GetSocketTransform(Mesh->GetAttachSocketName());
	AutonomousMeshSmoothing.AppliedRelativeOffset = ParentTransform.InverseTransformVector(AutonomousMeshSmoothing.WorldOffset);
	if (!AutonomousMeshSmoothing.AppliedRelativeOffset.IsZero())
	{
		AutonomousMeshSmoothing.AppliedRelativeLocation = Mesh->GetRelativeLocation() + AutonomousMeshSmoothing.AppliedRelativeOffset;
		// Update the mesh presentation without a movement sweep or a physics transform update.
		Mesh->SetRelativeLocation_Direct(AutonomousMeshSmoothing.AppliedRelativeLocation);
		Mesh->UpdateComponentToWorld(EUpdateTransformFlags::SkipPhysicsUpdate);
	}
}

void UIMGCharacterMovementComponent::RemoveAutonomousMeshOffset()
{
	const FVector RelativeOffset = AutonomousMeshSmoothing.AppliedRelativeOffset;
	if (RelativeOffset.IsZero())
	{
		return;
	}

	AutonomousMeshSmoothing.AppliedRelativeOffset = FVector::ZeroVector;
	if (USkeletalMeshComponent* Mesh = AutonomousMeshSmoothing.Mesh.Get(); Mesh && !Mesh->IsBeingDestroyed())
	{
		const FVector CurrentLocation = Mesh->GetRelativeLocation();
		FVector RestoredLocation = CurrentLocation;
		// A stance or another owner may have replaced a relative axis since we applied the offset.
		for (int32 Axis = 0; Axis < 3; ++Axis)
		{
			if (CurrentLocation[Axis] == AutonomousMeshSmoothing.AppliedRelativeLocation[Axis])
			{
				RestoredLocation[Axis] -= RelativeOffset[Axis];
			}
		}
		if (RestoredLocation != CurrentLocation)
		{
			Mesh->SetRelativeLocation_Direct(RestoredLocation);
			Mesh->UpdateComponentToWorld(EUpdateTransformFlags::SkipPhysicsUpdate);
		}
	}
}

void UIMGCharacterMovementComponent::ResetAutonomousMeshSmoothing()
{
	RemoveAutonomousMeshOffset();
	AutonomousMeshSmoothing.ResetTracking();
}
