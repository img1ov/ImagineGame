#include "Character/Ragdoll/Animation/AnimNode_GetUpFullBodyIK.h"

#include "Animation/AnimInstanceProxy.h"
#include "CollisionQueryParams.h"
#include "CollisionShape.h"
#include "Components/SkeletalMeshComponent.h"
#include "Engine/World.h"

namespace
{
constexpr double PlaneGraceTime = 0.15;
constexpr float MinPlaneAreaSquared = 1.f;
constexpr float MaxPlaneStepDiscrepancy = 40.f;
constexpr float MaxLeastSquaresResidual = 50.f;
constexpr float MaxProbeOverheadHeight = 80.f;
constexpr float AbruptBodyDropThreshold = 0.05f;
constexpr float StandingReengageSlopeWeight = 0.15f;
constexpr float StandingSettledHeightTolerance = 0.25f;
constexpr int32 MaxCeilingBypassAttempts = 3;

// GTA5 RootSlopeFixupSolver probe distance tiers: clavicles (1.0), thighs (0.75/0.67), calves (0.5).
constexpr float ProbeUpTierScale[6] = {1.0f, 1.0f, 0.75f, 0.75f, 0.50f, 0.50f};
constexpr float ProbeDownTierScale[6] = {1.0f, 1.0f, 0.67f, 0.67f, 0.50f, 0.50f};

bool FitSupportPlane(TConstArrayView<FVector> Points, const FVector& Up, FVector& OutPoint, FVector& OutNormal)
{
	if (Points.Num() < 3)
	{
		return false;
	}
	OutPoint = FVector::ZeroVector;
	for (const FVector& Point : Points)
	{
		OutPoint += Point;
	}
	OutPoint /= static_cast<double>(Points.Num());

	double BestAreaSquared = MinPlaneAreaSquared;
	FVector BestNormal = FVector::ZeroVector;
	for (int32 A = 0; A < Points.Num() - 2; ++A)
	{
		for (int32 B = A + 1; B < Points.Num() - 1; ++B)
		{
			for (int32 C = B + 1; C < Points.Num(); ++C)
			{
				const FVector Cross = FVector::CrossProduct(Points[B] - Points[A], Points[C] - Points[A]);
				const double AreaSquared = Cross.SizeSquared();
				if (AreaSquared > BestAreaSquared)
				{
					BestAreaSquared = AreaSquared;
					BestNormal = Cross.GetSafeNormal();
				}
			}
		}
	}
	if (BestNormal.IsNearlyZero())
	{
		return false;
	}
	OutNormal = FVector::DotProduct(BestNormal, Up) < 0.0 ? -BestNormal : BestNormal;
	return !OutPoint.ContainsNaN() && !OutNormal.ContainsNaN() &&
	    FVector::DotProduct(OutNormal, Up) > UE_KINDA_SMALL_NUMBER;
}

bool FitLeastSquaresSupportPlane(TConstArrayView<FVector> Points, const FVector& Up, float MaxResidual,
    FVector& OutPoint, FVector& OutNormal)
{
	if (Points.Num() < 3)
	{
		return false;
	}
	OutPoint = FVector::ZeroVector;
	for (const FVector& Point : Points)
	{
		OutPoint += Point;
	}
	OutPoint /= static_cast<double>(Points.Num());

	FVector BasisU, BasisV;
	Up.FindBestAxisVectors(BasisU, BasisV);

	double Suu = 0.0;
	double Suv = 0.0;
	double Svv = 0.0;
	double Suw = 0.0;
	double Svw = 0.0;
	for (const FVector& Point : Points)
	{
		const FVector Delta = Point - OutPoint;
		const double U = FVector::DotProduct(Delta, BasisU);
		const double V = FVector::DotProduct(Delta, BasisV);
		const double W = FVector::DotProduct(Delta, Up);
		Suu += U * U;
		Suv += U * V;
		Svv += V * V;
		Suw += U * W;
		Svw += V * W;
	}

	const double Det = Suu * Svv - Suv * Suv;
	if (!FMath::IsFinite(Det) || Det <= MinPlaneAreaSquared)
	{
		return false;
	}

	const double SlopeU = (Svv * Suw - Suv * Svw) / Det;
	const double SlopeV = (Suu * Svw - Suv * Suw) / Det;
	OutNormal = (Up - BasisU * SlopeU - BasisV * SlopeV).GetSafeNormal();
	if (OutNormal.ContainsNaN() || OutNormal.IsNearlyZero() || FVector::DotProduct(OutNormal, Up) <= UE_KINDA_SMALL_NUMBER)
	{
		return false;
	}

	// Reject cliff/chasm splits where points deviate wildly from a single continuous ramp or stair profile.
	for (const FVector& Point : Points)
	{
		const double Residual = FMath::Abs(FVector::DotProduct(Point - OutPoint, OutNormal));
		if (Residual > MaxResidual)
		{
			return false;
		}
	}
	return !OutPoint.ContainsNaN();
}

FQuat BuildClampedSlopeRotation(const FVector& Normal, const FVector& Up, const FVector& Forward,
    const FVector& Right, float MaxPitchDeg, float MaxRollDeg)
{
	const double NormalUp = FMath::Max(UE_DOUBLE_SMALL_NUMBER, FVector::DotProduct(Normal, Up));
	const double PitchLimitRad = FMath::DegreesToRadians(FMath::Clamp(MaxPitchDeg, 0.f, 85.f));
	const double RollLimitRad = FMath::DegreesToRadians(FMath::Clamp(MaxRollDeg, 0.f, 85.f));

	const double RawPitchTan = FVector::DotProduct(Normal, Forward) / NormalUp;
	const double RawRollTan = FVector::DotProduct(Normal, Right) / NormalUp;
	const double MaxPitchTan = FMath::Tan(PitchLimitRad);
	const double MaxRollTan = FMath::Tan(RollLimitRad);

	const double ClampedPitchTan = FMath::Clamp(RawPitchTan, -MaxPitchTan, MaxPitchTan);
	const double ClampedRollTan = FMath::Clamp(RawRollTan, -MaxRollTan, MaxRollTan);

	// Reconstruct the exact clamped surface normal so diagonal slopes have zero Euler cross-coupling or yaw twist.
	const FVector ClampedNormal = (Forward * ClampedPitchTan + Right * ClampedRollTan + Up).GetSafeNormal();
	if (ClampedNormal.IsNearlyZero())
	{
		return FQuat::Identity;
	}
	return FQuat::FindBetweenNormals(Up, ClampedNormal);
}

bool ProbeBoneGroundCeilingSafe(const UWorld& World, const FCollisionQueryParams& Params, ECollisionChannel Channel,
    const FVector& Sample, const FVector& Up, float TraceUp, float TraceDown, float Radius, float MinNormalDot,
    float MaxOverheadHeight, FVector& OutStart, FVector& OutEnd, FHitResult& OutHit)
{
	const FVector Down = -Up;
	OutStart = Sample + Up * TraceUp;
	OutEnd = Sample + Down * TraceDown;

	FVector CurrentStart = OutStart;
	for (int32 Attempt = 0; Attempt < MaxCeilingBypassAttempts; ++Attempt)
	{
		const double RemainingDist = FVector::DotProduct(OutEnd - CurrentStart, Down);
		if (RemainingDist <= UE_KINDA_SMALL_NUMBER)
		{
			return false;
		}

		FHitResult Hit;
		const bool bHit = Radius > 0.f
		    ? World.SweepSingleByChannel(Hit, CurrentStart, OutEnd, FQuat::Identity, Channel,
		        FCollisionShape::MakeSphere(Radius), Params)
		    : World.LineTraceSingleByChannel(Hit, CurrentStart, OutEnd, Channel, Params);
		if (!bHit)
		{
			return false;
		}

		// Skip roofs/ceilings/overhangs above the bone or penetrating start points (GTA5 overhead filter).
		const double HeightAboveSample = FVector::DotProduct(Hit.ImpactPoint - Sample, Up);
		const bool bOverheadObstruction = Hit.bStartPenetrating ||
		    (HeightAboveSample > MaxOverheadHeight && FVector::DotProduct(CurrentStart - Sample, Up) > Radius);
		if (bOverheadObstruction)
		{
			if (Hit.bStartPenetrating)
			{
				const double CurrentAbove = FVector::DotProduct(CurrentStart - Sample, Up);
				if (CurrentAbove <= Radius * 2.f)
				{
					return false;
				}
				CurrentStart = Sample + Up * (CurrentAbove * 0.5);
			}
			else
			{
				CurrentStart = Hit.ImpactPoint + Down * (FMath::Max(Radius * 2.f, 5.f) + 2.f);
			}
			OutStart = CurrentStart;
			continue;
		}

		if (Hit.IsValidBlockingHit() && !Hit.ImpactPoint.ContainsNaN() && !Hit.ImpactNormal.ContainsNaN() &&
		    FVector::DotProduct(Hit.ImpactNormal, Up) >= MinNormalDot)
		{
			OutHit = Hit;
			return true;
		}
		return false;
	}
	return false;
}
} // namespace

bool FAnimNode_GetUpFullBodyIK::AreGroundingSettingsValid() const
{
	const auto IsNonNegative = [](float Value) { return FMath::IsFinite(Value) && Value >= 0.f; };
	return IsNonNegative(BodyTraceUpDistance) && BodyTraceUpDistance > 0.f &&
	    IsNonNegative(BodyTraceDownDistance) && BodyTraceDownDistance > 0.f &&
	    IsNonNegative(BodyTraceRadius) &&
	    IsNonNegative(ReprobeDistanceThreshold) &&
	    IsNonNegative(MaxSlopePitchAngle) && MaxSlopePitchAngle <= 60.f &&
	    IsNonNegative(MaxSlopeRollAngle) && MaxSlopeRollAngle <= 60.f &&
	    IsNonNegative(PlaneAgreementAngle) && PlaneAgreementAngle <= 45.f &&
	    IsNonNegative(BodyAttachBlendTime) && IsNonNegative(BodyDetachBlendTime) &&
	    IsNonNegative(NormalTurnSpeed) &&
	    IsNonNegative(MaxPelvisLift) && MaxPelvisLift <= 100.f &&
	    IsNonNegative(MaxPelvisDrop) && MaxPelvisDrop <= 100.f &&
	    IsNonNegative(PelvisHeightInterpSpeed) &&
	    IsNonNegative(MinBodyGroundClearance) && MinBodyGroundClearance <= 40.f &&
	    IsNonNegative(StandingFadeStart) && FMath::IsFinite(StandingFadeEnd) && StandingFadeEnd <= 1.f &&
	    StandingFadeEnd > StandingFadeStart + UE_KINDA_SMALL_NUMBER &&
	    IsNonNegative(MaxArmReachRatio) && MaxArmReachRatio > 0.f && MaxArmReachRatio <= 1.f &&
	    IsNonNegative(MaxLegReachRatio) && MaxLegReachRatio > 0.f && MaxLegReachRatio <= 1.f &&
	    IsNonNegative(MaxFootCorrectionDistance) && MaxFootCorrectionDistance > 0.f &&
	    IsNonNegative(KneeGroundClearance) && KneeGroundClearance <= 25.f &&
	    IsNonNegative(MaxHandSlopeAngle) && MaxHandSlopeAngle <= 60.f &&
	    GroundProbeBones.Num() == 6 &&
	    IsNonNegative(AttachBlendTime) && IsNonNegative(DetachBlendTime) && IsNonNegative(TargetInterpSpeed);
}

void FAnimNode_GetUpFullBodyIK::ProbeGround(const USkeletalMeshComponent& Mesh,
    const FCollisionQueryParams& Params, double Now)
{
	const UWorld* World = Mesh.GetWorld();
	if (!World || GroundProbeBones.Num() != 6)
	{
		return;
	}
	if (BodyProbes.Num() != GroundProbeBones.Num())
	{
		BodyProbes.SetNum(GroundProbeBones.Num());
	}

	const FVector FallbackRootWorld = Mesh.GetNumBones() > 0
	    ? Mesh.GetBoneTransform(0).GetLocation()
	    : Mesh.GetComponentLocation();
	const FVector CurrentRootWorld = Grounding.RootSampleWorld.Get(FallbackRootWorld);
	Grounding.RootSampleWorld.Reset();
	if (CurrentRootWorld.ContainsNaN())
	{
		return;
	}

	bool bProbeBonesChanged = false;
	for (int32 Index = 0; Index < 6; ++Index)
	{
		FBodyProbe& Probe = BodyProbes[Index];
		if (Probe.Bone.BoneName != GroundProbeBones[Index].BoneName)
		{
			Probe = FBodyProbe();
			Probe.Bone = GroundProbeBones[Index];
			bProbeBonesChanged = true;
		}
	}
	if (bProbeBonesChanged)
	{
		Grounding.bHasProbeAnchor = false;
		Grounding.bHasPlane = false;
	}

	// GTA5 CRootSlopeFixupIkSolver distance gate: lock the slope plane until root travels >= ReprobeDistanceThreshold.
	// Prevents animated limbs crossing stair noses from continuously oscillating the pelvis rotation.
	const bool bNeedReprobe = !Grounding.bHasProbeAnchor ||
	    ReprobeDistanceThreshold <= 0.f ||
	    FVector::DistSquared(CurrentRootWorld, Grounding.LastProbeRootWorld) >= FMath::Square(ReprobeDistanceThreshold);
	if (!bNeedReprobe)
	{
		for (FBodyProbe& Probe : BodyProbes)
		{
			Probe.SampleWorld.Reset();
		}
		if (Grounding.bHasPlane)
		{
			Grounding.LastPlaneTime = Now;
		}
		return;
	}

	Grounding.LastProbeRootWorld = CurrentRootWorld;
	Grounding.bHasProbeAnchor = true;

	const FVector Down = TraceDirection.GetSafeNormal();
	const FVector Up = -Down;
	const float OverheadThreshold = MaxProbeOverheadHeight + BodyTraceRadius * 2.f;

	for (int32 Index = 0; Index < 6; ++Index)
	{
		FBodyProbe& Probe = BodyProbes[Index];
		Probe.bHit = false;
		Probe.bProbed = false;
		if (Probe.Bone.BoneName.IsNone())
		{
			continue;
		}
		const int32 MeshBoneIndex = Mesh.GetBoneIndex(Probe.Bone.BoneName);
		if (MeshBoneIndex == INDEX_NONE)
		{
			continue;
		}
		const FVector SampleWorld = Probe.SampleWorld.Get(Mesh.GetBoneTransform(MeshBoneIndex).GetLocation());
		Probe.SampleWorld.Reset();
		if (SampleWorld.ContainsNaN())
		{
			continue;
		}

		const float TierUp = BodyTraceUpDistance * ProbeUpTierScale[Index];
		const float TierDown = BodyTraceDownDistance * ProbeDownTierScale[Index];
		FHitResult Hit;
		Probe.bProbed = true;
		if (ProbeBoneGroundCeilingSafe(*World, Params, TraceChannel.GetValue(), SampleWorld, Up,
		        TierUp, TierDown, BodyTraceRadius, MinSupportNormalDot, OverheadThreshold,
		        Probe.Start, Probe.End, Hit))
		{
			Probe.bHit = true;
			Probe.Point = Hit.ImpactPoint;
			Probe.Normal = Hit.ImpactNormal;
		}
	}

	TArray<FVector, TInlineAllocator<4>> UpperPoints;
	TArray<FVector, TInlineAllocator<4>> LowerPoints;
	TArray<FVector, TInlineAllocator<6>> AllPoints;
	for (int32 Index = 0; Index < 6; ++Index)
	{
		if (!BodyProbes[Index].bHit)
		{
			continue;
		}
		AllPoints.Add(BodyProbes[Index].Point);
		if (Index < 4)
		{
			UpperPoints.Add(BodyProbes[Index].Point);
		}
		if (Index >= 2)
		{
			LowerPoints.Add(BodyProbes[Index].Point);
		}
	}

	FVector UpperPoint, UpperNormal, LowerPoint, LowerNormal;
	const bool bHasUpper = FitSupportPlane(UpperPoints, Up, UpperPoint, UpperNormal);
	const bool bHasLower = FitSupportPlane(LowerPoints, Up, LowerPoint, LowerNormal);
	const double MinAgreementDot = FMath::Cos(FMath::DegreesToRadians(PlaneAgreementAngle));

	bool bValidCombinedPlane = false;
	if (bHasUpper && bHasLower &&
	    FVector::DotProduct(UpperNormal, LowerNormal) >= MinAgreementDot &&
	    FVector::DotProduct(UpperNormal, Up) >= MinSupportNormalDot &&
	    FVector::DotProduct(LowerNormal, Up) >= MinSupportNormalDot)
	{
		const FVector CombinedNormal = (UpperNormal + LowerNormal).GetSafeNormal();
		const double StepDiscrepancy = FMath::Abs(FVector::DotProduct(UpperPoint - LowerPoint, CombinedNormal));
		if (!CombinedNormal.IsNearlyZero() && StepDiscrepancy <= MaxPlaneStepDiscrepancy)
		{
			Grounding.PlanePoint = (UpperPoint + LowerPoint) * 0.5;
			Grounding.PlaneNormal = CombinedNormal;
			Grounding.LastPlaneTime = Now;
			Grounding.bHasPlane = true;
			bValidCombinedPlane = true;
		}
	}

	// Optional least-squares stair ramp fit on the distance-gated 6-point hits.
	if (!bValidCombinedPlane && bAllowLeastSquaresFallback && AllPoints.Num() >= 3)
	{
		FVector FittedPoint, FittedNormal;
		if (FitLeastSquaresSupportPlane(AllPoints, Up, MaxLeastSquaresResidual, FittedPoint, FittedNormal) &&
		    FVector::DotProduct(FittedNormal, Up) >= MinSupportNormalDot)
		{
			Grounding.PlanePoint = FittedPoint;
			Grounding.PlaneNormal = FittedNormal;
			Grounding.LastPlaneTime = Now;
			Grounding.bHasPlane = true;
			bValidCombinedPlane = true;
		}
	}

	// GTA5 fallback: when probes hit ground but disagree on slope, smoothly slew back to upright Up
	// rather than dropping into a detach/re-attach cycle. Only detach when no ground is found at all.
	if (!bValidCombinedPlane && !AllPoints.IsEmpty())
	{
		Grounding.PlanePoint = CurrentRootWorld;
		Grounding.PlaneNormal = Up;
		Grounding.LastPlaneTime = Now;
		Grounding.bHasPlane = true;
		bValidCombinedPlane = true;
	}

	if (!bValidCombinedPlane && (Grounding.LastPlaneTime < 0.0 || Now - Grounding.LastPlaneTime > PlaneGraceTime))
	{
		Grounding.bHasPlane = false;
	}
}

void FAnimNode_GetUpFullBodyIK::CaptureBodySamples(FComponentSpacePoseContext& Output)
{
	const FBoneContainer& Bones = Output.Pose.GetPose().GetBoneContainer();
	const FTransform& ComponentToWorld = Output.AnimInstanceProxy->GetComponentTransform();
	if (!ComponentToWorld.IsValid())
	{
		return;
	}
	const FVector RootLocCS = Output.Pose.GetComponentSpaceTransform(FCompactPoseBoneIndex(0)).GetLocation();
	Grounding.RootSampleWorld = ComponentToWorld.TransformPosition(RootLocCS);

	for (FBodyProbe& Probe : BodyProbes)
	{
		if (Probe.Bone.IsValidToEvaluate(Bones))
		{
			const FVector BoneLocCS = Output.Pose.GetComponentSpaceTransform(Probe.Bone.GetCompactPoseIndex(Bones)).GetLocation();
			Probe.SampleWorld = ComponentToWorld.TransformPosition(BoneLocCS);
		}
	}
}

float FAnimNode_GetUpFullBodyIK::ComputeTargetPelvisHeightOffset(FComponentSpacePoseContext& Input,
    const FBoneContainer& Bones, const FTransform& ComponentToWorld, const FVector& RootWorld,
    const FVector& PelvisWorld, const FVector& Up, const FQuat& AppliedRotation, float SlopeWeight) const
{
	if (MaxPelvisLift <= 0.f && MaxPelvisDrop <= 0.f)
	{
		return 0.f;
	}

	// Measure plane height and bone clearances against the true fitted terrain normal (Grounding.PlaneNormal)
	// rather than the slewing SmoothedNormal so normal lag never creates lever-arm downward pelvis press.
	const FVector TerrainNormal = Grounding.PlaneNormal.GetSafeNormal();
	if (TerrainNormal.IsNearlyZero())
	{
		return 0.f;
	}

	const double RawPlaneOffset = FVector::DotProduct(Grounding.PlanePoint - RootWorld, TerrainNormal);
	const double ClampedPlaneOffset = FMath::Clamp(
	    RawPlaneOffset, -static_cast<double>(MaxPelvisDrop), static_cast<double>(MaxPelvisLift));
	const double WeightedPlaneOffset = ClampedPlaneOffset * static_cast<double>(SlopeWeight);

	// Preserve each hit probe bone, pelvis, and head above the ground along the true terrain normal,
	// capped by that bone's authored height above root in the flat-ground animation pose.
	// This prevents uphill torso/shoulders/pelvis from clipping into the slope during partial slope fade or steep ramps.
	double MaxPenetration = 0.0;
	const auto AccumulateClearancePenetration = [&](const FVector& BoneWorld, const FVector& GroundPoint)
	{
		const double AuthoredHeight = FMath::Max(0.0, FVector::DotProduct(BoneWorld - RootWorld, Up));
		const double RequiredClearance = FMath::Min(AuthoredHeight, static_cast<double>(MinBodyGroundClearance));
		const FVector RotatedBoneWorld = RootWorld
		    + AppliedRotation.RotateVector(BoneWorld - RootWorld)
		    + Grounding.SmoothedNormal * WeightedPlaneOffset;
		const double ClearanceAboveGround = FVector::DotProduct(RotatedBoneWorld - GroundPoint, TerrainNormal);
		MaxPenetration = FMath::Max(MaxPenetration, RequiredClearance - ClearanceAboveGround);
	};

	AccumulateClearancePenetration(PelvisWorld, Grounding.PlanePoint);
	if (HeadBone.IsValidToEvaluate(Bones))
	{
		const FCompactPoseBoneIndex HeadIdx = HeadBone.GetCompactPoseIndex(Bones);
		const FVector HeadWorld = ComponentToWorld.TransformPosition(
		    Input.Pose.GetComponentSpaceTransform(HeadIdx).GetLocation());
		if (!HeadWorld.ContainsNaN())
		{
			AccumulateClearancePenetration(HeadWorld, Grounding.PlanePoint);
		}
	}
	for (const FBodyProbe& Probe : BodyProbes)
	{
		if (!Probe.bHit || !Probe.Bone.IsValidToEvaluate(Bones))
		{
			continue;
		}
		const FCompactPoseBoneIndex ProbeIdx = Probe.Bone.GetCompactPoseIndex(Bones);
		const FVector BoneWorld = ComponentToWorld.TransformPosition(
		    Input.Pose.GetComponentSpaceTransform(ProbeIdx).GetLocation());
		if (!BoneWorld.ContainsNaN())
		{
			AccumulateClearancePenetration(BoneWorld, Probe.Point);
		}
	}

	return FMath::Clamp(
	    static_cast<float>(WeightedPlaneOffset + MaxPenetration), -MaxPelvisDrop, MaxPelvisLift);
}

bool FAnimNode_GetUpFullBodyIK::AlignBodyToSlope(FComponentSpacePoseContext& Input, FComponentSpacePoseContext& Working,
    FQuat& OutAppliedRotation, FBoneTransform& OutPelvisTransform)
{
	OutAppliedRotation = FQuat::Identity;

	const FBoneContainer& Bones = Input.Pose.GetPose().GetBoneContainer();
	const FTransform& ComponentToWorld = Input.AnimInstanceProxy->GetComponentTransform();
	if (!ComponentToWorld.IsValid())
	{
		return false;
	}

	const FVector Up = -TraceDirection.GetSafeNormal();
	if (Up.IsNearlyZero())
	{
		return false;
	}

	const FCompactPoseBoneIndex PelvisIdx = PelvisBone.GetCompactPoseIndex(Bones);
	if (!PelvisIdx.IsValid())
	{
		return false;
	}

	const FTransform& RawPelvisCS = Input.Pose.GetComponentSpaceTransform(PelvisIdx);
	const FVector PelvisWorld = ComponentToWorld.TransformPosition(RawPelvisCS.GetLocation());
	const FVector FeetMidCS = (Input.Pose.GetComponentSpaceTransform(LeftFoot.GetCompactPoseIndex(Bones)).GetLocation() +
	    Input.Pose.GetComponentSpaceTransform(RightFoot.GetCompactPoseIndex(Bones)).GetLocation()) * 0.5;
	const float PoseHeight = static_cast<float>(FVector::DotProduct(PelvisWorld - ComponentToWorld.TransformPosition(FeetMidCS), Up));
	const float ReferenceHeight = FMath::Max(1.f, ReferenceStandingHeight * static_cast<float>(ComponentToWorld.GetScale3D().GetAbsMax()));
	const float RawAutoSlopeWeight = 1.f - FMath::SmoothStep(StandingFadeStart, StandingFadeEnd, PoseHeight / ReferenceHeight);

	bool bUsingSlopeCurve = false;
	float SlopeWeight = RawAutoSlopeWeight;
	if (!SlopeWeightCurve.IsNone())
	{
		bool bHasSlopeCurve = false;
		const float CurveValue = Input.Curve.Get(SlopeWeightCurve, bHasSlopeCurve);
		if (bHasSlopeCurve && FMath::IsFinite(CurveValue))
		{
			SlopeWeight = FMath::Clamp(CurveValue, 0.f, 1.f);
			bUsingSlopeCurve = true;
		}
	}

	const float DeltaTime = Grounding.LastSolveUpdate == AnimationUpdateCounter ? 0.f : UpdateDeltaTime;
	Grounding.LastSolveUpdate = AnimationUpdateCounter;

	const FVector RootWorld = ComponentToWorld.TransformPosition(Input.Pose.GetComponentSpaceTransform(FCompactPoseBoneIndex(0)).GetLocation());
	const bool bAlphaRelevant = FAnimWeight::IsRelevant(BodyAlphaState.EffectiveAlpha);

	// Once standing recovery completes, keep body probing dormant until the character lies down again.
	if (bAlphaRelevant && Grounding.bStandingComplete)
	{
		const bool bReengage = bUsingSlopeCurve
		    ? FAnimWeight::IsRelevant(SlopeWeight)
		    : (RawAutoSlopeWeight > StandingReengageSlopeWeight);
		if (!bReengage)
		{
			return false;
		}
		Grounding.ResetAttach();
	}

	const bool bWantsAlignment = bAlphaRelevant && Grounding.bHasPlane;

	FQuat AppliedRotation = FQuat::Identity;
	FVector AppliedOffsetWorld = FVector::ZeroVector;

	if (bWantsAlignment)
	{
		const bool bFirstAttach = !Grounding.bWasAligned;
		if (bFirstAttach)
		{
			// Start smoothing from the locked ground plane; BodyAttachBlendTime eases the pose into it.
			Grounding.SmoothedNormal = Grounding.PlaneNormal;
			Grounding.AttachElapsedTime = 0.f;
			Grounding.MinAutoSlopeWeight = RawAutoSlopeWeight;
			Grounding.bWasAligned = true;
		}
		else
		{
			const FQuat NormalDelta = FQuat::FindBetweenNormals(Grounding.SmoothedNormal.GetSafeNormal(), Grounding.PlaneNormal);
			const double DeltaAngle = NormalDelta.GetAngle();
			const float NormalStepAlpha = NormalTurnSpeed > 0.f && DeltaAngle > UE_DOUBLE_SMALL_NUMBER
			    ? FMath::Min(1.f, static_cast<float>(FMath::DegreesToRadians(NormalTurnSpeed) * DeltaTime / DeltaAngle))
			    : 1.f;
			Grounding.SmoothedNormal = FQuat::Slerp(FQuat::Identity, NormalDelta, NormalStepAlpha)
			                               .RotateVector(Grounding.SmoothedNormal)
			                               .GetSafeNormal();
			Grounding.MinAutoSlopeWeight = FMath::Min(Grounding.MinAutoSlopeWeight, RawAutoSlopeWeight);
		}

		// Monotonic automatic fade prevents rolling animations from oscillating the slope tilt back and forth.
		if (!bUsingSlopeCurve)
		{
			SlopeWeight = Grounding.MinAutoSlopeWeight;
		}
		Grounding.SlopeWeight = SlopeWeight;

		Grounding.AttachElapsedTime = FMath::Min(Grounding.AttachElapsedTime + DeltaTime, BodyAttachBlendTime);
		const float AttachWeight = BodyAttachBlendTime > 0.f
		    ? FMath::SmoothStep(0.f, 1.f, Grounding.AttachElapsedTime / BodyAttachBlendTime)
		    : 1.f;
		const float EffectiveBodyWeight = BodyAlphaState.EffectiveAlpha * AttachWeight;

		FVector Forward = FVector::VectorPlaneProject(
		    ComponentToWorld.TransformVectorNoScale(Input.Pose.GetComponentSpaceTransform(FCompactPoseBoneIndex(0)).GetUnitAxis(EAxis::X)),
		    Up).GetSafeNormal();
		if (Forward.IsNearlyZero())
		{
			FVector UnusedAxis;
			Up.FindBestAxisVectors(Forward, UnusedAxis);
		}
		const FVector Right = FVector::CrossProduct(Up, Forward).GetSafeNormal();
		const FQuat FullSlopeRotation = BuildClampedSlopeRotation(
		    Grounding.SmoothedNormal, Up, Forward, Right, MaxSlopePitchAngle, MaxSlopeRollAngle);
		AppliedRotation = FQuat::Slerp(FQuat::Identity, FullSlopeRotation, SlopeWeight * EffectiveBodyWeight);

		const float TargetHeightOffset = ComputeTargetPelvisHeightOffset(
		    Input, Bones, ComponentToWorld, RootWorld, PelvisWorld, Up, AppliedRotation, SlopeWeight);
		if (bFirstAttach || PelvisHeightInterpSpeed <= 0.f)
		{
			Grounding.SmoothedHeightOffset = TargetHeightOffset;
		}
		else
		{
			const float HeightFollowAlpha = 1.f - FMath::Exp(-PelvisHeightInterpSpeed * DeltaTime);
			Grounding.SmoothedHeightOffset = FMath::Lerp(Grounding.SmoothedHeightOffset, TargetHeightOffset, HeightFollowAlpha);
		}
		AppliedOffsetWorld = Grounding.SmoothedNormal * (Grounding.SmoothedHeightOffset * EffectiveBodyWeight);

		if (Grounding.bDetaching)
		{
			// Cross-blend smoothly from any outgoing detach pose on mid-detach plane re-acquisition.
			Grounding.DetachElapsedTime = FMath::Min(Grounding.DetachElapsedTime + DeltaTime, BodyDetachBlendTime);
			const float DetachWeight = BodyDetachBlendTime > 0.f
			    ? 1.f - FMath::SmoothStep(0.f, 1.f, Grounding.DetachElapsedTime / BodyDetachBlendTime)
			    : 0.f;
			const FQuat OutgoingRot = FQuat::Slerp(FQuat::Identity, Grounding.DetachRotation, DetachWeight);
			const FVector OutgoingOffset = Grounding.DetachOffsetWorld * DetachWeight;
			AppliedRotation = FQuat::Slerp(OutgoingRot, AppliedRotation, AttachWeight).GetNormalized();
			AppliedOffsetWorld = FMath::Lerp(OutgoingOffset, AppliedOffsetWorld, AttachWeight);
			if (AttachWeight >= 1.f)
			{
				Grounding.ResetDetach();
			}
		}

		Grounding.LastAppliedRotation = AppliedRotation;
		Grounding.LastAppliedOffsetWorld = AppliedOffsetWorld;
		Grounding.LastAppliedBlendWeight = EffectiveBodyWeight * SlopeWeight;

		const bool bPoseUpright = bUsingSlopeCurve
		    ? !FAnimWeight::IsRelevant(SlopeWeight)
		    : (!FAnimWeight::IsRelevant(SlopeWeight) && RawAutoSlopeWeight <= UE_KINDA_SMALL_NUMBER);
		if (bPoseUpright && !Grounding.bDetaching &&
		    FMath::Abs(Grounding.SmoothedHeightOffset) <= StandingSettledHeightTolerance &&
		    AppliedOffsetWorld.IsNearlyZero(StandingSettledHeightTolerance) &&
		    AppliedRotation.Equals(FQuat::Identity, UE_KINDA_SMALL_NUMBER))
		{
			Grounding.bStandingComplete = true;
			Grounding.SmoothedHeightOffset = 0.f;
			Grounding.LastAppliedRotation = FQuat::Identity;
			Grounding.LastAppliedOffsetWorld = FVector::ZeroVector;
			Grounding.LastAppliedBlendWeight = 0.f;
			return false;
		}
	}
	else
	{
		Grounding.SlopeWeight = 0.f;
		if (Grounding.bWasAligned)
		{
			const bool bHasResidualOffset = !Grounding.LastAppliedOffsetWorld.IsNearlyZero(UE_KINDA_SMALL_NUMBER);
			const bool bShouldSmoothDetach = BodyDetachBlendTime > 0.f &&
			    (bAlphaRelevant || Grounding.LastAppliedBlendWeight >= AbruptBodyDropThreshold || bHasResidualOffset);
			if (bShouldSmoothDetach)
			{
				Grounding.DetachRotation = Grounding.LastAppliedRotation;
				Grounding.DetachOffsetWorld = Grounding.LastAppliedOffsetWorld;
				Grounding.DetachElapsedTime = 0.f;
				Grounding.bDetaching = true;
			}
			else
			{
				Grounding.ResetDetach();
			}
			Grounding.ResetAttach();
		}

		if (!Grounding.bDetaching)
		{
			Grounding.LastAppliedBlendWeight = 0.f;
			Grounding.LastAppliedOffsetWorld = FVector::ZeroVector;
			return false;
		}

		Grounding.DetachElapsedTime = FMath::Min(Grounding.DetachElapsedTime + DeltaTime, BodyDetachBlendTime);
		const float DetachWeight = BodyDetachBlendTime > 0.f
		    ? 1.f - FMath::SmoothStep(0.f, 1.f, Grounding.DetachElapsedTime / BodyDetachBlendTime)
		    : 0.f;
		if (DetachWeight <= 0.f)
		{
			Grounding.ResetDetach();
			Grounding.LastAppliedBlendWeight = 0.f;
			Grounding.LastAppliedOffsetWorld = FVector::ZeroVector;
			return false;
		}

		AppliedRotation = FQuat::Slerp(FQuat::Identity, Grounding.DetachRotation, DetachWeight).GetNormalized();
		AppliedOffsetWorld = Grounding.DetachOffsetWorld * DetachWeight;
	}

	if (AppliedRotation.Equals(FQuat::Identity, UE_KINDA_SMALL_NUMBER) &&
	    AppliedOffsetWorld.IsNearlyZero(UE_KINDA_SMALL_NUMBER))
	{
		return false;
	}

	OutAppliedRotation = AppliedRotation;
	const FQuat WorldToCompRot = ComponentToWorld.GetRotation().Inverse();
	const FQuat CompSpaceRotDelta = (WorldToCompRot * AppliedRotation * ComponentToWorld.GetRotation()).GetNormalized();

	const FVector AlignedPelvisWorld = RootWorld
	    + AppliedRotation.RotateVector(PelvisWorld - RootWorld)
	    + AppliedOffsetWorld;
	FTransform AdaptedPelvisCS = RawPelvisCS;
	AdaptedPelvisCS.SetLocation(ComponentToWorld.InverseTransformPosition(AlignedPelvisWorld));
	AdaptedPelvisCS.SetRotation((CompSpaceRotDelta * RawPelvisCS.GetRotation()).GetNormalized());
	if (!AdaptedPelvisCS.IsValid())
	{
		return false;
	}

	OutPelvisTransform = FBoneTransform(PelvisIdx, AdaptedPelvisCS);
	// Propagate rigid pelvis slope rotation and height offset to all descendants in Working so limb IK reads aligned shoulder/hip transforms.
	Working.Pose.SafeSetCSBoneTransforms(MakeArrayView(&OutPelvisTransform, 1));
	return true;
}

void FAnimNode_GetUpFullBodyIK::BuildOutput(bool bHasBodyTransform, const FBoneTransform& PelvisTransform,
    TArray<FBoneTransform>& OutBoneTransforms) const
{
	if (bHasBodyTransform)
	{
		OutBoneTransforms.Add(PelvisTransform);
	}

	for (const FLimbState* Limb : {&LeftHandState, &RightHandState, &LeftFootState, &RightFootState})
	{
		if (!Limb->GoalSnapshot.bValid)
		{
			continue;
		}
		const FLimbGoalSnapshot& Goal = Limb->GoalSnapshot;
		const auto AddOrReplace = [&OutBoneTransforms](FCompactPoseBoneIndex Index, const FTransform& Transform)
		{
			for (FBoneTransform& Existing : OutBoneTransforms)
			{
				if (Existing.BoneIndex == Index)
				{
					Existing.Transform = Transform;
					return;
				}
			}
			OutBoneTransforms.Emplace(Index, Transform);
		};
		AddOrReplace(Goal.UpperIndex, Goal.UpperCS);
		AddOrReplace(Goal.MidIndex, Goal.MidCS);
		AddOrReplace(Goal.EndIndex, Goal.EndCS);
	}

	if (OutBoneTransforms.Num() > 1)
	{
		OutBoneTransforms.Sort(FCompareBoneTransformIndex());
	}
}
