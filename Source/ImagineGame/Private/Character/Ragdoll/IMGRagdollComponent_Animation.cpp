#include "Character/Ragdoll/IMGRagdollComponent.h"

#include "Character/IMGCharacterMovementComponent.h"
#include "CollisionQueryParams.h"
#include "Components/SkeletalMeshComponent.h"
#include "Engine/World.h"
#include "PhysicsEngine/BodyInstance.h"

namespace RagdollAnimation
{
	constexpr float MaxTraceRadius = 100.f;
	constexpr float MinPredictionTime = 0.01f;
	constexpr float MaxPredictionTime = 3.f;
	constexpr float MinPredictionFrequency = 1.f;
	constexpr float MaxPredictionFrequency = 30.f;
	constexpr double MinCOMSampleInterval = 0.000001;

	bool SampleCenterOfMass(const USkeletalMeshComponent& Mesh, FVector& OutCenter)
	{
		OutCenter = FVector::ZeroVector;
		double TotalMass = 0.0;
		for (const FBodyInstance* Body : Mesh.Bodies)
		{
			if (!Body || !Body->IsValidBodyInstance())
			{
				continue;
			}
			// Match GetSkeletalCenterOfMass weighting, with guards for empty/invalid physics resources.
			const double Mass = Body->MassScale * Body->GetBodyMass();
			const FVector Center = Body->GetCOMPosition();
			if (!FMath::IsFinite(Mass) || Mass < 0.0 || Center.ContainsNaN())
			{
				return false;
			}
			if (Mass == 0.0)
			{
				continue;
			}
			TotalMass += Mass;
			if (!FMath::IsFinite(TotalMass))
			{
				return false;
			}
			OutCenter += (Center - OutCenter) * (Mass / TotalMass);
		}
		return TotalMass > 0.0 && !OutCenter.ContainsNaN();
	}

	bool IsPredictionValid(const FRagdollPresentationSettings& Settings)
	{
		return FMath::IsFinite(Settings.TraceRadius) && Settings.TraceRadius >= 0.f && Settings.TraceRadius <= MaxTraceRadius
			&& FMath::IsFinite(Settings.PredictionTime) && Settings.PredictionTime >= MinPredictionTime && Settings.PredictionTime <= MaxPredictionTime
			&& FMath::IsFinite(Settings.PredictionFrequency) && Settings.PredictionFrequency >= MinPredictionFrequency && Settings.PredictionFrequency <= MaxPredictionFrequency
			&& Settings.TraceChannel < ECC_MAX;
	}

	void PredictImpact(const UWorld& World, const AActor* Owner, const FRagdollPresentationSettings& Settings,
		const FTransform& Origin, const FVector& Velocity, const FVector& Gravity, FRagdollAnimationProperties& Properties)
	{
		FCollisionQueryParams QueryParams(SCENE_QUERY_STAT(RagdollAnimationPrediction), false, Owner);
		const FCollisionShape Shape = FCollisionShape::MakeSphere(Settings.TraceRadius);
		const float StepTime = 1.f / Settings.PredictionFrequency;
		const int32 StepCount = FMath::CeilToInt(Settings.PredictionTime * Settings.PredictionFrequency);
		const FVector Start = Origin.GetLocation();
		FVector Previous = Start;
		FVector Destination = Start;
		for (int32 Step = 1; Step <= StepCount; ++Step)
		{
			const float Time = FMath::Min(Step * StepTime, Settings.PredictionTime);
			Destination = Start + Velocity * Time + Gravity * (0.5f * Time * Time);
			if (Destination.ContainsNaN())
			{
				return;
			}
			FHitResult Hit;
			const bool bHit = World.SweepSingleByChannel(Hit, Previous, Destination, FQuat::Identity,
				Settings.TraceChannel, Shape, QueryParams);
			// Match GASP's LastTraceDestination time/direction, including the end of the first blocked step.
			Properties.TimeToImpact = Time;
			Properties.bHasPredictedImpact = bHit;
			if (bHit)
			{
				break;
			}
			Previous = Destination;
		}

		const FVector Direction = Origin.InverseTransformVectorNoScale(Destination - Start);
		if (Direction.ContainsNaN())
		{
			return;
		}
		if (!Direction.IsNearlyZero())
		{
			const FRotator Angles = Direction.Rotation();
			Properties.ImpactDirection = FVector2D(Angles.Yaw, Angles.Pitch);
		}
		Properties.bHasPredictionData = true;
	}
}

bool UIMGRagdollComponent::SetRagdollAnimationInput(int32 ExpectedSession, float RollAmount, ERagdollInjuryState InjuryState)
{
	if (bTearingDown || !IsRegistered() || !IsActive() || IsBeingDestroyed()
		|| ExpectedSession == 0 || ExpectedSession != ActiveState.Session
		|| ActiveState.Phase != ERagdollPhase::Simulating || ActiveState.bExternalTransition
		|| !FMath::IsFinite(RollAmount) || InjuryState > ERagdollInjuryState::Groin)
	{
		return false;
	}
	AnimationInput.Session = ExpectedSession;
	AnimationInput.RollAmount = FMath::Clamp(RollAmount, 0.f, 1.f);
	AnimationInput.InjuryState = InjuryState;
	if (RagdollProperties.Session == ExpectedSession)
	{
		RagdollProperties.RollAmount = AnimationInput.RollAmount;
		RagdollProperties.InjuryState = InjuryState;
	}
	return true;
}

void UIMGRagdollComponent::ResetRagdollAnimationProperties()
{
	FRagdollAnimationProperties Properties;
	if (!bTearingDown && IsRegistered() && IsActive() && !IsBeingDestroyed()
		&& ActiveState.Phase != ERagdollPhase::Inactive && !ActiveState.bExternalTransition)
	{
		Properties.Session = ActiveState.Session;
		Properties.Phase = ActiveState.Phase;
	}
	if (Properties.Phase != ERagdollPhase::Simulating || AnimationInput.Session != Properties.Session)
	{
		AnimationInput = FAnimationInputState();
	}
	Properties.RollAmount = AnimationInput.RollAmount;
	Properties.InjuryState = AnimationInput.InjuryState;
	RagdollProperties = Properties;
}

void UIMGRagdollComponent::UpdateRagdollCenterOfMass(
	const USkeletalMeshComponent& Mesh, double SampleTime, FRagdollAnimationProperties& Properties)
{
	FVector Center;
	const UWorld* World = GetWorld();
	if (!World || !RagdollAnimation::SampleCenterOfMass(Mesh, Center))
	{
		BodySessionState.AnimationCOMSampleTime = -1.0;
		return;
	}
	// Physical history must remain origin-independent even when multiplayer rebasing is disabled.
	const FVector ZeroOriginCenter = Center + FVector(World->OriginLocation);
	if (ZeroOriginCenter.ContainsNaN())
	{
		BodySessionState.AnimationCOMSampleTime = -1.0;
		return;
	}
	Properties.CenterOfMass = Center;
	Properties.bHasCenterOfMass = true;
	const double Interval = SampleTime - BodySessionState.AnimationCOMSampleTime;
	if (BodySessionState.AnimationCOMSampleTime >= 0.0
		&& BodySessionState.AnimationCOMSampleFrame != MAX_uint64
		&& BodySessionState.AnimationCOMSampleFrame + 1 == GFrameCounter
		&& FMath::IsFinite(Interval) && Interval > RagdollAnimation::MinCOMSampleInterval)
	{
		const FVector Velocity = (ZeroOriginCenter - BodySessionState.AnimationCOMLocation) / Interval;
		if (!Velocity.ContainsNaN())
		{
			Properties.CenterOfMassVelocity = Velocity;
			Properties.bHasCenterOfMassVelocity = true;
		}
	}
	BodySessionState.AnimationCOMLocation = ZeroOriginCenter;
	BodySessionState.AnimationCOMSampleTime = SampleTime;
	BodySessionState.AnimationCOMSampleFrame = GFrameCounter;
}

void UIMGRagdollComponent::UpdateRagdollAnimationProperties(float DeltaTime)
{
	ResetRagdollAnimationProperties();
	FRagdollAnimationProperties Properties = RagdollProperties;

	// Authority AI may select from local physical facts even on a headless server.
	const UWorld* World = GetWorld();
	const double SampleTime = World ? World->GetTimeSeconds() : -1.0;
	if (!FMath::IsFinite(DeltaTime) || DeltaTime <= 0.f || !FMath::IsFinite(SampleTime) || SampleTime < 0.0
		|| !IsRagdollBodyActive(Properties.Session))
	{
		BodySessionState.AnimationCOMSampleTime = -1.0;
		return;
	}
	const USkeletalMeshComponent* Mesh = GetExecutionMesh();
	if (!IsValid(Mesh))
	{
		BodySessionState.AnimationCOMSampleTime = -1.0;
		return;
	}
	Properties.SampleTime = SampleTime;
	UpdateRagdollCenterOfMass(*Mesh, SampleTime, Properties);
	const FBodyInstance* Body = Mesh && !PresentationSettings.VelocityBone.IsNone()
		&& Mesh->GetBoneIndex(PresentationSettings.VelocityBone) != INDEX_NONE
		? Mesh->GetBodyInstance(PresentationSettings.VelocityBone) : nullptr;
	if (Body && Body->IsValidBodyInstance() && Body->IsInstanceSimulatingPhysics())
	{
		const FVector Velocity = Body->GetUnrealWorldVelocity();
		const double Speed = Velocity.Size();
		if (!Velocity.ContainsNaN() && FMath::IsFinite(Speed) && Speed <= MAX_flt)
		{
			Properties.BoneVelocity = Velocity;
			Properties.Speed = static_cast<float>(Speed);
			Properties.bHasBodyData = true;
		}
	}

	if (GetNetMode() != NM_DedicatedServer && Properties.bHasBodyData && RagdollAnimation::IsPredictionValid(PresentationSettings))
	{
		const FName OriginName = !PresentationSettings.TraceOriginSocket.IsNone()
			&& Mesh->DoesSocketExist(PresentationSettings.TraceOriginSocket)
			? PresentationSettings.TraceOriginSocket : PresentationSettings.VelocityBone;
		const FTransform Origin = Mesh->GetSocketTransform(OriginName, RTS_World);
		// The path only needs its final destination; avoid allocating the engine helper's per-step path array.
		const double GravityMagnitude = FMath::Abs(static_cast<double>(World->GetGravityZ()))
			* (Movement.IsValid() ? static_cast<double>(FMath::Max(0.f, Movement->GravityScale)) : 1.0);
		const FVector Gravity = Movement.IsValid()
			? Movement->GetGravityDirection() * GravityMagnitude
			: FVector(0.0, 0.0, World->GetGravityZ());
		if (!Origin.ContainsNaN() && Origin.GetRotation().IsNormalized() && !Gravity.ContainsNaN())
		{
			RagdollAnimation::PredictImpact(*World, GetOwner(), PresentationSettings, Origin, Properties.BoneVelocity, Gravity, Properties);
		}
	}
	if (!Properties.bHasPredictionData)
	{
		Properties.TimeToImpact = 0.f;
		Properties.ImpactDirection = FVector2D::ZeroVector;
		Properties.bHasPredictedImpact = false;
	}
	RagdollProperties = Properties;
}

void UIMGRagdollComponent::RefreshRagdollPresentation(float DeltaTime)
{
	if (DeltaTime <= 0.f)
	{
		BodySessionState.AnimationCOMSampleTime = -1.0;
		const FRagdollAnimationProperties Previous = RagdollProperties;
		// Lifecycle invalidation clears physics facts before notifying Blueprint.
		ResetRagdollAnimationProperties();
		if (Previous.Session == RagdollProperties.Session && Previous.Phase == RagdollProperties.Phase
			&& !Previous.bHasBodyData && !Previous.bHasPredictionData
			&& !Previous.bHasCenterOfMass && !Previous.bHasCenterOfMassVelocity
			&& Previous.RollAmount == RagdollProperties.RollAmount && Previous.InjuryState == RagdollProperties.InjuryState)
		{
			return;
		}
	}
	else if (ActiveState.Phase == ERagdollPhase::Inactive && RagdollProperties.Session == 0)
	{
		return;
	}
	if (bUpdatingRagdollPresentation)
	{
		return;
	}
	TGuardValue<bool> UpdatingGuard(bUpdatingRagdollPresentation, true);
	if (DeltaTime > 0.f)
	{
		UpdateRagdollAnimationProperties(DeltaTime);
	}
	K2_UpdateRagdollPostPhysics(DeltaTime);
}
