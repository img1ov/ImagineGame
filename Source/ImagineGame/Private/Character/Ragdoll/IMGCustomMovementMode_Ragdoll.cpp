#include "Character/Ragdoll/IMGCustomMovementMode_Ragdoll.h"

#include "Character/IMGCharacterMovementComponent.h"
#include "Components/CapsuleComponent.h"
#include "Components/SkeletalMeshComponent.h"
#include "DrawDebugHelpers.h"
#include "Engine/ReplicatedState.h"
#include "Engine/ScopedMovementUpdate.h"
#include "Engine/World.h"
#include "GameFramework/Character.h"
#include "HAL/IConsoleManager.h"

struct FRagdollPlacementContext
{
	FVector Origin = FVector::ZeroVector;
	FVector Up = FVector::UpVector;
	FQuat OriginRotation = FQuat::Identity;
	FCollisionShape CapsuleShape;
	float CapsuleRadius = 0.f;
	ECollisionChannel Channel = ECC_Pawn;
	FCollisionQueryParams Query;
	FCollisionResponseParams Responses;
	FVector BodyLocation = FVector::ZeroVector;
	bool bHasBodyTarget = false;
	bool bOriginOverlapping = false;
};

namespace IMGRagdollMode
{
	constexpr float UpAlignmentCosThreshold = 0.999f;
	constexpr float PlaneConstraintTolerance = 0.01f;
	constexpr float PlacementRangeMargin = 0.1f;
	constexpr float FloorCheckExtraDistance = 0.1f;
	constexpr float MaxDebugDuration = 10.0f;
	constexpr int32 FloorSweepLiftSteps = 4;
	constexpr float FirstMoveFollowTime = 0.1f;
	constexpr float LongFollowRadiusMultiplier = 1.5f;
	constexpr float FollowPathLiftRadiusMultiplier = 0.5f;
	constexpr float GroundObstructionMinUpDot = 0.5f;

#if ENABLE_DRAW_DEBUG
	TAutoConsoleVariable<int32> DebugDraw(
		TEXT("IMG.Ragdoll.DebugDraw"),
		0,
		TEXT("0: off, 1: actual CMC capsule/follow target and get-up full-body contacts/grounding, 2: also placement candidates/support/path and grounding probes."),
		ECVF_Cheat);

	void DrawMovementAnchor(const UIMGCharacterMovementComponent& Movement)
	{
		const ACharacter* Character = Movement.GetCharacterOwner();
		if (DebugDraw.GetValueOnGameThread() < 1 || !Movement.HasValidData()
			|| !IsValid(Character) || Character->bClientUpdating
			|| Movement.GetRagdollMovementPhase() == ERagdollPhase::Inactive)
		{
			return;
		}
		const UCapsuleComponent* Capsule = Character->GetCapsuleComponent();
		if (!IsValid(Capsule) || !Movement.GetWorld())
		{
			return;
		}
		const FVector Location = Movement.UpdatedComponent->GetComponentLocation();
		DrawDebugCapsule(Movement.GetWorld(), Location, Capsule->GetScaledCapsuleHalfHeight(),
			Capsule->GetScaledCapsuleRadius(), Movement.UpdatedComponent->GetComponentQuat(),
			FColor::Cyan, false, 0.f);
		DrawDebugString(Movement.GetWorld(), Location - Movement.GetGravityDirection() * Capsule->GetScaledCapsuleHalfHeight(),
			FString::Printf(TEXT("CMC %s %s Role=%d Session=%d Phase=%s %s"),
				*Movement.GetWorld()->GetName(), *Character->GetName(), static_cast<int32>(Character->GetLocalRole()),
				Movement.GetRagdollMovementSession(),
				Movement.IsRagdollRecovering() ? TEXT("Recovering") : TEXT("Simulating"),
				*Location.ToCompactString()), nullptr, FColor::Cyan, 0.f);
	}

	TAutoConsoleVariable<float> DebugDuration(
		TEXT("IMG.Ragdoll.DebugDuration"),
		2.0f,
		TEXT("Lifetime of explicit recovery/exit query drawings."),
		ECVF_Cheat);

	void DrawPlacement(
		const UIMGCharacterMovementComponent& Movement,
		const FTransform& Transform,
		ERagdollIssue Issue,
		const FVector& BodyLocalOffset = FVector::ZeroVector)
	{
		const ACharacter* Character = Movement.GetCharacterOwner();
		if (DebugDraw.GetValueOnGameThread() < 2 || !IsValid(Character) || Character->bClientUpdating)
		{
			return;
		}

		const UCapsuleComponent* Capsule = Character->GetCapsuleComponent();
		const float Duration = FMath::Clamp(DebugDuration.GetValueOnGameThread(), 0.0f, MaxDebugDuration);
		const FColor Color = Issue == ERagdollIssue::None ? FColor::Green : FColor::Red;
		DrawDebugCapsule(
			Movement.GetWorld(),
			Transform.GetLocation(),
			Capsule->GetScaledCapsuleHalfHeight(),
			Capsule->GetScaledCapsuleRadius(),
			Transform.GetRotation(),
			Color,
			false,
			Duration);
		DrawDebugLine(Movement.GetWorld(), Capsule->GetComponentLocation(), Transform.GetLocation(), Color, false, Duration);

		const FRagdollMovementInput Target = Movement.GetRagdollMovementInput();
		if (Target.IsValid()
			&& Target.Session == Movement.GetRagdollMovementSession()
			&& !BodyLocalOffset.ContainsNaN()
			&& BodyLocalOffset.SizeSquared() <= FMath::Square(Movement.GetRagdollMovementState().Settings.MaxTargetDistance))
		{
			const FVector BodyLocation = FRepMovement::RebaseOntoLocalOrigin(Target.PelvisLocation, &Movement);
			const FVector MatchedBodyLocation = Transform.TransformPosition(BodyLocalOffset);
			DrawDebugPoint(Movement.GetWorld(), BodyLocation, 8.0f, FColor::Cyan, false, Duration);
			DrawDebugPoint(Movement.GetWorld(), MatchedBodyLocation, 8.0f, FColor::Yellow, false, Duration);
			DrawDebugLine(Movement.GetWorld(), BodyLocation, MatchedBodyLocation, Color, false, Duration);
			DrawDebugLine(Movement.GetWorld(), MatchedBodyLocation, Transform.GetLocation(), Color, false, Duration);
		}

		DrawDebugString(
			Movement.GetWorld(),
			Transform.GetLocation(),
			FString::Printf(
				TEXT("%s Role=%d Session=%d %s"),
				*GetNameSafe(Movement.GetOwner()),
				static_cast<int32>(Character->GetLocalRole()),
				Movement.GetRagdollMovementSession(),
				*StaticEnum<ERagdollIssue>()->GetNameStringByValue(static_cast<int64>(Issue))),
			nullptr,
			Color,
			Duration);
	}

	void DrawFollowIssue(const UIMGCharacterMovementComponent& Movement, const FVector& Target, ERagdollIssue Issue)
	{
		const ACharacter* Character = Movement.GetCharacterOwner();
		if (DebugDraw.GetValueOnGameThread() < 1 || !IsValid(Character) || Character->bClientUpdating)
		{
			return;
		}

		const FVector Origin = Movement.UpdatedComponent->GetComponentLocation();
		DrawDebugLine(Movement.GetWorld(), Origin, Target, FColor::Red);
		DrawDebugPoint(Movement.GetWorld(), Target, 10.0f, FColor::Red);
		DrawDebugString(
			Movement.GetWorld(),
			Origin,
			FString::Printf(
				TEXT("%s Role=%d Session=%d %s"),
				*GetNameSafe(Movement.GetOwner()),
				static_cast<int32>(Character->GetLocalRole()),
				Movement.GetRagdollMovementSession(),
				*StaticEnum<ERagdollIssue>()->GetNameStringByValue(static_cast<int64>(Issue))),
			nullptr,
			FColor::Red,
			0.0f);
	}
#endif

	ERagdollIssue ResolveInputIssue(const FRagdollMovementInput& Input, uint16 ExpectedSession)
	{
		if (Input.Session != 0 && Input.Session != ExpectedSession)
		{
			return ERagdollIssue::SessionMismatch;
		}
		if (Input.Status == ERagdollTargetStatus::Expired)
		{
			return ERagdollIssue::ExpiredTarget;
		}
		return Input.Status == ERagdollTargetStatus::Ready
			? ERagdollIssue::InvalidTarget
			: ERagdollIssue::MissingTarget;
	}

	int32 GetPlacementIssuePriority(ERagdollIssue Issue)
	{
		switch (Issue)
		{
		case ERagdollIssue::PlacementPathBlocked:
			return 4;
		case ERagdollIssue::PlacementBlocked:
			return 3;
		case ERagdollIssue::UnwalkableFloor:
			return 2;
		case ERagdollIssue::NoFloor:
			return 1;
		default:
			return 0;
		}
	}

	FVector ComputeSearchCandidateOrigin(
		const FVector& Origin,
		const FVector& Forward,
		const FVector& Right,
		const FRagdollSettings& Settings,
		int32 Index)
	{
		if (Index == 0)
		{
			return Origin;
		}

		const int32 Ring = (Index - 1) / Settings.RecoverySearchSamples + 1;
		const float Angle = 2.0f * PI * ((Index - 1) % Settings.RecoverySearchSamples) / Settings.RecoverySearchSamples;
		const float RingRadius = Settings.RecoverySearchRadius * Ring / Settings.RecoverySearchRings;
		return Origin + (Forward * FMath::Cos(Angle) + Right * FMath::Sin(Angle)) * RingRadius;
	}

}

bool FIMGCustomMovementMode_Ragdoll::ResolveWalkableFloorPosition(
	const UIMGCharacterMovementComponent& Movement, const FQuat& Rotation,
	const FCollisionQueryParams& Query, const FCollisionResponseParams& Responses,
	FVector& InOutPosition, ERagdollIssue& OutIssue) const
{
	const FRagdollSettings& Settings = Movement.GetRagdollMovementState().Settings;
	const UCapsuleComponent* Capsule = Movement.CharacterOwner->GetCapsuleComponent();
	const FVector Up = -Movement.GetGravityDirection();
	const float Radius = Capsule->GetScaledCapsuleRadius();
	const float HalfHeight = Capsule->GetScaledCapsuleHalfHeight();
	const ECollisionChannel Channel = Capsule->GetCollisionObjectType();
	const FCollisionShape Shape = FCollisionShape::MakeCapsule(Radius, HalfHeight);
	FHitResult Ground;
	const FVector TraceEnd = InOutPosition - Up * (HalfHeight + Settings.RecoveryTraceDistance);
	const bool bHitGround = Movement.GetWorld()->LineTraceSingleByChannel(
		Ground, InOutPosition, TraceEnd, Channel, Query, Responses) && !Ground.bStartPenetrating;

#if ENABLE_DRAW_DEBUG
	if (IMGRagdollMode::DebugDraw.GetValueOnGameThread() >= 2)
	{
		DrawDebugLine(
			Movement.GetWorld(),
			InOutPosition,
			TraceEnd,
			FColor::Cyan,
			false,
			FMath::Clamp(IMGRagdollMode::DebugDuration.GetValueOnGameThread(), 0.0f, IMGRagdollMode::MaxDebugDuration));
	}
#endif

	if (!bHitGround)
	{
		OutIssue = ERagdollIssue::NoFloor;
		return false;
	}
	if (!Movement.IsWalkable(Ground))
	{
		OutIssue = ERagdollIssue::UnwalkableFloor;
		return false;
	}

	const FVector SurfaceCenter = Ground.ImpactPoint + Up * HalfHeight;
	const float Clearance = Settings.GetEffectiveFloorClearance(UCharacterMovementComponent::MAX_FLOOR_DIST);
	OutIssue = ERagdollIssue::PlacementBlocked;

	for (int32 Lift = 0; Lift <= IMGRagdollMode::FloorSweepLiftSteps; ++Lift)
	{
		const FVector SweepStart = SurfaceCenter + Up * (Clearance + Radius * Lift / static_cast<float>(IMGRagdollMode::FloorSweepLiftSteps));
		if (Movement.GetWorld()->OverlapBlockingTestByChannel(SweepStart, Rotation, Channel, Shape, Query, Responses))
		{
			continue;
		}

		const bool bSweptFloor = Movement.GetWorld()->SweepSingleByChannel(
			Ground, SweepStart, SurfaceCenter - Up * Radius, Rotation, Channel, Shape, Query, Responses)
			&& !Ground.bStartPenetrating
			&& Movement.IsWalkable(Ground)
			&& Movement.IsWithinEdgeTolerance(Ground.Location, Ground.ImpactPoint, Radius);
		if (bSweptFloor)
		{
			InOutPosition = Ground.Location + Up * Clearance;
			return true;
		}
		return false;
	}

	return false;
}

void FIMGCustomMovementMode_Ragdoll::DrawDebug(const UIMGCharacterMovementComponent& Movement) const
{
#if ENABLE_DRAW_DEBUG
	// Recovery uses Walking, so the drawing belongs to the outer CMC tick rather than Custom physics.
	IMGRagdollMode::DrawMovementAnchor(Movement);
	const ACharacter* Character = Movement.GetCharacterOwner();
	if (IMGRagdollMode::DebugDraw.GetValueOnGameThread() < 2 || !Movement.HasValidData()
		|| !IsValid(Character) || Character->bClientUpdating || !Movement.IsRagdollRecovering()
		|| !Movement.GetRagdollMovementState().bHasRecovery)
	{
		return;
	}
	const UCapsuleComponent* Capsule = Character->GetCapsuleComponent();
	const FTransform Placement = Movement.GetRagdollPlacementTransform();
	if (!IsValid(Capsule) || !Movement.GetWorld() || !Placement.IsValid())
	{
		return;
	}
	DrawDebugCapsule(Movement.GetWorld(), Placement.GetLocation(), Capsule->GetScaledCapsuleHalfHeight(),
		Capsule->GetScaledCapsuleRadius(), Placement.GetRotation(), FColor::Orange, false, 0.f);
	DrawDebugLine(Movement.GetWorld(), Placement.GetLocation(), Movement.UpdatedComponent->GetComponentLocation(),
		FColor::Orange, false, 0.f);
#endif
}

void FIMGCustomMovementMode_Ragdoll::Enter(UIMGCharacterMovementComponent& Movement)
{
	if (!Movement.HasValidData())
	{
		return;
	}

	UCapsuleComponent* Capsule = Movement.CharacterOwner->GetCapsuleComponent();
	if (!IsValid(Capsule))
	{
		return;
	}

	FScopedMovementUpdate ScopedCapsuleUpdate(Capsule, EScopedUpdate::DeferredUpdates);
	AcquireOrientation(Movement);
	if (!bOwnsCapsuleCollision)
	{
		SavedProfile = Capsule->GetCollisionProfileName();
		SavedResponses = Capsule->GetCollisionResponseToChannels();
		SavedCollisionEnabled = Capsule->GetCollisionEnabled();
		bOwnsCapsuleCollision = true;
	}

	// The articulated body owns contact. The capsule remains only a logical CMC root until safe placement.
	Capsule->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	NormalizeStance(Movement);
	if (!Movement.HasValidData() || !Movement.IsRagdollMovementMode())
	{
		return;
	}
	Movement.SetBase(static_cast<FMovementBaseInterfaceData*>(nullptr));
	Movement.CurrentFloor.Clear();
	Movement.ClearAccumulatedForces();
	Movement.CurrentRootMotion.Clear();
	Movement.RootMotionParams.Clear();
}

void FIMGCustomMovementMode_Ragdoll::NormalizeStance(UIMGCharacterMovementComponent& Movement)
{
	if (!Movement.HasValidData() || Movement.GetStance() == EIMGStance::Stand)
	{
		return;
	}
	UCapsuleComponent* Capsule = Movement.CharacterOwner->GetCapsuleComponent();
	USkeletalMeshComponent* Mesh = Movement.CharacterOwner->GetMesh();
	const bool bAttachedMesh = Mesh && Mesh->GetAttachParent() == Capsule;
	const FTransform EntryMeshWorld = bAttachedMesh ? Mesh->GetComponentTransform() : FTransform::Identity;
	{
		const FScopedPreventAttachedComponentMove PreservePose(
			Mesh && Mesh->GetAttachParent() == Capsule ? Mesh : nullptr);
		const FVector TranslationOffset = Movement.ClientPredictionData
			? Movement.ClientPredictionData->MeshTranslationOffset : FVector::ZeroVector;
		const FVector OriginalTranslationOffset = Movement.ClientPredictionData
			? Movement.ClientPredictionData->OriginalMeshTranslationOffset : FVector::ZeroVector;
		Movement.StanceMachine.ApplyReplicatedStance(Movement, EIMGStance::Stand);
		if (Movement.HasValidData() && IsValid(Mesh) && bAttachedMesh
			&& Mesh == Movement.CharacterOwner->GetMesh() && Mesh->GetAttachParent() == Capsule)
		{
			Mesh->SetWorldTransform(EntryMeshWorld, false, nullptr, ETeleportType::None);
		}
		if (Movement.ClientPredictionData)
		{
			Movement.ClientPredictionData->MeshTranslationOffset = TranslationOffset;
			Movement.ClientPredictionData->OriginalMeshTranslationOffset = OriginalTranslationOffset;
		}
	}
}

void FIMGCustomMovementMode_Ragdoll::AcquireOrientation(UIMGCharacterMovementComponent& Movement)
{
	if (!Movement.CharacterOwner)
	{
		return;
	}

	if (!bOwnsOrientation)
	{
		bSavedControllerYaw = Movement.CharacterOwner->bUseControllerRotationYaw;
		bSavedControllerPitch = Movement.CharacterOwner->bUseControllerRotationPitch;
		bSavedControllerRoll = Movement.CharacterOwner->bUseControllerRotationRoll;
		bOwnsOrientation = true;
	}

	Movement.CharacterOwner->bUseControllerRotationYaw = false;
	Movement.CharacterOwner->bUseControllerRotationPitch = false;
	Movement.CharacterOwner->bUseControllerRotationRoll = false;
}

void FIMGCustomMovementMode_Ragdoll::Exit(UIMGCharacterMovementComponent& Movement)
{
	if (bOwnsCapsuleCollision && Movement.CharacterOwner)
	{
		UCapsuleComponent* Capsule = Movement.CharacterOwner->GetCapsuleComponent();
		FScopedMovementUpdate ScopedCapsuleUpdate(Capsule, EScopedUpdate::DeferredUpdates);
		bOwnsCapsuleCollision = false;
		if (Movement.MovementMode == MOVE_None)
		{
			Capsule->SetCollisionEnabled(ECollisionEnabled::NoCollision);
		}
		else
		{
			Capsule->SetCollisionProfileName(SavedProfile);
			Capsule->SetCollisionResponseToChannels(SavedResponses);
			Capsule->SetCollisionEnabled(SavedCollisionEnabled);
		}
	}

	bOwnsCapsuleCollision = false;
	Input = FRagdollMovementInput();
	if (!Movement.IsRagdollRecovering())
	{
		ReleaseOrientation(Movement);
	}
	Movement.bForceNextFloorCheck = true;
}

void FIMGCustomMovementMode_Ragdoll::ReleaseOrientation(UIMGCharacterMovementComponent& Movement)
{
	if (bOwnsOrientation && Movement.CharacterOwner)
	{
		Movement.CharacterOwner->bUseControllerRotationYaw = bSavedControllerYaw;
		Movement.CharacterOwner->bUseControllerRotationPitch = bSavedControllerPitch;
		Movement.CharacterOwner->bUseControllerRotationRoll = bSavedControllerRoll;
	}
	bOwnsOrientation = false;
}

bool FIMGCustomMovementMode_Ragdoll::IsFollowPathBlocked(
	const UIMGCharacterMovementComponent& Movement,
	const FVector& PreviousPelvis, const FVector& PelvisLocation) const
{
	const UCapsuleComponent* Capsule = Movement.CharacterOwner->GetCapsuleComponent();
	const ECollisionChannel Channel = Capsule->GetCollisionObjectType();
	const FVector Up = -Movement.GetGravityDirection();
	FCollisionQueryParams Query(SCENE_QUERY_STAT(IMGRagdollFollow), false, Movement.CharacterOwner.Get());
	FCollisionResponseParams Responses;
	Movement.InitCollisionParams(Query, Responses);
	Responses = FCollisionResponseParams(SavedResponses);
	FHitResult Obstruction;
	const bool bBlocked = Movement.GetWorld()->LineTraceSingleByChannel(
		Obstruction, PreviousPelvis, PelvisLocation, Channel, Query, Responses);
	if (!bBlocked || Obstruction.bStartPenetrating
		|| FVector::DotProduct(Obstruction.ImpactNormal, Up) < IMGRagdollMode::GroundObstructionMinUpDot
		|| FVector::DistSquared(PreviousPelvis, PelvisLocation)
			<= FMath::Square(Capsule->GetScaledCapsuleRadius() * IMGRagdollMode::LongFollowRadiusMultiplier))
	{
		return bBlocked;
	}
	// Only a long, floor-obstructed chord can retry above the ground. Both lift segments must be clear.
	const FVector Lift = Up * Capsule->GetScaledCapsuleRadius() * IMGRagdollMode::FollowPathLiftRadiusMultiplier;
	return Movement.GetWorld()->LineTraceSingleByChannel(
		Obstruction, PreviousPelvis, PreviousPelvis + Lift, Channel, Query, Responses)
		|| Movement.GetWorld()->LineTraceSingleByChannel(
			Obstruction, PreviousPelvis + Lift, PelvisLocation + Lift, Channel, Query, Responses)
		|| Movement.GetWorld()->LineTraceSingleByChannel(
			Obstruction, PelvisLocation + Lift, PelvisLocation, Channel, Query, Responses);
}

bool FIMGCustomMovementMode_Ragdoll::ValidateFollowTarget(
	const UIMGCharacterMovementComponent& Movement,
	const FRagdollRepState& State,
	FVector& OutPelvisLocation,
	FVector& OutTargetLocation,
	ERagdollIssue& OutIssue) const
{
	OutPelvisLocation = Movement.UpdatedComponent->GetComponentLocation();
	OutTargetLocation = OutPelvisLocation;
	if (State.Phase != ERagdollPhase::Simulating || Input.Session != State.Session || !Input.IsValid()
		|| FMath::Abs(Input.CapsuleHeightOffset) > Movement.CharacterOwner->GetCapsuleComponent()->GetScaledCapsuleHalfHeight())
	{
		OutIssue = IMGRagdollMode::ResolveInputIssue(Input, State.Session);
		return false;
	}

	const FRagdollSettings& Settings = State.Settings;
	const FVector OldLocation = Movement.UpdatedComponent->GetComponentLocation();
	OutPelvisLocation = FRepMovement::RebaseOntoLocalOrigin(Input.PelvisLocation, &Movement);
	if (FVector::DistSquared(OutPelvisLocation, OldLocation) > FMath::Square(FMath::Max(1.0f, Settings.MaxTargetDistance)))
	{
		OutTargetLocation = OutPelvisLocation;
		OutIssue = ERagdollIssue::TargetTooFar;
		return false;
	}

	const FVector Up = -Movement.GetGravityDirection();
	OutTargetLocation = OutPelvisLocation + Up * Input.CapsuleHeightOffset;
	if (Settings.bValidateTargetPath
		&& IsFollowPathBlocked(Movement, OldLocation - Up * Input.CapsuleHeightOffset, OutPelvisLocation))
	{
		OutIssue = ERagdollIssue::TargetPathBlocked;
		return false;
	}

	OutIssue = ERagdollIssue::None;
	return true;
}

void FIMGCustomMovementMode_Ragdoll::Simulate(UIMGCharacterMovementComponent& Movement, float DeltaTime)
{
	const bool bFirstAcceptedMove = Movement.RagdollRuntime.bFirstAcceptedMove;
	Movement.RagdollRuntime.bFirstAcceptedMove = false;
	if (DeltaTime < UCharacterMovementComponent::MIN_TICK_TIME || !Movement.HasValidData())
	{
		return;
	}

	if (!Movement.CharacterOwner->bClientUpdating)
	{
		NormalizeStance(Movement);
		if (!Movement.HasValidData() || !Movement.IsRagdollMovementMode())
		{
			return;
		}
	}

	Movement.RootMotionParams.Clear();
	Movement.CurrentRootMotion.Clear();

	if (Movement.CharacterOwner->GetLocalRole() == ROLE_SimulatedProxy)
	{
		// Proxies extrapolate CMC's authoritative velocity; their own pelvis is visual only.
		FHitResult Hit;
		Movement.MoveUpdatedComponent(
			Movement.Velocity * DeltaTime,
			Movement.UpdatedComponent->GetComponentQuat(),
			false,
			&Hit);
		return;
	}

	if (Movement.CharacterOwner->HasAuthority()
		&& !Movement.CharacterOwner->IsLocallyControlled()
		&& Movement.CharacterOwner->GetRemoteRole() == ROLE_AutonomousProxy)
	{
		// Forced server updates can run between ticks; they must observe packet silence too.
		Input = Movement.GetRagdollMovementInput();
	}

	const FRagdollRepState& State = Movement.GetRagdollSimulationState();
	FVector PelvisLocation;
	FVector TargetLocation;
	ERagdollIssue FollowIssue = ERagdollIssue::None;
	if (!ValidateFollowTarget(Movement, State, PelvisLocation, TargetLocation, FollowIssue))
	{
		Movement.Velocity = FVector::ZeroVector;
		Movement.SetRagdollMovementIssue(FollowIssue);
		Movement.PublishRagdollBodyReference(FVector::ZeroVector, FollowIssue);
#if ENABLE_DRAW_DEBUG
		IMGRagdollMode::DrawFollowIssue(Movement, TargetLocation, FollowIssue);
#endif
		return;
	}

	const FRagdollSettings& Settings = State.Settings;
	const uint16 Session = State.Session;
	const uint16 Revision = State.Revision;
	const FVector OldLocation = Movement.UpdatedComponent->GetComponentLocation();

#if ENABLE_DRAW_DEBUG
	if (IMGRagdollMode::DebugDraw.GetValueOnGameThread() > 0 && !Movement.CharacterOwner->bClientUpdating)
	{
		DrawDebugPoint(Movement.GetWorld(), PelvisLocation, 8.0f, FColor::Cyan);
		DrawDebugLine(Movement.GetWorld(), OldLocation, TargetLocation, FColor::Yellow);
	}
#endif

	Movement.SetRagdollMovementIssue(ERagdollIssue::None);
	const float FollowTime = bFirstAcceptedMove ? FMath::Max(DeltaTime, IMGRagdollMode::FirstMoveFollowTime) : DeltaTime;
	const FVector Delta = (TargetLocation - OldLocation).GetClampedToMaxSize(FMath::Max(1.0f, Settings.MaxFollowSpeed) * FollowTime);
	// Free-body heading is an input/recovery fact, not an instruction to rotate the capsule and its waiting mesh.
	FHitResult Hit;
	Movement.MoveUpdatedComponent(Delta, Movement.UpdatedComponent->GetComponentQuat(), false, &Hit);
	if (!Movement.HasValidData() || !Movement.IsActive() || !Movement.IsRegistered()
		|| !Movement.IsRagdollMovementMode() || Movement.GetRagdollSimulationState().Session != Session
		|| Movement.GetRagdollSimulationState().Revision != Revision)
	{
		return;
	}

	// Admission catches up position without advertising that rebase as an unbounded physical velocity.
	Movement.Velocity = (Movement.UpdatedComponent->GetComponentLocation() - OldLocation) / FollowTime;
	if (UIMGCharacterMovementComponent::GetMovementNetDiagnosticsLevel() >= 2)
	{
		UE_LOG(LogIMGMovementNet, Log,
			TEXT("[RagdollFollow] Actor=%s Role=%d Replay=%d Session=%u Pelvis=%s HeightOffset=%.2f Capsule=%s->%s Target=%s BodyVelocity=%s CapsuleVelocity=%s"),
			*GetNameSafe(Movement.CharacterOwner.Get()), static_cast<int32>(Movement.CharacterOwner->GetLocalRole()),
			Movement.CharacterOwner->bClientUpdating, Session, *PelvisLocation.ToCompactString(), Input.CapsuleHeightOffset,
			*OldLocation.ToCompactString(), *Movement.UpdatedComponent->GetComponentLocation().ToCompactString(),
			*TargetLocation.ToCompactString(), *FVector(Input.PelvisVelocity).ToCompactString(),
			*Movement.Velocity.ToCompactString());
	}
	Movement.bJustTeleported = false;
	// Preserve the body-to-capsule offset after speed/plane constraints; never publish an unreachable raw target.
	Movement.PublishRagdollBodyReference(
		PelvisLocation + Movement.UpdatedComponent->GetComponentLocation() - TargetLocation,
		ERagdollIssue::None);
}

bool FIMGCustomMovementMode_Ragdoll::FindRecoveryTransform(
	const UIMGCharacterMovementComponent& Movement,
	FTransform& OutTransform,
	ERagdollIssue& OutIssue,
	const FVector& BodyLocalOffset) const
{
	return FindPlacement(Movement, true, OutTransform, OutIssue, BodyLocalOffset);
}

bool FIMGCustomMovementMode_Ragdoll::FindExitTransform(
	const UIMGCharacterMovementComponent& Movement,
	FTransform& OutTransform,
	ERagdollIssue& OutIssue) const
{
	return FindPlacement(Movement, false, OutTransform, OutIssue, FVector::ZeroVector);
}

bool FIMGCustomMovementMode_Ragdoll::ValidateTransitionTransform(
	const UIMGCharacterMovementComponent& Movement,
	const FTransform& Transform,
	bool bRequireFloor,
	ERagdollIssue& OutIssue,
	const FVector& BodyLocalOffset) const
{
	return ValidatePlacement(Movement, Transform, bRequireFloor, OutIssue, BodyLocalOffset);
}

bool FIMGCustomMovementMode_Ragdoll::GetBodyLocation(
	const UIMGCharacterMovementComponent& Movement,
	FVector& OutLocation,
	ERagdollIssue& OutIssue) const
{
	const FRagdollMovementInput PlacementInput = Movement.GetRagdollMovementInput();
	const uint16 ExpectedSession = Movement.GetRagdollMovementState().Session;
	if (!PlacementInput.IsValid() || PlacementInput.Session != ExpectedSession)
	{
		OutIssue = IMGRagdollMode::ResolveInputIssue(PlacementInput, ExpectedSession);
		return false;
	}

	OutLocation = FRepMovement::RebaseOntoLocalOrigin(PlacementInput.PelvisLocation, &Movement);
	if (FVector::DistSquared(OutLocation, Movement.UpdatedComponent->GetComponentLocation())
		> FMath::Square(Movement.GetRagdollMovementState().Settings.MaxTargetDistance))
	{
		OutIssue = ERagdollIssue::TargetTooFar;
		return false;
	}

	OutIssue = ERagdollIssue::None;
	return true;
}

bool FIMGCustomMovementMode_Ragdoll::ValidatePlacementInput(
	const UIMGCharacterMovementComponent& Movement,
	const FTransform& Transform,
	ERagdollIssue& OutIssue,
	const FVector& BodyLocalOffset) const
{
	OutIssue = ERagdollIssue::Unavailable;
	if (!Movement.HasValidData()
		|| !bOwnsCapsuleCollision
		|| Movement.UpdatedComponent != Movement.CharacterOwner->GetCapsuleComponent())
	{
		return false;
	}

	OutIssue = ERagdollIssue::InvalidTarget;
	const FVector Up = -Movement.GetGravityDirection();
	if (Transform.ContainsNaN()
		|| !Transform.GetRotation().IsNormalized()
		|| !Transform.GetScale3D().Equals(FVector::OneVector)
		|| FVector::DotProduct(Transform.GetUnitAxis(EAxis::Z), Up) < IMGRagdollMode::UpAlignmentCosThreshold)
	{
		return false;
	}

	const FRagdollSettings& Settings = Movement.GetRagdollMovementState().Settings;
	if (!Settings.IsValid() || BodyLocalOffset.ContainsNaN() || BodyLocalOffset.SizeSquared() > FMath::Square(Settings.MaxTargetDistance))
	{
		return false;
	}

	const FVector Origin = Movement.UpdatedComponent->GetComponentLocation();
	const FVector Delta = Transform.GetLocation() - Origin;
	if (!Movement.ConstrainDirectionToPlane(Delta).Equals(Delta, IMGRagdollMode::PlaneConstraintTolerance)
		|| FVector::VectorPlaneProject(Delta, Up).SizeSquared() > FMath::Square(Settings.RecoverySearchRadius + IMGRagdollMode::PlacementRangeMargin)
		|| FMath::Abs(FVector::DotProduct(Delta, Up)) > Settings.RecoveryTraceDistance + IMGRagdollMode::PlacementRangeMargin)
	{
		return false;
	}

	OutIssue = ERagdollIssue::None;
	return true;
}

bool FIMGCustomMovementMode_Ragdoll::ValidatePlacementWithContext(
	const UIMGCharacterMovementComponent& Movement,
	const FRagdollPlacementContext& Context,
	const FTransform& Transform,
	bool bRequireFloor,
	bool bSkipFloorSweep,
	ERagdollIssue& OutIssue,
	const FVector& BodyLocalOffset) const
{
	if (!ValidatePlacementInput(Movement, Transform, OutIssue, BodyLocalOffset))
	{
		return false;
	}
	if (bRequireFloor && !Context.bHasBodyTarget)
	{
		return false;
	}

	UWorld* World = Movement.GetWorld();
	OutIssue = ERagdollIssue::PlacementBlocked;
	if (World->OverlapBlockingTestByChannel(
		Transform.GetLocation(), Transform.GetRotation(), Context.Channel, Context.CapsuleShape, Context.Query, Context.Responses))
	{
		return false;
	}

	if (bRequireFloor && !bSkipFloorSweep)
	{
		FHitResult Floor;
		OutIssue = ERagdollIssue::NoFloor;
		const FVector FloorTraceEnd = Transform.GetLocation()
			- Context.Up * (UCharacterMovementComponent::MAX_FLOOR_DIST + IMGRagdollMode::FloorCheckExtraDistance);
		if (!World->SweepSingleByChannel(
			Floor, Transform.GetLocation(), FloorTraceEnd, Transform.GetRotation(),
			Context.Channel, Context.CapsuleShape, Context.Query, Context.Responses)
			|| Floor.bStartPenetrating)
		{
			return false;
		}

		OutIssue = ERagdollIssue::UnwalkableFloor;
		if (!Movement.IsWalkable(Floor)
			|| !Movement.IsWithinEdgeTolerance(Floor.Location, Floor.ImpactPoint, Context.CapsuleRadius))
		{
			return false;
		}
	}

	OutIssue = ERagdollIssue::PlacementPathBlocked;
	FHitResult Obstruction;
	if (Context.bHasBodyTarget)
	{
		const FVector MatchedBodyLocation = Transform.TransformPosition(BodyLocalOffset);
		if (World->LineTraceSingleByChannel(
				Obstruction, Context.BodyLocation, MatchedBodyLocation, Context.Channel, Context.Query, Context.Responses)
			|| World->LineTraceSingleByChannel(
				Obstruction, MatchedBodyLocation, Transform.GetLocation(), Context.Channel, Context.Query, Context.Responses))
		{
			return false;
		}
	}

	if (!Context.bOriginOverlapping)
	{
		if (World->SweepSingleByChannel(
			Obstruction, Context.Origin, Transform.GetLocation(), Transform.GetRotation(),
			Context.Channel, Context.CapsuleShape, Context.Query, Context.Responses))
		{
			return false;
		}
	}
	else if (!Context.bHasBodyTarget)
	{
		// A penetrating capsule needs a current, reachable body target to escape locally.
		return false;
	}

	OutIssue = ERagdollIssue::None;
	return true;
}

bool FIMGCustomMovementMode_Ragdoll::ValidatePlacement(
	const UIMGCharacterMovementComponent& Movement, const FTransform& Transform,
	bool bRequireFloor, ERagdollIssue& OutIssue, const FVector& BodyLocalOffset) const
{
	if (!ValidatePlacementInput(Movement, Transform, OutIssue, BodyLocalOffset))
	{
		return false;
	}
	FRagdollPlacementContext Context;
	Context.bHasBodyTarget = GetBodyLocation(Movement, Context.BodyLocation, OutIssue);
	if (bRequireFloor && !Context.bHasBodyTarget)
	{
		return false;
	}
	const UCapsuleComponent* Capsule = Movement.CharacterOwner->GetCapsuleComponent();
	Context.Origin = Movement.UpdatedComponent->GetComponentLocation();
	Context.Up = -Movement.GetGravityDirection();
	Context.OriginRotation = Capsule->GetComponentQuat();
	Context.CapsuleRadius = Capsule->GetScaledCapsuleRadius();
	Context.CapsuleShape = FCollisionShape::MakeCapsule(Context.CapsuleRadius, Capsule->GetScaledCapsuleHalfHeight());
	Context.Channel = Capsule->GetCollisionObjectType();
	Context.Query = FCollisionQueryParams(SCENE_QUERY_STAT(IMGRagdollPlacement), false, Movement.CharacterOwner.Get());
	Movement.InitCollisionParams(Context.Query, Context.Responses);
	Context.Responses = FCollisionResponseParams(SavedResponses);
	Context.bOriginOverlapping = Movement.GetWorld()->OverlapBlockingTestByChannel(
		Context.Origin, Context.OriginRotation, Context.Channel, Context.CapsuleShape, Context.Query, Context.Responses);
	return ValidatePlacementWithContext(
		Movement, Context, Transform, bRequireFloor, /*bSkipFloorSweep=*/false, OutIssue, BodyLocalOffset);
}

bool FIMGCustomMovementMode_Ragdoll::FindPlacement(
	const UIMGCharacterMovementComponent& Movement,
	bool bRequireFloor,
	FTransform& OutTransform,
	ERagdollIssue& OutIssue,
	const FVector& BodyLocalOffset) const
{
	OutTransform = FTransform::Identity;
	OutIssue = ERagdollIssue::Unavailable;
	if (!Movement.HasValidData()
		|| !bOwnsCapsuleCollision
		|| Movement.UpdatedComponent != Movement.CharacterOwner->GetCapsuleComponent())
	{
		return false;
	}

	const FRagdollSettings& Settings = Movement.GetRagdollMovementState().Settings;
	if (!Settings.IsValid())
	{
		return false;
	}

	OutIssue = ERagdollIssue::InvalidTarget;
	if (BodyLocalOffset.ContainsNaN() || BodyLocalOffset.SizeSquared() > FMath::Square(Settings.MaxTargetDistance))
	{
		return false;
	}

	FRagdollPlacementContext Context;
	Context.bHasBodyTarget = GetBodyLocation(Movement, Context.BodyLocation, OutIssue);
	if (bRequireFloor && !Context.bHasBodyTarget)
	{
#if ENABLE_DRAW_DEBUG
		IMGRagdollMode::DrawPlacement(Movement, Movement.UpdatedComponent->GetComponentTransform(), OutIssue, BodyLocalOffset);
#endif
		return false;
	}

	const UCapsuleComponent* Capsule = Movement.CharacterOwner->GetCapsuleComponent();
	Context.Origin = Movement.UpdatedComponent->GetComponentLocation();
	Context.Up = -Movement.GetGravityDirection();
	Context.OriginRotation = Capsule->GetComponentQuat();
	Context.CapsuleRadius = Capsule->GetScaledCapsuleRadius();
	Context.CapsuleShape = FCollisionShape::MakeCapsule(Context.CapsuleRadius, Capsule->GetScaledCapsuleHalfHeight());
	Context.Channel = Capsule->GetCollisionObjectType();
	Context.Query = FCollisionQueryParams(SCENE_QUERY_STAT(IMGRagdollRecovery), false, Movement.CharacterOwner.Get());
	Movement.InitCollisionParams(Context.Query, Context.Responses);
	Context.Responses = FCollisionResponseParams(SavedResponses);
	// Evaluate origin penetration once instead of repeating it for every ring candidate.
	Context.bOriginOverlapping = Movement.GetWorld()->OverlapBlockingTestByChannel(
		Context.Origin, Context.OriginRotation, Context.Channel, Context.CapsuleShape, Context.Query, Context.Responses);

	FQuat Rotation = Movement.UpdatedComponent->GetComponentQuat();
	const FRagdollMovementInput PlacementInput = Movement.GetRagdollMovementInput();
	if (PlacementInput.IsValid() && PlacementInput.Session == Movement.GetRagdollMovementState().Session)
	{
		const FVector BodyForward = FVector::VectorPlaneProject(
			FRotator(0.f, FRotator::DecompressAxisFromShort(PlacementInput.FacingYaw), 0.f).Vector(), Context.Up).GetSafeNormal();
		if (!BodyForward.IsNearlyZero())
		{
			Rotation = FRotationMatrix::MakeFromXZ(BodyForward, Context.Up).ToQuat();
		}
	}
	const FVector Forward = FVector::VectorPlaneProject(Rotation.GetForwardVector(), Context.Up).GetSafeNormal();
	const FVector Right = FVector::CrossProduct(Context.Up, Forward);

	const int32 CandidateCount = Settings.RecoverySearchRadius > 0.0f
		? 1 + Settings.RecoverySearchRings * Settings.RecoverySearchSamples
		: 1;

	ERagdollIssue BestFailureIssue = ERagdollIssue::None;
	int32 BestFailurePriority = -1;

	for (int32 Index = 0; Index < CandidateCount; ++Index)
	{
		FVector Position = IMGRagdollMode::ComputeSearchCandidateOrigin(Context.Origin, Forward, Right, Settings, Index);
		ERagdollIssue CandidateIssue = ERagdollIssue::None;

		FVector GroundedPosition = Position;
		if (Context.bHasBodyTarget)
		{
			GroundedPosition += Context.Up * FMath::Max(0.0, FVector::DotProduct(Context.BodyLocation - Position, Context.Up));
		}
		const bool bFoundFloor = ResolveWalkableFloorPosition(
			Movement, Rotation, Context.Query, Context.Responses, GroundedPosition, CandidateIssue);
		if (bFoundFloor)
		{
			Position = GroundedPosition;
		}
		const bool bCandidateReady = !bRequireFloor || bFoundFloor;

		const FTransform Candidate(Rotation, Position);
		const bool bValid = bCandidateReady
			&& ValidatePlacementWithContext(
				Movement, Context, Candidate, bRequireFloor, /*bSkipFloorSweep=*/bFoundFloor, CandidateIssue, BodyLocalOffset);
#if ENABLE_DRAW_DEBUG
		IMGRagdollMode::DrawPlacement(Movement, Candidate, CandidateIssue, BodyLocalOffset);
#endif
		if (bValid)
		{
			OutTransform = Candidate;
			OutIssue = ERagdollIssue::None;
			return true;
		}

		const int32 Priority = IMGRagdollMode::GetPlacementIssuePriority(CandidateIssue);
		if (Priority > BestFailurePriority)
		{
			BestFailurePriority = Priority;
			BestFailureIssue = CandidateIssue;
		}
	}

	OutIssue = BestFailureIssue != ERagdollIssue::None
		? BestFailureIssue
		: (bRequireFloor ? ERagdollIssue::NoFloor : ERagdollIssue::PlacementBlocked);
	return false;
}

void FIMGCustomMovementMode_Ragdoll::ApplyRecoveryTransform(
	UIMGCharacterMovementComponent& Movement,
	const FTransform& Transform)
{
	if (!Movement.HasValidData()
		|| (!Movement.IsRagdollMovementMode() && !Movement.IsWalking() && !Movement.IsFalling())
		|| Transform.ContainsNaN())
	{
		return;
	}

	const uint16 Revision = Movement.GetRagdollMovementState().Revision;
	const EMovementMode PreviousMode = Movement.MovementMode;
	FHitResult Hit;
	Movement.MoveUpdatedComponent(
		Transform.GetLocation() - Movement.UpdatedComponent->GetComponentLocation(),
		Transform.GetRotation(),
		false,
		&Hit,
		ETeleportType::TeleportPhysics);
	if (!Movement.HasValidData()
		|| Movement.MovementMode != PreviousMode
		|| Movement.GetRagdollMovementState().Revision != Revision)
	{
		return;
	}

	Movement.bJustTeleported = true;
	if (Movement.IsRagdollRecovering() || Movement.GetRagdollMovementState().EndReason == ERagdollEndReason::Recovered)
	{
		Movement.Velocity = FVector::ZeroVector;
	}

	Movement.SetMovementMode(MOVE_Falling);
	if (!Movement.HasValidData() || Movement.MovementMode != MOVE_Falling)
	{
		return;
	}

	Movement.FindFloor(Movement.UpdatedComponent->GetComponentLocation(), Movement.CurrentFloor, false);
	if (Movement.CurrentFloor.IsWalkableFloor())
	{
		Movement.SetMovementMode(MOVE_Walking);
		if (Movement.HasValidData() && Movement.MovementMode == MOVE_Walking)
		{
			Movement.SetBaseFromFloor(Movement.CurrentFloor);
		}
	}

	Movement.bForceNextFloorCheck = true;
	Movement.ForceReplicationUpdate();
}
