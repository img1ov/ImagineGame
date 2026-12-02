#include "Camera/IMGCameraCollision.h"

#include "Camera/IMGCameraDamping.h"
#include "CollisionQueryParams.h"
#include "CollisionShape.h"
#include "Components/PrimitiveComponent.h"
#include "Engine/OverlapResult.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(IMGCameraCollision)

namespace
{
	float Clean(float Value, float Default, float Min, float Max)
	{
		return FMath::Clamp(FMath::IsFinite(Value) ? Value : Default, Min, Max);
	}

	bool HasTag(const UPrimitiveComponent* Component, const AActor* Actor, FName Tag)
	{
		return !Tag.IsNone() && ((IsValid(Component) && Component->ComponentHasTag(Tag))
			|| (IsValid(Actor) && Actor->ActorHasTag(Tag)));
	}

	class FCameraQuery
	{
	public:
		FCameraQuery(const UWorld& InWorld, const FIMGCameraCollisionInput& InInput,
			const FIMGCameraCollisionSettings& InSettings, FIMGCameraCollisionResult& InResult)
			: World(InWorld), Input(InInput), Settings(InSettings), Result(InResult) {}

		void SetStage(EIMGCameraCollisionStage InStage) { Stage = InStage; }

		void Capture(const FVector& Start, const FVector& End, const FQuat& Rotation,
			const FCollisionShape& Shape, bool bBlocked, bool bSweep = false, const FHitResult* Hit = nullptr, bool bIgnored = false)
		{
#if ENABLE_DRAW_DEBUG
			if (!Input.bCollectDebug)
			{
				return;
			}
			if (Result.DebugQueries.Num() >= FMath::Clamp(Input.MaxDebugQueries, 1, 256))
			{
				Result.bDebugTruncated = true;
				return;
			}
			FIMGCameraCollisionDebugQuery& Record = Result.DebugQueries.AddDefaulted_GetRef();
			Record.Start = Start; Record.End = End; Record.Rotation = Rotation;
			Record.Stage = Stage; Record.bBlocked = bBlocked; Record.bSweep = bSweep; Record.bIgnored = bIgnored;
			if (Shape.IsBox())
			{
				Record.Shape = EIMGCameraCollisionDebugShape::Box;
				Record.Extent = Shape.GetBox();
			}
			else if (Shape.IsCapsule())
			{
				Record.Shape = EIMGCameraCollisionDebugShape::Capsule;
				Record.Radius = Shape.GetCapsuleRadius(); Record.HalfHeight = Shape.GetCapsuleHalfHeight();
			}
			else { Record.Radius = Shape.GetSphereRadius(); }
			if (Hit && !Hit->ImpactPoint.ContainsNaN() && !Hit->ImpactNormal.ContainsNaN())
			{
				Record.HitLocation = Hit->ImpactPoint; Record.HitNormal = Hit->ImpactNormal;
			}
#endif
		}

		bool Sweep(const FVector& Start, const FVector& End, float Radius, bool bOcclusion, FHitResult& Hit)
		{
			FCollisionQueryParams Params = GetParams(bOcclusion);
			const FCollisionResponseParams Responses = MakeResponses(bOcclusion);
			for (int32 Retry = 0; Retry <= Settings.MaxIgnoredHitRetries; ++Retry)
			{
				++Result.QueryCount;
				const FCollisionShape Shape = FCollisionShape::MakeSphere(Radius);
				const bool bHit = World.SweepSingleByChannel(Hit, Start, End, FQuat::Identity, Settings.TraceChannel, Shape, Params, Responses);
				const bool bIgnore = bHit && ShouldIgnore(Hit.GetComponent(), Hit.GetActor(), bOcclusion);
				Capture(Start, End, FQuat::Identity, Shape, bHit, true, bHit ? &Hit : nullptr, bIgnore);
				if (!bHit)
				{
					return false;
				}
				if (Retry < Settings.MaxIgnoredHitRetries && bIgnore)
				{
					++Result.IgnoredHitCount;
					if (Hit.GetComponent())
					{
						Params.AddIgnoredComponent(Hit.GetComponent());
					}
					else if (Hit.GetActor()) { Params.AddIgnoredActor(Hit.GetActor()); }
					else { break; }
					continue;
				}
				Record(Hit.GetComponent());
				if (!FMath::IsFinite(Hit.Time) || Hit.Location.ContainsNaN())
				{
					Hit.Time = 0.f;
					Hit.Location = Start;
					Hit.bStartPenetrating = true;
				}
				Result.bInitialPenetration |= Hit.bStartPenetrating;
				return true;
			}
			// Exhausting the rejection budget must never turn an unknown blocker into clear space.
			return true;
		}

		bool Overlap(const FVector& Position, const FQuat& Rotation, const FCollisionShape& Shape,
			bool bOcclusion, TArray<FOverlapResult>* OutBlocked = nullptr, bool bIncludePushBeyond = false)
		{
			Overlaps.Reset();
			++Result.QueryCount;
			World.OverlapMultiByChannel(Overlaps, Position, Rotation, Settings.TraceChannel, Shape,
				GetParams(bOcclusion, bIncludePushBeyond), MakeResponses(bOcclusion));
			bool bBlocked = false;
			for (const FOverlapResult& Overlap : Overlaps)
			{
				if (!Overlap.bBlockingHit)
				{
					continue;
				}
				if (ShouldIgnore(Overlap.GetComponent(), Overlap.GetActor(), bOcclusion))
				{
					++Result.IgnoredHitCount;
					continue;
				}
				bBlocked = true;
				Record(Overlap.GetComponent());
				if (OutBlocked)
				{
					OutBlocked->Add(Overlap);
				}
			}
			Capture(Position, Position, Rotation, Shape, bBlocked);
			return bBlocked;
		}

		bool IsSphereClear(const FVector& Position, float Radius, bool bIncludePushBeyond = false)
		{
			return !Overlap(Position, FQuat::Identity, FCollisionShape::MakeSphere(Radius), false, nullptr, bIncludePushBeyond);
		}

		bool Recover(FVector& Position, float Radius, bool bIncludePushBeyond = false)
		{
			const FVector Original = Position;
			const FCollisionShape Shape = FCollisionShape::MakeSphere(Radius);
			TArray<FOverlapResult> Blocked;
			for (int32 Iteration = 0; Iteration < Settings.PenetrationRecoveryIterations; ++Iteration)
			{
				Blocked.Reset();
				if (!Overlap(Position, FQuat::Identity, Shape, false, &Blocked, bIncludePushBeyond))
				{
					return true;
				}
				Result.bInitialPenetration = true;
				FVector Adjustment = FVector::ZeroVector;
				double Depth = 0.0;
				int32 NumMTDs = 0;
				for (const FOverlapResult& Overlap : Blocked)
				{
					UPrimitiveComponent* Component = Overlap.GetComponent();
					if (!IsValid(Component))
					{
						continue;
					}
					++Result.QueryCount;
					FMTDResult MTD;
					if (Component->ComputePenetration(MTD, Shape, Position, FQuat::Identity)
						&& !MTD.Direction.ContainsNaN() && FMath::IsFinite(MTD.Distance) && MTD.Distance > Depth)
					{
						Depth = MTD.Distance;
						Adjustment = MTD.Direction.GetSafeNormal() * (Depth + Settings.Clearance);
					}
					if (++NumMTDs >= Settings.MaxPenetrationComponentTests)
					{
						break;
					}
				}
				if (Adjustment.IsNearlyZero() || (Position + Adjustment - Original).Size() > Settings.MaxPenetrationRecoveryDistance)
				{
					Position = Original;
					return false;
				}
				Position += Adjustment;
			}
			if (IsSphereClear(Position, Radius, bIncludePushBeyond))
			{
				return true;
			}
			Position = Original;
			return false;
		}

		FVector Constrain(const FVector& Start, const FVector& End, float Radius, bool bOcclusion)
		{
			if (Start.Equals(End, UE_SMALL_NUMBER))
			{
				return Start;
			}
			FHitResult Hit;
			if (!Sweep(Start, End, Radius, bOcclusion, Hit))
			{
				return End;
			}
			if (Hit.bStartPenetrating)
			{
				return Start;
			}
			const double Length = FVector::Distance(Start, End);
			const double Distance = FMath::Max(0.0, double(Hit.Time) * Length - Settings.Clearance);
			return Start + (End - Start).GetSafeNormal() * Distance;
		}

		bool SegmentOverlaps(const FVector& Start, const FVector& End, float Radius, bool bOcclusion)
		{
			const FVector Delta = End - Start;
			const float HalfSegment = float(Delta.Size() * 0.5);
			const FQuat Rotation = Delta.IsNearlyZero() ? FQuat::Identity
				: FQuat::FindBetweenNormals(FVector::UpVector, Delta.GetSafeNormal());
			return Overlap((Start + End) * 0.5, Rotation,
				FCollisionShape::MakeCapsule(Radius, HalfSegment + Radius), bOcclusion);
		}

	private:
		const FCollisionQueryParams& GetParams(bool bOcclusion, bool bIncludePushBeyond = false)
		{
			TOptional<FCollisionQueryParams>& Cached = bOcclusion ? OcclusionParams
				: (bIncludePushBeyond ? FinalParams : ClippingParams);
			if (!Cached.IsSet())
			{
				Cached.Emplace(MakeParams(bOcclusion, bIncludePushBeyond));
			}
			return Cached.GetValue();
		}

		FCollisionQueryParams MakeParams(bool bOcclusion, bool bIncludePushBeyond = false) const
		{
			FCollisionQueryParams Params(SCENE_QUERY_STAT(IMGCameraCollision), Settings.bTraceComplex);
			for (const auto& Actor : Input.IgnoredActors)
			{
				if (Actor.IsValid() && !(bIncludePushBeyond && Settings.MaxPushBeyondDistance > 0.f
					&& Input.PushBeyondActors.Contains(Actor))) { Params.AddIgnoredActor(Actor.Get()); }
			}
			if (!bIncludePushBeyond && Settings.MaxPushBeyondDistance > 0.f)
			{
				int32 NumActors = 0;
				for (const auto& Actor : Input.PushBeyondActors)
				{
					if (!Actor.IsValid())
					{
						continue;
					}
					if (++NumActors > Settings.MaxPushBeyondActors)
					{
						break;
					}
					Params.AddIgnoredActor(Actor.Get());
				}
			}
			if (bOcclusion)
			{
				for (const auto& Component : Input.IgnoredOcclusionComponents)
				{
					if (Component.IsValid())
					{
						Params.AddIgnoredComponent(Component.Get());
					}
				}
			}
			return Params;
		}

		FCollisionResponseParams MakeResponses(bool bOcclusion) const
		{
			FCollisionResponseParams Responses;
			if (bOcclusion && Settings.bIgnorePawnsForOcclusion)
			{
				Responses.CollisionResponse.SetResponse(ECC_Pawn, ECR_Ignore);
			}
			return Responses;
		}

		bool ShouldIgnore(const UPrimitiveComponent* Component, const AActor* Actor, bool bOcclusion) const
		{
			if (HasTag(Component, Actor, Settings.IgnoreCollisionTag))
			{
				return true;
			}
			if (!bOcclusion)
			{
				return false;
			}
			if (HasTag(Component, Actor, Settings.IgnoreOcclusionTag))
			{
				return true;
			}
			return false;
		}

		void Record(const UPrimitiveComponent* Component)
		{
			if (IsValid(Component) && Result.HitComponents.Num() < 16)
			{
				Result.HitComponents.AddUnique(Component);
			}
		}

		const UWorld& World;
		const FIMGCameraCollisionInput& Input;
		const FIMGCameraCollisionSettings& Settings;
		FIMGCameraCollisionResult& Result;
		TOptional<FCollisionQueryParams> OcclusionParams;
		TOptional<FCollisionQueryParams> ClippingParams;
		TOptional<FCollisionQueryParams> FinalParams;
		TArray<FOverlapResult> Overlaps;
		EIMGCameraCollisionStage Stage = EIMGCameraCollisionStage::Origin;
	};

	void ConstrainedSpring(double Target, float Strength, float Damping, float DeltaTime, bool bSnap,
		double& Value, double& Velocity)
	{
		if (bSnap || Target < Value)
		{
			Value = Target;
			Velocity = 0.0;
		}
		else
		{
			IMGCameraDamping::AdvanceSpring(Target, Strength, Damping, DeltaTime, Value, Velocity);
			if (Value > Target)
			{
				Value = Target;
				Velocity = 0.0;
			}
		}
	}
}

FIMGCameraCollisionSettings FIMGCameraCollisionSettings::Sanitized() const
{
	FIMGCameraCollisionSettings S = *this;
	const FIMGCameraCollisionSettings D;
	if (int32(S.TraceChannel) < 0 || int32(S.TraceChannel) >= ECC_MAX)
	{
		S.TraceChannel = ECC_Camera;
	}
#define IMG_CAMERA_CLAMP(Field, Min, Max) S.Field = Clean(S.Field, D.Field, Min, Max)
	IMG_CAMERA_CLAMP(ProbeRadius, 1.f, 1000.f);
	IMG_CAMERA_CLAMP(TargetRadiusMargin, 0.f, 1000.f);
	IMG_CAMERA_CLAMP(Clearance, 0.01f, 100.f);
	IMG_CAMERA_CLAMP(ConsecutiveTestRadiusReduction, 0.01f, 1.f);
	IMG_CAMERA_CLAMP(RadiusRecoverySpring, 0.f, 10000.f);
	IMG_CAMERA_CLAMP(RadiusRecoveryDamping, 0.f, 10.f);
	IMG_CAMERA_CLAMP(RootToPivotBlend, 0.f, 1.f);
	IMG_CAMERA_CLAMP(RootRecoverySpring, 0.f, 10000.f);
	IMG_CAMERA_CLAMP(RootRecoveryDamping, 0.f, 10.f);
	IMG_CAMERA_CLAMP(MaxPenetrationRecoveryDistance, 0.f, 1000.f);
	IMG_CAMERA_CLAMP(DistanceRecoverySpring, 0.f, 10000.f);
	IMG_CAMERA_CLAMP(DistanceRecoveryDamping, 0.f, 10.f);
	IMG_CAMERA_CLAMP(OcclusionPushInBlendTime, 0.f, 2.f);
	IMG_CAMERA_CLAMP(DistanceRecoveryTolerance, 0.f, 100.f);
	IMG_CAMERA_CLAMP(StationaryRootSpeed, 0.f, 10000.f);
	IMG_CAMERA_CLAMP(StationaryCameraSpeed, 0.f, 10000.f);
	IMG_CAMERA_CLAMP(MaxReorientationSweepAngle, 0.f, 90.f);
	IMG_CAMERA_CLAMP(MaxTravelSweepAngle, 0.f, 120.f);
	IMG_CAMERA_CLAMP(MinCameraSpeedForTravelSweep, 0.f, 10000.f);
	IMG_CAMERA_CLAMP(MinReorientationSpeedToMaintainDirection, 0.f, 10000.f);
	IMG_CAMERA_CLAMP(ReorientationSpring, 0.f, 10000.f);
	IMG_CAMERA_CLAMP(ReorientationDamping, 0.f, 10.f);
	IMG_CAMERA_CLAMP(LookInputAngleThreshold, 0.f, 180.f);
	IMG_CAMERA_CLAMP(CameraBodyRadius, 0.5f, S.ProbeRadius);
	IMG_CAMERA_CLAMP(ClippingDetectionLength, 0.f, 1000.f);
	IMG_CAMERA_CLAMP(PullBackReleaseSpring, 0.f, 10000.f);
	IMG_CAMERA_CLAMP(PullBackGrowthFraction, 0.f, 1.f);
	IMG_CAMERA_CLAMP(PullBackDamping, 0.f, 10.f);
	IMG_CAMERA_CLAMP(MaxPushBeyondDistance, 0.f, 10000.f);
	IMG_CAMERA_CLAMP(PushBeyondDistanceScale, 1.f, 2.f);
	IMG_CAMERA_CLAMP(PushBeyondClearance, 0.f, 100.f);
	IMG_CAMERA_CLAMP(PushBeyondReleaseSpring, 0.f, 10000.f);
	IMG_CAMERA_CLAMP(PushBeyondDamping, 0.f, 10.f);
	IMG_CAMERA_CLAMP(MinNearClip, 0.1f, 1000.f);
	IMG_CAMERA_CLAMP(MaxNearClip, S.MinNearClip, 1000.f);
#undef IMG_CAMERA_CLAMP
	S.MaxIgnoredHitRetries = FMath::Clamp(S.MaxIgnoredHitRetries, 1, 32);
	S.PenetrationRecoveryIterations = FMath::Clamp(S.PenetrationRecoveryIterations, 1, 16);
	S.MaxPenetrationComponentTests = FMath::Clamp(S.MaxPenetrationComponentTests, 1, 64);
	S.SweepTests = FMath::Clamp(S.SweepTests, 2, 16);
	S.PathTests = FMath::Clamp(S.PathTests, 2, 16);
	S.ClippingSearchSteps = FMath::Clamp(S.ClippingSearchSteps, 1, 16);
	S.MaxPushBeyondActors = FMath::Clamp(S.MaxPushBeyondActors, 1, 16);
	S.MaxPushBeyondComponentTests = FMath::Clamp(S.MaxPushBeyondComponentTests, 1, 128);
	S.NearClipSlices = FMath::Clamp(S.NearClipSlices, 1, 16);
	return S;
}

namespace
{
struct FSolveContext
{
	const FIMGCameraCollisionInput& Input;
	const FIMGCameraCollisionSettings S;
	float DeltaTime;
	FIMGCameraCollisionState& State;
	FIMGCameraCollisionResult& Result;
	FCameraQuery Query;
	bool bFirstUpdate;
	float Radius = 0.f, TestRadius = 0.f, BodyRadius = 0.f, ClipRadius = 0.f;
	bool bSmoothOcclusion = false, bOccluded = false, bPushedIn = false, bStationary = false;
	FVector Root = FVector::ZeroVector, DesiredLocation = FVector::ZeroVector;
	FVector Outward = FVector::ZeroVector, Camera = FVector::ZeroVector;
	double DesiredDistance = 0.0, DesiredOrbitDistance = 0.0, ProbePullBackRadius = 0.0;
	double PreviousOrbitDistance = 0.0, DampedOrbitDistance = 0.0;

	FSolveContext(const UWorld& World, const FIMGCameraCollisionInput& InInput,
		const FIMGCameraCollisionSettings& Settings, float InDeltaTime,
		FIMGCameraCollisionState& InState, FIMGCameraCollisionResult& InResult)
		: Input(InInput), S(Settings.Sanitized()), DeltaTime(InDeltaTime), State(InState), Result(InResult),
		  Query(World, Input, S, Result), bFirstUpdate(!State.bInitialized)
	{}
};

bool ResolveSafeOriginAndRoot(FSolveContext& Context)
{
	const double TargetRadius = FMath::Min(Context.S.ProbeRadius, Context.Input.MaxProbeRadius);
	ConstrainedSpring(TargetRadius, Context.S.RadiusRecoverySpring, Context.S.RadiusRecoveryDamping, Context.DeltaTime,
		Context.bFirstUpdate, Context.State.Radius, Context.State.RadiusVelocity);
	Context.Radius = FMath::Max(0.5f, float(Context.State.Radius));
	Context.TestRadius = FMath::Max(0.5f, Context.Radius - Context.S.ConsecutiveTestRadiusReduction);
	Context.BodyRadius = FMath::Min(Context.S.CameraBodyRadius, Context.TestRadius);
	Context.bSmoothOcclusion = Context.S.OcclusionPushInBlendTime > UE_SMALL_NUMBER && Context.BodyRadius < Context.TestRadius - UE_SMALL_NUMBER;
	Context.Result.ProbeRadius = Context.Radius;

	FVector Origin = Context.Input.Origin;
	bool bSafeOrigin = Context.Query.Recover(Origin, Context.Radius);
	if (!bSafeOrigin && !Context.bFirstUpdate && FVector::Distance(Context.State.PreviousRoot, Context.Input.Origin) <= Context.S.MaxPenetrationRecoveryDistance
		&& Context.Query.IsSphereClear(Context.State.PreviousRoot, Context.Radius))
	{
		Origin = Context.Query.Constrain(Context.State.PreviousRoot, Context.Input.Origin, Context.TestRadius, false);
		bSafeOrigin = Context.Query.IsSphereClear(Origin, Context.TestRadius);
	}
	if (!bSafeOrigin && Context.Query.IsSphereClear(Context.Input.Location, Context.Radius))
	{
		const FVector Candidate = Context.Query.Constrain(Context.Input.Location, Context.Input.Origin, Context.TestRadius, false);
		if (FVector::Distance(Candidate, Context.Input.Origin) <= Context.S.MaxPenetrationRecoveryDistance)
		{
			Origin = Candidate;
			bSafeOrigin = Context.Query.IsSphereClear(Origin, Context.TestRadius);
		}
	}
	Context.Result.Origin = Origin;
	Context.Result.Root = Origin;
	Context.Result.bRecoveredOrigin = !Origin.Equals(Context.Input.Origin, 0.01);
	if (!bSafeOrigin)
	{
		Context.Query.SetStage(EIMGCameraCollisionStage::Final);
		FVector Candidate = Context.Input.Location;
		Context.Result.bHasSafeLocation = Context.Query.Recover(Candidate, Context.BodyRadius, true);
		if (!Context.Result.bHasSafeLocation && Context.State.bHasSafeLocation
			&& FVector::Distance(Context.State.PreviousSafeLocation, Context.Input.Location) <= Context.S.MaxPenetrationRecoveryDistance
			&& Context.Query.IsSphereClear(Context.State.PreviousSafeLocation, Context.BodyRadius, true))
		{
			Candidate = Context.State.PreviousSafeLocation;
			Context.Result.bHasSafeLocation = true;
		}
		Context.Result.Location = Candidate;
		Context.State.Reset();
		Context.State.bHasSafeLocation = Context.Result.bHasSafeLocation;
		if (Context.Result.bHasSafeLocation)
		{
			Context.State.PreviousSafeLocation = Candidate;
		}
		return false;
	}

	auto ResolveRootSegment = [&](const FVector& Start, const FVector& End, double& Fraction, double& Velocity)
	{
		const FVector SafeEnd = Context.Query.Constrain(Start, End, Context.TestRadius, false);
		const double Length = FVector::Distance(Start, End);
		const double DesiredFraction = Length > UE_KINDA_SMALL_NUMBER
			? FMath::Clamp(FVector::Distance(Start, SafeEnd) / Length, 0.0, 1.0) : 1.0;
		ConstrainedSpring(DesiredFraction, Context.S.RootRecoverySpring, Context.S.RootRecoveryDamping, Context.DeltaTime,
			Context.bFirstUpdate, Fraction, Velocity);
		Fraction = FMath::Clamp(Fraction, 0.0, DesiredFraction);
		return FMath::Lerp(Start, End, Fraction);
	};
	Context.Query.SetStage(EIMGCameraCollisionStage::Root);
	const FVector Fallback = ResolveRootSegment(Origin, Context.Input.Fallback, Context.State.FallbackFraction, Context.State.FallbackVelocity);
	const FVector IdealRoot = FMath::Lerp(Fallback, Context.Input.Pivot, Context.S.RootToPivotBlend);
	Context.Root = ResolveRootSegment(Fallback, IdealRoot, Context.State.RootFraction, Context.State.RootVelocity);
	Context.Result.Root = Context.Root;
	Context.Result.bHasSafeRoot = true;

	return true;
}

void SolveOcclusionAndOrbitSearch(FSolveContext& Context)
{
	const float MinPitch = Clean(Context.Input.MinPitch, -89.f, -89.9f, 89.9f);
	const float MaxPitch = Clean(Context.Input.MaxPitch, 89.f, MinPitch, 89.9f);

	if (!Context.S.bMoveTowardsClearLineOfSight)
	{
		Context.State.AutomaticOrbitOffset = FRotator::ZeroRotator;
	}
	if (Context.Input.bForcePushIn || !Context.S.bMoveTowardsClearLineOfSight)
	{
		Context.State.ReorientationVelocity = FVector2D::ZeroVector;
	}
	Context.DesiredLocation = Context.Input.Location;
	if (!Context.State.AutomaticOrbitOffset.IsNearlyZero())
	{
		FRotator AdjustedRotation = Context.Input.Rotation;
		AdjustedRotation.Yaw = FRotator::NormalizeAxis(AdjustedRotation.Yaw + Context.State.AutomaticOrbitOffset.Yaw);
		AdjustedRotation.Pitch = FMath::Clamp(AdjustedRotation.Pitch + Context.State.AutomaticOrbitOffset.Pitch,
			double(MinPitch), double(MaxPitch));
		const FQuat OrbitDelta = AdjustedRotation.Quaternion() * Context.Input.Rotation.Quaternion().Inverse();
		Context.DesiredLocation = Context.Root + OrbitDelta.RotateVector(Context.Input.Location - Context.Root);
		Context.Result.Rotation = AdjustedRotation;
	}
	Context.Result.DesiredLocation = Context.DesiredLocation;
	const FVector Ray = Context.DesiredLocation - Context.Root;
	Context.DesiredDistance = Ray.Size();
	Context.Outward = Ray.GetSafeNormal();
	const double RootSpeed = !Context.bFirstUpdate && Context.DeltaTime > UE_SMALL_NUMBER
		? FVector::Distance(Context.Root, Context.State.PreviousRoot) / Context.DeltaTime : 0.0;
	const FVector CameraTravel = Context.DesiredLocation - Context.State.PreviousDesiredLocation;
	const double CameraSpeed = !Context.bFirstUpdate && Context.DeltaTime > UE_SMALL_NUMBER ? CameraTravel.Size() / Context.DeltaTime : 0.0;
	Context.bStationary = RootSpeed <= Context.S.StationaryRootSpeed && CameraSpeed <= Context.S.StationaryCameraSpeed;
	FHitResult InitialHit;
	Context.Query.SetStage(EIMGCameraCollisionStage::Occlusion);
	Context.bOccluded = Context.DesiredDistance > UE_KINDA_SMALL_NUMBER && Context.Query.Sweep(Context.Root, Context.DesiredLocation, Context.TestRadius, true, InitialHit);
	Context.Result.bOccluded = Context.bOccluded;
	Context.Result.DesiredDistance = Context.DesiredDistance;
	Context.DesiredOrbitDistance = Context.bOccluded
		? FMath::Max(0.0, InitialHit.Time * Context.DesiredDistance - Context.S.Clearance) : Context.DesiredDistance;
	Context.bPushedIn = Context.bOccluded;
	const float PathRadius = FMath::Max(0.5f, Context.TestRadius - Context.S.ConsecutiveTestRadiusReduction);
	Context.ClipRadius = Context.bSmoothOcclusion ? Context.BodyRadius
		: Context.bOccluded ? FMath::Max(0.5f, PathRadius - Context.S.ConsecutiveTestRadiusReduction) : PathRadius;
	Context.ProbePullBackRadius = Context.bOccluded ? Context.TestRadius : 0.0;
	FRotator RequestedOrbitDelta = FRotator::ZeroRotator;

	const bool bCanReorient = Context.S.bMoveTowardsClearLineOfSight && !Context.Input.bForcePushIn && !Context.bStationary
		&& !(Context.S.bPersistPushInBehaviour && Context.State.bWasPushedIn);
	const bool bTravelSweep = Context.S.bSweepToAvoidPopIn && !Context.bFirstUpdate && CameraSpeed >= Context.S.MinCameraSpeedForTravelSweep;
	if (Context.bOccluded && !InitialHit.bStartPenetrating && (bCanReorient || bTravelSweep))
	{
		Context.Query.SetStage(EIMGCameraCollisionStage::Search);
		FVector Axis = FVector::CrossProduct(Context.Outward, bCanReorient ? FVector(InitialHit.Normal) : CameraTravel.GetSafeNormal());
		const FQuat RotationVelocity = FRotator(Context.State.ReorientationVelocity.Y, Context.State.ReorientationVelocity.X, 0.0).Quaternion();
		const double RotationSpeed = FMath::RadiansToDegrees(RotationVelocity.GetAngle());
		if (bCanReorient && RotationSpeed > UE_SMALL_NUMBER && RotationSpeed >= Context.S.MinReorientationSpeedToMaintainDirection)
		{
			double Angle;
			RotationVelocity.ToAxisAndAngle(Axis, Angle);
		}
		if (!Axis.Normalize())
		{
			Axis = FVector::UpVector;
		}
		const double PreferredDistance = Context.bFirstUpdate ? Context.DesiredDistance : FMath::Min(Context.State.PreviousDistanceRatio, 1.0) * Context.DesiredDistance;
		double BestError = FMath::Abs(Context.DesiredOrbitDistance - PreferredDistance);
		FVector BestDirection = Context.Outward;
		double BestDistance = Context.DesiredOrbitDistance;
		FVector Direction = Context.Outward;
		const float AngleStep = (bCanReorient ? Context.S.MaxReorientationSweepAngle : Context.S.MaxTravelSweepAngle) / Context.S.SweepTests;
		for (int32 Index = 0; Index < Context.S.SweepTests; ++Index)
		{
			const float Alpha = float(Index + 1) / Context.S.SweepTests;
			const float Scale = bCanReorient ? 2.f * Alpha * Alpha : 1.f;
			Direction = Direction.RotateAngleAxis(AngleStep * Scale, Axis);
			FHitResult Hit;
			const bool bHit = Context.Query.Sweep(Context.Root, Context.Root + Direction * Context.DesiredDistance, Context.TestRadius, true, Hit);
			const double Distance = bHit ? FMath::Max(0.0, Hit.Time * Context.DesiredDistance - Context.S.Clearance) : Context.DesiredDistance;
			const double Error = FMath::Abs(Distance - PreferredDistance);
			if (Error < BestError)
			{
				BestDirection = Direction;
				BestDistance = Distance;
				BestError = Error;
			}
		}
		const double MinPathDistance = 2.0 * PathRadius;
		const double MaxPathDistance = BestDistance - Context.S.ConsecutiveTestRadiusReduction;
		if (!BestDirection.Equals(Context.Outward, 0.001) && MaxPathDistance > MinPathDistance)
		{
			for (int32 Index = 0; Index < Context.S.PathTests; ++Index)
			{
				const double Distance = FMath::Lerp(MaxPathDistance, MinPathDistance, double(Index) / (Context.S.PathTests - 1));
				const FVector OriginalPosition = Context.Root + Context.Outward * Distance;
				if (Context.Query.SegmentOverlaps(OriginalPosition, Context.Root + BestDirection * Distance,
					PathRadius, true)) { continue; }
				Context.DesiredOrbitDistance = FVector::Distance(Context.Root, Context.Query.Constrain(OriginalPosition, Context.DesiredLocation, PathRadius, true));
				Context.ProbePullBackRadius = PathRadius;
				if (bCanReorient)
				{
					RequestedOrbitDelta = (BestDirection.Rotation() - Context.Outward.Rotation()).GetNormalized();
					Context.bPushedIn = false;
				}
				break;
			}
		}
	}
	if (Context.S.bMoveTowardsClearLineOfSight && !Context.Input.bForcePushIn)
	{
		double Yaw = 0.0;
		double Pitch = 0.0;
		IMGCameraDamping::AdvanceSpring(RequestedOrbitDelta.Yaw, Context.S.ReorientationSpring, Context.S.ReorientationDamping,
			Context.DeltaTime, Yaw, Context.State.ReorientationVelocity.X);
		IMGCameraDamping::AdvanceSpring(RequestedOrbitDelta.Pitch, Context.S.ReorientationSpring, Context.S.ReorientationDamping,
			Context.DeltaTime, Pitch, Context.State.ReorientationVelocity.Y);
		Context.State.AutomaticOrbitOffset.Yaw = FMath::Clamp(Context.State.AutomaticOrbitOffset.Yaw + Yaw,
			-double(Context.S.MaxReorientationSweepAngle), double(Context.S.MaxReorientationSweepAngle));
		Context.State.AutomaticOrbitOffset.Pitch = FMath::Clamp(Context.State.AutomaticOrbitOffset.Pitch + Pitch,
			FMath::Max(-double(Context.S.MaxReorientationSweepAngle), MinPitch - Context.Input.Rotation.Pitch),
			FMath::Min(double(Context.S.MaxReorientationSweepAngle), MaxPitch - Context.Input.Rotation.Pitch));
	}

}

void UpdateOrbitDistanceSpring(FSolveContext& Context)
{

	Context.DesiredOrbitDistance = FMath::Clamp(Context.DesiredOrbitDistance, 0.0, Context.DesiredDistance);
	Context.Result.OcclusionDistance = Context.DesiredOrbitDistance;
	double HardLimit = Context.DesiredOrbitDistance;
	// A clear broad sweep also proves clearance for the smaller body under the same filter.
	if (Context.bSmoothOcclusion && Context.bOccluded)
	{
		Context.Query.SetStage(EIMGCameraCollisionStage::CameraLimit);
		HardLimit = FVector::Distance(Context.Root, Context.Query.Constrain(Context.Root, Context.DesiredLocation, Context.BodyRadius, true));
		Context.DesiredOrbitDistance = FMath::Min(Context.DesiredOrbitDistance, HardLimit);
	}
	Context.Result.HardLimitDistance = HardLimit;
	const double Ratio = Context.DesiredDistance > UE_KINDA_SMALL_NUMBER ? Context.DesiredOrbitDistance / Context.DesiredDistance : 1.0;
	Context.PreviousOrbitDistance = Context.bFirstUpdate ? Context.DesiredDistance : Context.State.OrbitDistance;
	const bool bRecovering = !Context.bFirstUpdate && Context.DesiredOrbitDistance >= Context.State.PreviousDampedOrbitDistance + Context.S.DistanceRecoveryTolerance
		&& Ratio > Context.State.PreviousDistanceRatio + UE_SMALL_NUMBER;
	Context.Result.bRecovering = bRecovering;
	if (!bRecovering)
	{
		if (!Context.bFirstUpdate && Context.bSmoothOcclusion && Context.DesiredOrbitDistance < Context.State.OrbitDistance)
		{
			const double Alpha = FMath::Clamp(double(Context.DeltaTime) / Context.S.OcclusionPushInBlendTime, 0.0, 1.0);
			Context.State.OrbitDistance = FMath::Lerp(Context.State.OrbitDistance, Context.DesiredOrbitDistance, Alpha);
		}
		else { Context.State.OrbitDistance = Context.DesiredOrbitDistance; }
		Context.State.OrbitVelocity = 0.0;
		Context.State.bPauseRecovery = true;
	}
	else
	{
		Context.State.bPauseRecovery &= Context.S.bPauseRecoveryWhenStationary && Context.bStationary;
		if (!Context.State.bPauseRecovery)
		{
			ConstrainedSpring(Context.DesiredOrbitDistance, Context.S.DistanceRecoverySpring, Context.S.DistanceRecoveryDamping,
				Context.DeltaTime, false, Context.State.OrbitDistance, Context.State.OrbitVelocity);
		}
	}
	// The broad probe controls framing; only the body limit may truncate inward blending.
	Context.State.OrbitDistance = FMath::Clamp(Context.State.OrbitDistance, 0.0, HardLimit);
	Context.Result.bPausedRecovery = bRecovering && Context.State.bPauseRecovery;
	Context.Result.DampedDistance = Context.State.OrbitDistance;

}

void SolveClippingAndPushBeyond(FSolveContext& Context)
{

	Context.Camera = Context.Root + Context.Outward * Context.State.OrbitDistance;
	Context.Query.SetStage(EIMGCameraCollisionStage::Clipping);
	const FVector ClipEnd = Context.Camera - Context.Outward * FMath::Min(double(Context.S.ClippingDetectionLength), Context.State.OrbitDistance);
	Context.Result.bClipping = Context.Query.SegmentOverlaps(Context.Camera, ClipEnd, Context.ClipRadius, false);
	if (Context.Result.bClipping)
	{
		const double DistanceBeforeClipping = Context.State.OrbitDistance;
		for (int32 Step = 1; Step <= Context.S.ClippingSearchSteps; ++Step)
		{
			const double Distance = DistanceBeforeClipping * (1.0 - double(Step) / Context.S.ClippingSearchSteps);
			const FVector Start = Context.Root + Context.Outward * Distance;
			if (!Context.Query.IsSphereClear(Start, Context.ClipRadius))
			{
				continue;
			}
			Context.ProbePullBackRadius = FMath::Max(0.5f, Context.ClipRadius - Context.S.ConsecutiveTestRadiusReduction);
			Context.Camera = Context.Query.Constrain(Start, Context.Camera, float(Context.ProbePullBackRadius), false);
			Context.State.OrbitDistance = FMath::Clamp(FVector::Distance(Context.Root, Context.Camera), 0.0, DistanceBeforeClipping);
			break;
		}
		Context.State.OrbitVelocity = 0.0;
		Context.State.bPauseRecovery = true;
	}

	Context.DampedOrbitDistance = Context.State.OrbitDistance;
	Context.Result.ClippingDistance = Context.DampedOrbitDistance;
	Context.Camera = Context.Root + Context.Outward * Context.State.OrbitDistance;

	// Entities explicitly exempted from radial occlusion may still require an exterior camera position.
	const double DistanceBeforePush = FVector::Distance(Context.Root, Context.Camera);
	double PushBeyondDistance = DistanceBeforePush;
	int32 PushActors = 0;
	int32 PushComponentTests = 0;
	Context.Query.SetStage(EIMGCameraCollisionStage::PushBeyond);
	for (const auto& WeakActor : Context.Input.PushBeyondActors)
	{
		const AActor* Actor = WeakActor.Get();
		if (!IsValid(Actor))
		{
			continue;
		}
		if (++PushActors > Context.S.MaxPushBeyondActors || Context.S.MaxPushBeyondDistance <= 0.f)
		{
			break;
		}
		const FBox Bounds = Actor->GetComponentsBoundingBox();
		if (!Bounds.IsValid)
		{
			continue;
		}
		const double BoundDistance = FVector::Distance(Context.Root, Bounds.GetCenter()) + Bounds.GetExtent().Size() + 2.0 * Context.BodyRadius;
		const double TraceDistance = FMath::Min(double(Context.S.MaxPushBeyondDistance), FMath::Max(PushBeyondDistance + 2.0 * Context.BodyRadius, BoundDistance));
		if (TraceDistance <= UE_KINDA_SMALL_NUMBER)
		{
			continue;
		}
		TInlineComponentArray<UPrimitiveComponent*> Components;
		Actor->GetComponents(Components);
		for (UPrimitiveComponent* Component : Components)
		{
			if (!IsValid(Component) || !Component->IsRegistered() || !Component->IsQueryCollisionEnabled()
				|| HasTag(Component, Actor, Context.S.IgnoreCollisionTag)
				|| Component->GetCollisionResponseToChannel(Context.S.TraceChannel) != ECR_Block) { continue; }
			if (PushComponentTests >= Context.S.MaxPushBeyondComponentTests)
			{
				Context.Result.bPushBeyondBudgetExceeded = true;
				break;
			}
			++PushComponentTests;
			FHitResult Hit;
			++Context.Result.QueryCount;
			const FCollisionShape Shape = FCollisionShape::MakeSphere(Context.BodyRadius);
			const bool bHit = Component->SweepComponent(Hit, Context.Root + Context.Outward * TraceDistance, Context.Root, FQuat::Identity, Shape, Context.S.bTraceComplex);
			Context.Query.Capture(Context.Root + Context.Outward * TraceDistance, Context.Root, FQuat::Identity, Shape, bHit, true, bHit ? &Hit : nullptr);
			if (bHit && !Hit.bStartPenetrating && FMath::IsFinite(Hit.Time))
			{
				PushBeyondDistance = FMath::Max(PushBeyondDistance,
					FMath::Min(double(Context.S.MaxPushBeyondDistance), (1.0 - Hit.Time) * TraceDistance + Context.S.PushBeyondClearance));
			}
		}
		if (Context.Result.bPushBeyondBudgetExceeded)
		{
			break;
		}
	}
	const bool bPushRequired = PushBeyondDistance > DistanceBeforePush + UE_SMALL_NUMBER;
	if (Context.S.MaxPushBeyondDistance <= 0.f || (!bPushRequired && !Context.State.bWasPushedBeyond))
	{
		// An idle exterior constraint must not oppose ordinary inward occlusion.
		Context.State.PushBeyondDistance = DistanceBeforePush;
		Context.State.PushBeyondVelocity = 0.0;
		Context.State.bWasPushedBeyond = false;
	}
	else
	{
		if (Context.bFirstUpdate || PushBeyondDistance > Context.State.PushBeyondDistance)
		{
			Context.State.PushBeyondDistance = PushBeyondDistance;
			Context.State.PushBeyondVelocity = 0.0;
		}
		const double DesiredPushDistance = bPushRequired
			? FMath::Max(DistanceBeforePush, FMath::Min(double(Context.S.MaxPushBeyondDistance), PushBeyondDistance * Context.S.PushBeyondDistanceScale))
			: DistanceBeforePush;
		IMGCameraDamping::AdvanceSpring(DesiredPushDistance,
			DesiredPushDistance >= Context.State.PushBeyondDistance ? 0.f : Context.S.PushBeyondReleaseSpring,
			Context.S.PushBeyondDamping, Context.DeltaTime, Context.State.PushBeyondDistance, Context.State.PushBeyondVelocity);
		Context.State.PushBeyondDistance = FMath::Max(Context.State.PushBeyondDistance, PushBeyondDistance);
		if (Context.State.PushBeyondDistance > DistanceBeforePush)
		{
			const FVector Constrained = Context.Query.Constrain(Context.Root, Context.Root + Context.Outward * Context.State.PushBeyondDistance, Context.ClipRadius, true);
			Context.Camera = Context.Root + Context.Outward * FMath::Max(DistanceBeforePush, FVector::Distance(Context.Root, Constrained));
			Context.State.PushBeyondDistance = FVector::Distance(Context.Root, Context.Camera);
		}
		Context.State.bWasPushedBeyond = Context.State.PushBeyondDistance > DistanceBeforePush + UE_KINDA_SMALL_NUMBER;
	}
	Context.State.OrbitDistance = FVector::Distance(Context.Root, Context.Camera);
	Context.Result.PushBeyondDistance = Context.State.OrbitDistance;
}

void ApplyRadiusPullBack(FSolveContext& Context)
{

	double DesiredPullBack = !Context.bSmoothOcclusion && Context.S.bPullBackByProbeRadius && (Context.bOccluded || Context.Result.bClipping)
		? FMath::Min(Context.ProbePullBackRadius, FMath::Max(0.0, Context.DesiredDistance - Context.State.OrbitDistance)) : 0.0;
	// Radius compensation cannot reverse the current inward movement.
	const double InwardDistance = FMath::Max(Context.PreviousOrbitDistance - Context.State.OrbitDistance, 0.0);
	DesiredPullBack = FMath::Min(DesiredPullBack, Context.State.PullBackRadius + InwardDistance * Context.S.PullBackGrowthFraction);
	if (Context.bSmoothOcclusion || !Context.S.bPullBackByProbeRadius || DesiredPullBack > UE_SMALL_NUMBER || DesiredPullBack >= Context.State.PullBackRadius)
	{
		Context.State.PullBackRadius = DesiredPullBack;
		Context.State.PullBackVelocity = 0.0;
	}
	else
	{
		IMGCameraDamping::AdvanceSpring(0.0, Context.S.PullBackReleaseSpring, Context.S.PullBackDamping,
			Context.DeltaTime, Context.State.PullBackRadius, Context.State.PullBackVelocity);
	}
	Context.State.PullBackRadius = FMath::Clamp(Context.State.PullBackRadius, 0.0, FMath::Max(0.0, Context.DesiredDistance - Context.State.OrbitDistance));
	if (Context.State.PullBackRadius > UE_SMALL_NUMBER)
	{
		Context.Query.SetStage(EIMGCameraCollisionStage::PullBack);
		Context.Camera = Context.Query.Constrain(Context.Camera, Context.Camera + Context.Outward * Context.State.PullBackRadius, Context.BodyRadius, false);
	}
	Context.Result.PullBackRadius = Context.State.PullBackRadius;
}

void ResolveFinalCameraSafety(FSolveContext& Context)
{

	Context.Query.SetStage(EIMGCameraCollisionStage::Final);
	Context.Result.bHasSafeLocation = Context.Query.Recover(Context.Camera, Context.BodyRadius, true);
	if (!Context.Result.bHasSafeLocation && Context.State.bHasSafeLocation
		&& FVector::Distance(Context.State.PreviousSafeLocation, Context.Camera) <= Context.S.MaxPenetrationRecoveryDistance
		&& Context.Query.IsSphereClear(Context.State.PreviousSafeLocation, Context.BodyRadius, true))
	{
		Context.Camera = Context.State.PreviousSafeLocation;
		Context.Result.bHasSafeLocation = true;
	}
	if (!Context.Result.bHasSafeLocation && Context.Query.IsSphereClear(Context.Root, Context.BodyRadius, true))
	{
		Context.Camera = Context.Root;
		Context.Result.bHasSafeLocation = true;
	}
	Context.Result.Location = Context.Camera;
	Context.Result.FinalDistance = FVector::Distance(Context.Root, Context.Camera);
	Context.Result.DistanceRatio = Context.DesiredDistance > UE_KINDA_SMALL_NUMBER
		? float(FMath::Clamp(FVector::Distance(Context.Root, Context.Camera) / Context.DesiredDistance, 0.0, 1.0)) : 1.f;
	Context.State.PreviousRoot = Context.Root;
	Context.State.PreviousDesiredLocation = Context.DesiredLocation;
	Context.State.PreviousDampedOrbitDistance = Context.DampedOrbitDistance;
	Context.State.PreviousDistanceRatio = Context.DesiredDistance > UE_KINDA_SMALL_NUMBER ? Context.DampedOrbitDistance / Context.DesiredDistance : 1.0;
	Context.State.bWasPushedIn = Context.bPushedIn;
	Context.State.bInitialized = true;
	if (Context.Result.bHasSafeLocation)
	{
		Context.State.bHasSafeLocation = true;
		Context.State.PreviousSafeLocation = Context.Camera;
	}
}

} // namespace

FIMGCameraCollisionResult IMGCameraCollision::Solve(const UWorld& World, const FIMGCameraCollisionInput& Input,
	const FIMGCameraCollisionSettings& Settings, float DeltaTime, FIMGCameraCollisionState& State)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(IMGCameraCollisionSolve);
	FIMGCameraCollisionResult Result;
	Result.Location = Result.DesiredLocation = Input.Location;
	Result.Rotation = Input.Rotation;
	if (Input.Location.ContainsNaN() || Input.Origin.ContainsNaN() || Input.Fallback.ContainsNaN()
		|| Input.Pivot.ContainsNaN() || Input.Rotation.ContainsNaN() || !FMath::IsFinite(Input.MaxProbeRadius)
		|| Input.MaxProbeRadius <= 0.f)
	{
		Result.Location = State.bHasSafeLocation ? State.PreviousSafeLocation
			: (Input.Location.ContainsNaN() ? FVector::ZeroVector : Input.Location);
		if (Result.Rotation.ContainsNaN())
		{
			Result.Rotation = FRotator::ZeroRotator;
		}
		State.Reset();
		return Result;
	}
	if (!FMath::IsFinite(DeltaTime) || DeltaTime < 0.f || DeltaTime > 32.f / 120.f)
	{
		State.Reset();
		DeltaTime = 0.f;
	}
	FSolveContext Context(World, Input, Settings, DeltaTime, State, Result);
	if (!ResolveSafeOriginAndRoot(Context))
	{
		return Result;
	}
	SolveOcclusionAndOrbitSearch(Context);
	UpdateOrbitDistanceSpring(Context);
	SolveClippingAndPushBeyond(Context);
	ApplyRadiusPullBack(Context);
	ResolveFinalCameraSafety(Context);
	return Result;
}

float IMGCameraCollision::ScanNearClip(const UWorld& World, const FIMGCameraCollisionInput& Input,
	const FIMGCameraCollisionSettings& Settings, const FVector2D& HalfFovTangents, FIMGCameraCollisionResult& Diagnostics)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(IMGCameraNearClip);
	const FIMGCameraCollisionSettings S = Settings.Sanitized();
	if (!S.bScanNearClip || HalfFovTangents.ContainsNaN() || HalfFovTangents.X <= 0.0 || HalfFovTangents.Y <= 0.0
		|| Input.Location.ContainsNaN() || Input.Rotation.ContainsNaN()) { return -1.f; }
	FCameraQuery Query(World, Input, S, Diagnostics);
	Query.SetStage(EIMGCameraCollisionStage::NearClip);
	const FQuat Rotation = Input.Rotation.Quaternion();
	const FVector Forward = Rotation.GetForwardVector();
	const FVector BroadExtent(FMath::Max(0.05f, (S.MaxNearClip - S.MinNearClip) * 0.5f),
		HalfFovTangents.X * S.MaxNearClip, HalfFovTangents.Y * S.MaxNearClip);
	if (!Query.Overlap(Input.Location + Forward * ((S.MinNearClip + S.MaxNearClip) * 0.5f), Rotation,
		FCollisionShape::MakeBox(BroadExtent), false, nullptr, true)) { return S.MaxNearClip; }
	float SafeNearClip = S.MinNearClip;
	for (int32 Index = 0; Index < S.NearClipSlices; ++Index)
	{
		const float Start = FMath::Lerp(S.MinNearClip, S.MaxNearClip, float(Index) / S.NearClipSlices);
		const float End = FMath::Lerp(S.MinNearClip, S.MaxNearClip, float(Index + 1) / S.NearClipSlices);
		const FVector Extent(FMath::Max(0.05f, (End - Start) * 0.5f), HalfFovTangents.X * End, HalfFovTangents.Y * End);
		if (Query.Overlap(Input.Location + Forward * ((Start + End) * 0.5f), Rotation,
			FCollisionShape::MakeBox(Extent), false, nullptr, true)) { break; }
		SafeNearClip = End;
	}
	return SafeNearClip;
}
