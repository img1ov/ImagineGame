#include "Character/Ragdoll/Animation/AnimNode_GetUpFullBodyIK.h"

#include "Animation/AnimInstanceProxy.h"
#include "CollisionQueryParams.h"
#include "CollisionShape.h"
#include "Components/PrimitiveComponent.h"
#include "Components/SkeletalMeshComponent.h"
#include "Containers/BitArray.h"
#include "Core/PBIKBody.h"
#include "Core/PBIKSolver.h"
#include "Engine/World.h"

namespace
{
constexpr double PlaneGraceTime = 0.15;
constexpr float MinPlaneAreaSquared = 1.f;
constexpr float MinPlaneStepDiscrepancy = 35.f;
constexpr float ClearanceRampDistance = 2.f;
constexpr float AbruptBodyDropThreshold = 0.05f;
constexpr float LimbSmoothBlendFloor = 0.05f;
constexpr int32 MaxCeilingBypassAttempts = 3;
constexpr float GroundDebugNormalLength = 20.f;
constexpr float GroundDebugPlaneNormalLength = 60.f;
constexpr float GroundDebugArrowSize = 3.f;
constexpr float GroundDebugPlaneArrowSize = 8.f;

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

bool IsDescendantBone(const FBoneContainer& Bones, FCompactPoseBoneIndex BoneIndex, FCompactPoseBoneIndex AncestorIndex)
{
	for (; BoneIndex.IsValid(); BoneIndex = Bones.GetParentBoneIndex(BoneIndex))
	{
		if (BoneIndex == AncestorIndex)
		{
			return true;
		}
	}
	return false;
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

		// Skip roofs/ceilings/overhangs far above the bone or penetrating start points (GTA5 overhead filter).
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

class FGetUpFullBodySolverState
{
public:
	struct FSolverBoneEntry
	{
		FCompactPoseBoneIndex CompactIndex = FCompactPoseBoneIndex(INDEX_NONE);
		FCompactPoseBoneIndex ParentCompactIndex = FCompactPoseBoneIndex(INDEX_NONE);
		int32 SolverIndex = INDEX_NONE;
		int32 ParentSolverIndex = INDEX_NONE;
		uint8 LimbSlotRaw = 0; // Mirrors FAnimNode_GetUpFullBodyIK::ELimbSlot
		bool bIsSpineBone = false;
		bool bIsClavicleBone = false;
	};

	FPBIKSolver Solver;
	TArray<FSolverBoneEntry> SolverBones;
	TArray<FCompactPoseBoneIndex> PelvisDescendants;
	TArray<FTransform> ReconstructedCS;
	float StandingHeight = 90.f;
	int32 LeftHandEffector = INDEX_NONE;
	int32 RightHandEffector = INDEX_NONE;
	int32 LeftFootEffector = INDEX_NONE;
	int32 RightFootEffector = INDEX_NONE;
	int32 HeadEffector = INDEX_NONE;
	uint64 LastClearanceUpdate = MAX_uint64;
	TArray<uint8, TInlineAllocator<6>> ProbeLimbSlots;
};

bool FAnimNode_GetUpFullBodyIK::AreGroundingSettingsValid() const
{
	const auto IsNonNegative = [](float Value) { return FMath::IsFinite(Value) && Value >= 0.f; };
	return IsNonNegative(BodyTraceUpDistance) && BodyTraceUpDistance > 0.f &&
	    IsNonNegative(BodyTraceDownDistance) && BodyTraceDownDistance > 0.f &&
	    IsNonNegative(BodyTraceRadius) &&
	    IsNonNegative(MaxSlopePitchAngle) && MaxSlopePitchAngle <= 60.f &&
	    IsNonNegative(MaxSlopeRollAngle) && MaxSlopeRollAngle <= 60.f &&
	    IsNonNegative(PlaneAgreementAngle) && PlaneAgreementAngle <= 45.f &&
	    IsNonNegative(BodyAttachBlendTime) && IsNonNegative(BodyDetachBlendTime) &&
	    IsNonNegative(NormalTurnSpeed) && IsNonNegative(BodyHeightInterpSpeed) &&
	    IsNonNegative(MaxBodyHeightSpeed) && MaxBodyHeightSpeed > 0.f &&
	    IsNonNegative(MaxBodyHeightCorrection) && MaxBodyHeightCorrection > 0.f &&
	    IsNonNegative(BodyClearance) && IsNonNegative(HeadClearance) &&
	    IsNonNegative(StandingFadeStart) && FMath::IsFinite(StandingFadeEnd) && StandingFadeEnd <= 1.f &&
	    StandingFadeEnd > StandingFadeStart + UE_KINDA_SMALL_NUMBER &&
	    IsNonNegative(MaxLegReachRatio) && MaxLegReachRatio > 0.f && MaxLegReachRatio <= 1.f &&
	    IsNonNegative(MaxHandSlopeAngle) && MaxHandSlopeAngle <= 60.f &&
	    IsNonNegative(SpineStiffness) && SpineStiffness <= 1.f &&
	    IsNonNegative(LimbPullChainAlpha) && LimbPullChainAlpha <= 1.f &&
	    IsNonNegative(ClearanceBlendSpeed) &&
	    SolverIterations > 0 && SolverIterations <= 64 &&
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

	const FVector Down = TraceDirection.GetSafeNormal();
	const FVector Up = -Down;
	const float MaxOverheadHeight = MaxBodyHeightCorrection + BodyTraceRadius * 2.f;

	const auto ProbeSingleBone = [&](FBodyProbe& Probe, float TierUpScale, float TierDownScale)
	{
		Probe.bHit = false;
		Probe.bProbed = false;
		if (Probe.Bone.BoneName.IsNone())
		{
			return;
		}
		const int32 MeshBoneIndex = Mesh.GetBoneIndex(Probe.Bone.BoneName);
		if (MeshBoneIndex == INDEX_NONE)
		{
			return;
		}
		// Bootstrap from the last completed mesh pose; subsequent probes consume raw input-pose samples only.
		const FVector SampleWorld = Probe.SampleWorld.Get(Mesh.GetBoneTransform(MeshBoneIndex).GetLocation());
		Probe.SampleWorld.Reset();
		if (SampleWorld.ContainsNaN())
		{
			return;
		}

		const float TierUp = BodyTraceUpDistance * TierUpScale;
		const float TierDown = BodyTraceDownDistance * TierDownScale;
		FHitResult Hit;
		Probe.bProbed = true;
		if (ProbeBoneGroundCeilingSafe(*World, Params, TraceChannel.GetValue(), SampleWorld, Up,
		        TierUp, TierDown, BodyTraceRadius, MinSupportNormalDot, MaxOverheadHeight,
		        Probe.Start, Probe.End, Hit))
		{
			Probe.bHit = true;
			Probe.Point = Hit.ImpactPoint;
			Probe.Normal = Hit.ImpactNormal;
			Probe.Surface = Hit.GetComponent();
		}
	};

	for (int32 Index = 0; Index < 6; ++Index)
	{
		FBodyProbe& Probe = BodyProbes[Index];
		if (Probe.Bone.BoneName != GroundProbeBones[Index].BoneName)
		{
			Probe = FBodyProbe();
			Probe.Bone = GroundProbeBones[Index];
			Grounding.bHasPlane = false;
		}
		ProbeSingleBone(Probe, ProbeUpTierScale[Index], ProbeDownTierScale[Index]);
	}

	if (HeadProbe.Bone.BoneName != HeadBone.BoneName)
	{
		HeadProbe = FBodyProbe();
		HeadProbe.Bone = HeadBone;
	}
	ProbeSingleBone(HeadProbe, 1.0f, 1.0f);

	if (PelvisProbe.Bone.BoneName != PelvisBone.BoneName)
	{
		PelvisProbe = FBodyProbe();
		PelvisProbe.Bone = PelvisBone;
	}
	ProbeSingleBone(PelvisProbe, 0.75f, 0.67f);

	TArray<FVector, TInlineAllocator<4>> UpperPoints;
	TArray<FVector, TInlineAllocator<4>> LowerPoints;
	TArray<FVector, TInlineAllocator<8>> AllPoints;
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
	if (PelvisProbe.bHit)
	{
		AllPoints.Add(PelvisProbe.Point);
	}
	if (HeadProbe.bHit)
	{
		AllPoints.Add(HeadProbe.Point);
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
		const double MaxStepDiscrepancy = FMath::Max(MinPlaneStepDiscrepancy, MaxBodyHeightCorrection * 0.5f);
		if (!CombinedNormal.IsNearlyZero() && StepDiscrepancy <= MaxStepDiscrepancy)
		{
			Grounding.PlanePoint = (UpperPoint + LowerPoint) * 0.5;
			Grounding.PlaneNormal = CombinedNormal;
			Grounding.LastPlaneTime = Now;
			Grounding.bHasPlane = true;
			bValidCombinedPlane = true;
		}
	}

	// Tier 2 fallback for stairs, stair-to-floor transitions, and partial ledges: fit a single smooth
	// least-squares ramp plane across all valid body/pelvis/head ground hits.
	if (!bValidCombinedPlane && AllPoints.Num() >= 3)
	{
		FVector FittedPoint, FittedNormal;
		const float MaxResidual = FMath::Max(MinPlaneStepDiscrepancy, MaxBodyHeightCorrection * 0.65f);
		if (FitLeastSquaresSupportPlane(AllPoints, Up, MaxResidual, FittedPoint, FittedNormal) &&
		    FVector::DotProduct(FittedNormal, Up) >= MinSupportNormalDot)
		{
			Grounding.PlanePoint = FittedPoint;
			Grounding.PlaneNormal = FittedNormal;
			Grounding.LastPlaneTime = Now;
			Grounding.bHasPlane = true;
			bValidCombinedPlane = true;
		}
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
	const auto CaptureProbeSample = [&](FBodyProbe& Probe)
	{
		if (Probe.Bone.IsValidToEvaluate(Bones))
		{
			const FVector BoneLocCS = Output.Pose.GetComponentSpaceTransform(Probe.Bone.GetCompactPoseIndex(Bones)).GetLocation();
			Probe.SampleWorld = ComponentToWorld.TransformPosition(BoneLocCS);
		}
	};
	for (FBodyProbe& Probe : BodyProbes)
	{
		CaptureProbeSample(Probe);
	}
	CaptureProbeSample(HeadProbe);
	CaptureProbeSample(PelvisProbe);
}

bool FAnimNode_GetUpFullBodyIK::EnsureSolver(FComponentSpacePoseContext& Output)
{
	if (SolverState)
	{
		return SolverState->Solver.IsReadyToSimulate();
	}

	TSharedPtr<FGetUpFullBodySolverState> NewState = MakeShared<FGetUpFullBodySolverState>();
	FGetUpFullBodySolverState& State = *NewState;
	const FBoneContainer& Bones = Output.Pose.GetPose().GetBoneContainer();
	const int32 NumCompactBones = Bones.GetCompactPoseNumBones();
	const FCompactPoseBoneIndex PelvisIdx = PelvisBone.GetCompactPoseIndex(Bones);
	if (!PelvisIdx.IsValid())
	{
		return false;
	}

	// Validate effector uniqueness and pelvis ancestry once at solver build time.
	TSet<FName> EffectorNames;
	const auto RegisterAndCheckEffector = [&](const FBoneReference& Ref) -> bool
	{
		if (!Ref.IsValidToEvaluate(Bones))
		{
			return false;
		}
		const FCompactPoseBoneIndex Idx = Ref.GetCompactPoseIndex(Bones);
		if (Idx == PelvisIdx || !IsDescendantBone(Bones, Idx, PelvisIdx) || EffectorNames.Contains(Ref.BoneName))
		{
			return false;
		}
		EffectorNames.Add(Ref.BoneName);
		return true;
	};

	for (const FBoneReference* LimbRef : {&LeftHand, &RightHand, &LeftFoot, &RightFoot})
	{
		if (!RegisterAndCheckEffector(*LimbRef))
		{
			return false;
		}
	}
	for (const FBodyProbe& Probe : BodyProbes)
	{
		if (!RegisterAndCheckEffector(Probe.Bone))
		{
			return false;
		}
	}
	const bool bHasHead = HeadBone.IsValidToEvaluate(Bones) &&
	    HeadBone.GetCompactPoseIndex(Bones) != PelvisIdx &&
	    IsDescendantBone(Bones, HeadBone.GetCompactPoseIndex(Bones), PelvisIdx);
	if (bHasHead && EffectorNames.Contains(HeadBone.BoneName))
	{
		return false;
	}

	// Mark only the minimal active skeleton subset needed for PBIK (pelvis -> spine -> head/clavicles/limbs).
	TBitArray<> InCompactSolver(false, NumCompactBones);
	const auto MarkChainToPelvis = [&](FCompactPoseBoneIndex TipIdx)
	{
		for (FCompactPoseBoneIndex Cur = TipIdx; Cur.IsValid(); Cur = Bones.GetParentBoneIndex(Cur))
		{
			InCompactSolver[Cur.GetInt()] = true;
			if (Cur == PelvisIdx)
			{
				break;
			}
		}
	};
	MarkChainToPelvis(LeftHand.GetCompactPoseIndex(Bones));
	MarkChainToPelvis(RightHand.GetCompactPoseIndex(Bones));
	MarkChainToPelvis(LeftFoot.GetCompactPoseIndex(Bones));
	MarkChainToPelvis(RightFoot.GetCompactPoseIndex(Bones));
	for (const FBodyProbe& Probe : BodyProbes)
	{
		MarkChainToPelvis(Probe.Bone.GetCompactPoseIndex(Bones));
	}
	if (bHasHead)
	{
		MarkChainToPelvis(HeadBone.GetCompactPoseIndex(Bones));
	}

	// Classify 3-bone limb chains in O(1) lookup table for BuildOutput.
	TArray<ELimbSlot, TInlineAllocator<256>> BoneLimbSlot;
	BoneLimbSlot.Init(ELimbSlot::None, NumCompactBones);
	const auto MarkLimbBones = [&](const FBoneReference& TipRef, ELimbSlot Slot)
	{
		const FCompactPoseBoneIndex EndIdx = TipRef.GetCompactPoseIndex(Bones);
		const FCompactPoseBoneIndex MidIdx = EndIdx.IsValid() ? Bones.GetParentBoneIndex(EndIdx) : FCompactPoseBoneIndex(INDEX_NONE);
		const FCompactPoseBoneIndex UpperIdx = MidIdx.IsValid() ? Bones.GetParentBoneIndex(MidIdx) : FCompactPoseBoneIndex(INDEX_NONE);
		if (UpperIdx.IsValid())
		{
			BoneLimbSlot[UpperIdx.GetInt()] = Slot;
			BoneLimbSlot[MidIdx.GetInt()] = Slot;
			BoneLimbSlot[EndIdx.GetInt()] = Slot;
		}
	};
	MarkLimbBones(LeftHand, ELimbSlot::LeftHand);
	MarkLimbBones(RightHand, ELimbSlot::RightHand);
	MarkLimbBones(LeftFoot, ELimbSlot::LeftFoot);
	MarkLimbBones(RightFoot, ELimbSlot::RightFoot);

	// Compute reference global transforms and build compact PBIK bone table + cached PelvisDescendants.
	TArray<FTransform, TInlineAllocator<256>> RefGlobal;
	RefGlobal.SetNum(NumCompactBones);
	TArray<int32, TInlineAllocator<256>> CompactToSolverIndex;
	CompactToSolverIndex.Init(INDEX_NONE, NumCompactBones);

	const FCompactPoseBoneIndex LeftClavicleIdx = BodyProbes.IsValidIndex(0) ? BodyProbes[0].Bone.GetCompactPoseIndex(Bones) : FCompactPoseBoneIndex(INDEX_NONE);
	const FCompactPoseBoneIndex RightClavicleIdx = BodyProbes.IsValidIndex(1) ? BodyProbes[1].Bone.GetCompactPoseIndex(Bones) : FCompactPoseBoneIndex(INDEX_NONE);

	State.PelvisDescendants.Reserve(NumCompactBones);
	State.SolverBones.Reserve(32);

	for (int32 Index = 0; Index < NumCompactBones; ++Index)
	{
		const FCompactPoseBoneIndex BoneIdx(Index);
		const FCompactPoseBoneIndex ParentIdx = Bones.GetParentBoneIndex(BoneIdx);
		RefGlobal[Index] = ParentIdx.IsValid()
		    ? Bones.GetRefPoseTransform(BoneIdx) * RefGlobal[ParentIdx.GetInt()]
		    : Bones.GetRefPoseTransform(BoneIdx);

		if (IsDescendantBone(Bones, BoneIdx, PelvisIdx))
		{
			State.PelvisDescendants.Add(BoneIdx);
		}

		if (!InCompactSolver[Index])
		{
			continue;
		}

		const int32 ParentSolverIdx = (BoneIdx == PelvisIdx || !ParentIdx.IsValid())
		    ? INDEX_NONE
		    : CompactToSolverIndex[ParentIdx.GetInt()];
		const FName BoneName = Bones.GetReferenceSkeleton().GetBoneName(Bones.MakeMeshPoseIndex(BoneIdx).GetInt());
		const bool bIsSolverRoot = (BoneIdx == PelvisIdx);
		const int32 AddedSolverIdx = State.Solver.AddBone(BoneName, ParentSolverIdx,
		    RefGlobal[Index].GetLocation(), RefGlobal[Index].GetRotation(), bIsSolverRoot);
		CompactToSolverIndex[Index] = AddedSolverIdx;

		FGetUpFullBodySolverState::FSolverBoneEntry& Entry = State.SolverBones.AddDefaulted_GetRef();
		Entry.CompactIndex = BoneIdx;
		Entry.ParentCompactIndex = ParentIdx;
		Entry.SolverIndex = AddedSolverIdx;
		Entry.ParentSolverIndex = ParentSolverIdx;
		Entry.LimbSlotRaw = static_cast<uint8>(BoneLimbSlot[Index]);
		Entry.bIsClavicleBone = (BoneIdx == LeftClavicleIdx || BoneIdx == RightClavicleIdx);
		Entry.bIsSpineBone = !bIsSolverRoot && !Entry.bIsClavicleBone && BoneLimbSlot[Index] == ELimbSlot::None &&
		    (!bHasHead || BoneIdx != HeadBone.GetCompactPoseIndex(Bones));
	}

	State.LeftHandEffector = State.Solver.AddEffector(LeftHand.BoneName);
	State.RightHandEffector = State.Solver.AddEffector(RightHand.BoneName);
	State.LeftFootEffector = State.Solver.AddEffector(LeftFoot.BoneName);
	State.RightFootEffector = State.Solver.AddEffector(RightFoot.BoneName);
	State.ProbeLimbSlots.Reset();
	for (FBodyProbe& Probe : BodyProbes)
	{
		Probe.Effector = State.Solver.AddEffector(Probe.Bone.BoneName);
		const int32 ProbeCompactInt = Probe.Bone.GetCompactPoseIndex(Bones).GetInt();
		State.ProbeLimbSlots.Add(static_cast<uint8>(BoneLimbSlot[ProbeCompactInt]));
	}
	if (bHasHead)
	{
		State.HeadEffector = State.Solver.AddEffector(HeadBone.BoneName);
	}

	if (State.LeftHandEffector == INDEX_NONE || State.RightHandEffector == INDEX_NONE ||
	    State.LeftFootEffector == INDEX_NONE || State.RightFootEffector == INDEX_NONE ||
	    !State.Solver.Initialize())
	{
		return false;
	}

	const double PelvisRefZ = RefGlobal[PelvisIdx.GetInt()].GetLocation().Z;
	const double MeanFootRefZ = (RefGlobal[LeftFoot.GetCompactPoseIndex(Bones).GetInt()].GetLocation().Z +
	    RefGlobal[RightFoot.GetCompactPoseIndex(Bones).GetInt()].GetLocation().Z) * 0.5;
	State.StandingHeight = FMath::Max(1.f, static_cast<float>(PelvisRefZ - MeanFootRefZ));
	State.ReconstructedCS.SetNum(State.SolverBones.Num());
	CachedBaseLocals.SetNum(State.SolverBones.Num());

	SolverState = MoveTemp(NewState);
	return true;
}

void FAnimNode_GetUpFullBodyIK::AlignBodyToSlope(FComponentSpacePoseContext& Input, FComponentSpacePoseContext& Working,
    float& OutBodySolveWeight, FQuat& OutAppliedRotation)
{
	OutBodySolveWeight = 0.f;
	OutAppliedRotation = FQuat::Identity;

	const FBoneContainer& Bones = Input.Pose.GetPose().GetBoneContainer();
	const FTransform& ComponentToWorld = Input.AnimInstanceProxy->GetComponentTransform();
	if (!ComponentToWorld.IsValid())
	{
		return;
	}

	const FVector Up = -TraceDirection.GetSafeNormal();
	if (Up.IsNearlyZero())
	{
		return;
	}
	const FCompactPoseBoneIndex PelvisIdx = PelvisBone.GetCompactPoseIndex(Bones);
	const FVector PelvisWorld = ComponentToWorld.TransformPosition(Input.Pose.GetComponentSpaceTransform(PelvisIdx).GetLocation());
	const FVector FeetMidCS = (Input.Pose.GetComponentSpaceTransform(LeftFoot.GetCompactPoseIndex(Bones)).GetLocation() +
	    Input.Pose.GetComponentSpaceTransform(RightFoot.GetCompactPoseIndex(Bones)).GetLocation()) * 0.5;
	const float PoseHeight = static_cast<float>(FVector::DotProduct(PelvisWorld - ComponentToWorld.TransformPosition(FeetMidCS), Up));
	const float ReferenceHeight = FMath::Max(1.f, SolverState->StandingHeight * static_cast<float>(ComponentToWorld.GetScale3D().GetAbsMax()));

	float SlopeWeight = 1.f - FMath::SmoothStep(StandingFadeStart, StandingFadeEnd, PoseHeight / ReferenceHeight);
	if (!SlopeWeightCurve.IsNone())
	{
		bool bHasSlopeCurve = false;
		const float CurveValue = Input.Curve.Get(SlopeWeightCurve, bHasSlopeCurve);
		if (bHasSlopeCurve && FMath::IsFinite(CurveValue))
		{
			SlopeWeight = FMath::Clamp(CurveValue, 0.f, 1.f);
		}
	}

	const float DeltaTime = Grounding.LastSolveUpdate == AnimationUpdateCounter ? 0.f : UpdateDeltaTime;
	Grounding.LastSolveUpdate = AnimationUpdateCounter;
	Grounding.SlopeWeight = SlopeWeight;

	const FVector RootWorld = ComponentToWorld.TransformPosition(Input.Pose.GetComponentSpaceTransform(FCompactPoseBoneIndex(0)).GetLocation());
	const bool bAlphaRelevant = FAnimWeight::IsRelevant(BodyAlphaState.EffectiveAlpha);
	bool bHasAnyProbeHit = HeadProbe.bHit || PelvisProbe.bHit;
	if (!bHasAnyProbeHit)
	{
		for (const FBodyProbe& Probe : BodyProbes)
		{
			if (Probe.bHit)
			{
				bHasAnyProbeHit = true;
				break;
			}
		}
	}
	// Tier 3: even when a full plane cannot be fitted (narrow ledge/cliff), keep anti-clipping clearance active.
	const bool bWantsAlignment = bAlphaRelevant && (Grounding.bHasPlane || bHasAnyProbeHit);

	FQuat AppliedRotation = FQuat::Identity;
	float AppliedPivotOffset = 0.f;
	float AppliedClearanceOffset = 0.f;

	if (bWantsAlignment)
	{
		const FVector DesiredPlaneNormal = Grounding.bHasPlane ? Grounding.PlaneNormal : Up;
		const double PlaneNormalUp = FMath::Max(0.2, FVector::DotProduct(DesiredPlaneNormal, Up));
		const float TargetPivotOffset = Grounding.bHasPlane
		    ? FMath::Clamp(
		          static_cast<float>(FVector::DotProduct(Grounding.PlanePoint - RootWorld, DesiredPlaneNormal) / PlaneNormalUp),
		          -MaxBodyHeightCorrection, MaxBodyHeightCorrection)
		    : 0.f;

		const bool bFirstAttach = !Grounding.bWasAligned;
		if (bFirstAttach)
		{
			// Start smoothing from the exact detected ground plane; BodyAttachBlendTime eases the pose into it.
			Grounding.SmoothedNormal = DesiredPlaneNormal;
			Grounding.SmoothedPivotOffset = TargetPivotOffset;
			Grounding.AttachElapsedTime = 0.f;
			Grounding.bWasAligned = true;
		}
		else
		{
			const FQuat NormalDelta = FQuat::FindBetweenNormals(Grounding.SmoothedNormal.GetSafeNormal(), DesiredPlaneNormal);
			const double DeltaAngle = NormalDelta.GetAngle();
			const float NormalStepAlpha = NormalTurnSpeed > 0.f && DeltaAngle > UE_DOUBLE_SMALL_NUMBER
			    ? FMath::Min(1.f, static_cast<float>(FMath::DegreesToRadians(NormalTurnSpeed) * DeltaTime / DeltaAngle))
			    : 1.f;
			Grounding.SmoothedNormal = FQuat::Slerp(FQuat::Identity, NormalDelta, NormalStepAlpha)
			                               .RotateVector(Grounding.SmoothedNormal)
			                               .GetSafeNormal();

			const float PivotFollow = BodyHeightInterpSpeed > 0.f ? 1.f - FMath::Exp(-BodyHeightInterpSpeed * DeltaTime) : 1.f;
			Grounding.SmoothedPivotOffset = FMath::Lerp(Grounding.SmoothedPivotOffset, TargetPivotOffset, PivotFollow);
		}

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
		const FQuat TargetBodyRotation = FQuat::Slerp(FQuat::Identity, FullSlopeRotation, SlopeWeight * EffectiveBodyWeight);
		const FVector PivotWorld = RootWorld + Up * Grounding.SmoothedPivotOffset;

		// Evaluate body, pelvis & head ground clearance against real probe surfaces (prevents stair-nose clipping).
		float RequiredClearance = 0.f;
		if (SlopeWeight > UE_KINDA_SMALL_NUMBER)
		{
			const auto AccumulateBoneClearance = [&](const FBoneReference& BoneRef, const FVector& SurfacePoint,
			                                         const FVector& SurfaceNormal, float Margin)
			{
				if (!BoneRef.IsValidToEvaluate(Bones))
				{
					return;
				}
				const FVector RawWorld = ComponentToWorld.TransformPosition(
				    Input.Pose.GetComponentSpaceTransform(BoneRef.GetCompactPoseIndex(Bones)).GetLocation());
				const FVector RotatedWorld = PivotWorld + TargetBodyRotation.RotateVector(RawWorld - PivotWorld);
				const double SignedDist = FVector::DotProduct(RotatedWorld - SurfacePoint, SurfaceNormal);
				const double NormalDotUp = FMath::Max(0.2, FVector::DotProduct(SurfaceNormal, Up));
				RequiredClearance = FMath::Max(RequiredClearance, static_cast<float>((Margin - SignedDist) / NormalDotUp));
			};

			for (const FBodyProbe& Probe : BodyProbes)
			{
				if (Probe.bHit)
				{
					AccumulateBoneClearance(Probe.Bone, Probe.Point, Probe.Normal, BodyClearance);
				}
			}
			if (PelvisProbe.bHit)
			{
				AccumulateBoneClearance(PelvisBone, PelvisProbe.Point, PelvisProbe.Normal, BodyClearance);
			}
			if (HeadBone.IsValidToEvaluate(Bones))
			{
				if (HeadProbe.bHit)
				{
					AccumulateBoneClearance(HeadBone, HeadProbe.Point, HeadProbe.Normal, HeadClearance);
				}
				else if (Grounding.bHasPlane)
				{
					AccumulateBoneClearance(HeadBone, Grounding.PlanePoint, Grounding.PlaneNormal, HeadClearance);
				}
			}
		}
		const float TargetClearance = FMath::Clamp(RequiredClearance * SlopeWeight, 0.f, MaxBodyHeightCorrection);

		if (bFirstAttach)
		{
			Grounding.SmoothedClearanceOffset = TargetClearance;
		}
		else
		{
			// Rising responds faster to prevent prolonged terrain penetration while staying temporally smooth.
			const bool bRising = TargetClearance > Grounding.SmoothedClearanceOffset;
			const float RateMultiplier = bRising ? 2.5f : 1.0f;
			const float Follow = BodyHeightInterpSpeed > 0.f
			    ? 1.f - FMath::Exp(-BodyHeightInterpSpeed * RateMultiplier * DeltaTime)
			    : 1.f;
			const float DesiredHeight = FMath::Lerp(Grounding.SmoothedClearanceOffset, TargetClearance, Follow);
			const float MaxStep = MaxBodyHeightSpeed * RateMultiplier * DeltaTime;
			Grounding.SmoothedClearanceOffset += FMath::Clamp(DesiredHeight - Grounding.SmoothedClearanceOffset, -MaxStep, MaxStep);
		}

		AppliedRotation = TargetBodyRotation;
		AppliedPivotOffset = Grounding.SmoothedPivotOffset;
		AppliedClearanceOffset = Grounding.SmoothedClearanceOffset * EffectiveBodyWeight;
		OutBodySolveWeight = EffectiveBodyWeight;

		if (Grounding.bDetaching)
		{
			// Cross-blend smoothly from any outgoing detach pose on mid-detach plane re-acquisition.
			Grounding.DetachElapsedTime = FMath::Min(Grounding.DetachElapsedTime + DeltaTime, BodyDetachBlendTime);
			const float DetachWeight = BodyDetachBlendTime > 0.f
			    ? 1.f - FMath::SmoothStep(0.f, 1.f, Grounding.DetachElapsedTime / BodyDetachBlendTime)
			    : 0.f;
			const FQuat OutgoingRot = FQuat::Slerp(FQuat::Identity, Grounding.DetachRotation, DetachWeight);
			const float OutgoingClearance = Grounding.DetachClearanceOffset * DetachWeight;
			AppliedRotation = FQuat::Slerp(OutgoingRot, AppliedRotation, AttachWeight).GetNormalized();
			AppliedPivotOffset = FMath::Lerp(Grounding.DetachPivotOffset, AppliedPivotOffset, AttachWeight);
			AppliedClearanceOffset = FMath::Lerp(OutgoingClearance, AppliedClearanceOffset, AttachWeight);
			OutBodySolveWeight = FMath::Max(OutBodySolveWeight, DetachWeight * (1.f - AttachWeight));
			if (AttachWeight >= 1.f)
			{
				Grounding.ResetDetach();
			}
		}

		Grounding.LastAppliedRotation = AppliedRotation;
		Grounding.LastAppliedPivotOffset = AppliedPivotOffset;
		Grounding.LastAppliedClearanceOffset = AppliedClearanceOffset;
		const float EffectiveVisualMagnitude = FMath::Max(SlopeWeight,
		    AppliedClearanceOffset > UE_KINDA_SMALL_NUMBER ? 1.f : 0.f);
		Grounding.LastAppliedBlendWeight = EffectiveBodyWeight * EffectiveVisualMagnitude;
	}
	else
	{
		if (Grounding.bWasAligned)
		{
			const bool bShouldSmoothDetach = BodyDetachBlendTime > 0.f &&
			    (bAlphaRelevant || Grounding.LastAppliedBlendWeight >= AbruptBodyDropThreshold);
			if (bShouldSmoothDetach)
			{
				Grounding.DetachRotation = Grounding.LastAppliedRotation;
				Grounding.DetachPivotOffset = Grounding.LastAppliedPivotOffset;
				Grounding.DetachClearanceOffset = Grounding.LastAppliedClearanceOffset;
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
			Grounding.SmoothedClearanceOffset = 0.f;
			Grounding.SmoothedPivotOffset = 0.f;
			Grounding.HeadClearanceRaise = 0.f;
			for (FBodyProbe& Probe : BodyProbes)
			{
				Probe.SmoothedClearanceRaise = 0.f;
			}
			return;
		}

		Grounding.DetachElapsedTime = FMath::Min(Grounding.DetachElapsedTime + DeltaTime, BodyDetachBlendTime);
		const float DetachWeight = BodyDetachBlendTime > 0.f
		    ? 1.f - FMath::SmoothStep(0.f, 1.f, Grounding.DetachElapsedTime / BodyDetachBlendTime)
		    : 0.f;
		if (DetachWeight <= 0.f)
		{
			Grounding.ResetDetach();
			Grounding.LastAppliedBlendWeight = 0.f;
			Grounding.SmoothedClearanceOffset = 0.f;
			Grounding.SmoothedPivotOffset = 0.f;
			Grounding.HeadClearanceRaise = 0.f;
			for (FBodyProbe& Probe : BodyProbes)
			{
				Probe.SmoothedClearanceRaise = 0.f;
			}
			return;
		}

		AppliedRotation = FQuat::Slerp(FQuat::Identity, Grounding.DetachRotation, DetachWeight).GetNormalized();
		AppliedPivotOffset = Grounding.DetachPivotOffset;
		AppliedClearanceOffset = Grounding.DetachClearanceOffset * DetachWeight;
		OutBodySolveWeight = DetachWeight;
	}

	OutAppliedRotation = AppliedRotation;
	const FVector FinalPivotWorld = RootWorld + Up * AppliedPivotOffset;
	const FVector FinalLiftWorld = Up * AppliedClearanceOffset;
	const FQuat WorldToCompRot = ComponentToWorld.GetRotation().Inverse();
	const FQuat CompSpaceRotDelta = (WorldToCompRot * AppliedRotation * ComponentToWorld.GetRotation()).GetNormalized();

	for (const FCompactPoseBoneIndex DescendantIdx : SolverState->PelvisDescendants)
	{
		const FTransform& RawCS = Input.Pose.GetComponentSpaceTransform(DescendantIdx);
		const FVector WorldPoint = ComponentToWorld.TransformPosition(RawCS.GetLocation());
		const FVector AlignedWorldPoint = FinalPivotWorld + AppliedRotation.RotateVector(WorldPoint - FinalPivotWorld) + FinalLiftWorld;
		FTransform AdaptedCS = RawCS;
		AdaptedCS.SetLocation(ComponentToWorld.InverseTransformPosition(AlignedWorldPoint));
		AdaptedCS.SetRotation((CompSpaceRotDelta * RawCS.GetRotation()).GetNormalized());
		Working.Pose.SetComponentSpaceTransform(DescendantIdx, AdaptedCS);
	}
}

void FAnimNode_GetUpFullBodyIK::SetLimbPBIKGoal(FComponentSpacePoseContext& Working, const FLimbState& Limb,
    const FBoneReference& Bone, int32 Effector)
{
	const FBoneContainer& Bones = Working.Pose.GetPose().GetBoneContainer();
	const FCompactPoseBoneIndex EndIndex = Bone.GetCompactPoseIndex(Bones);
	const FTransform& InputCS = Working.Pose.GetComponentSpaceTransform(EndIndex);

	PBIK::FEffectorSettings EffectorSettings;
	EffectorSettings.PositionAlpha = 0.f;
	EffectorSettings.RotationAlpha = 0.f;
	EffectorSettings.StrengthAlpha = 0.f;
	EffectorSettings.PullChainAlpha = 0.f;

	FVector GoalLocation = InputCS.GetLocation();
	FQuat GoalRotation = InputCS.GetRotation();

	if (Limb.GoalSnapshot.bValid && Limb.GoalSnapshot.EffectiveWeight > UE_KINDA_SMALL_NUMBER)
	{
		GoalLocation = Limb.GoalSnapshot.EndCS.GetLocation();
		GoalRotation = Limb.GoalSnapshot.EndCS.GetRotation();
		EffectorSettings.PositionAlpha = 1.f;
		EffectorSettings.StrengthAlpha = Limb.GoalSnapshot.EffectiveWeight;
		EffectorSettings.PullChainAlpha = LimbPullChainAlpha * Limb.GoalSnapshot.EffectiveWeight;
		EffectorSettings.RotationAlpha = Limb.GoalSnapshot.EndRotationAlpha;
	}

	SolverState->Solver.SetEffectorGoal(Effector, GoalLocation, GoalRotation, EffectorSettings);
}

void FAnimNode_GetUpFullBodyIK::SolveFullBody(FComponentSpacePoseContext& Input, FComponentSpacePoseContext& Working,
    float BodySolveWeight, TArray<FBoneTransform>& OutBoneTransforms)
{
	const TArray<FGetUpFullBodySolverState::FSolverBoneEntry>& SolverBones = SolverState->SolverBones;
	const bool bRunPBIK = bUseFullBodySolver && FAnimWeight::IsRelevant(BodySolveWeight);

	if (!bRunPBIK)
	{
		BuildOutput(Working, BodySolveWeight, false, OutBoneTransforms);
		return;
	}

	// Cache aligned local transforms for the compact solver subset once (avoids cloning the full pose).
	CachedBaseLocals.SetNum(SolverBones.Num(), EAllowShrinking::No);
	for (int32 SolverIdx = 0; SolverIdx < SolverBones.Num(); ++SolverIdx)
	{
		const FGetUpFullBodySolverState::FSolverBoneEntry& Entry = SolverBones[SolverIdx];
		const FTransform& BoneCS = Working.Pose.GetComponentSpaceTransform(Entry.CompactIndex);
		const FTransform ParentCS = Entry.ParentCompactIndex.IsValid()
		    ? Working.Pose.GetComponentSpaceTransform(Entry.ParentCompactIndex)
		    : FTransform::Identity;
		CachedBaseLocals[SolverIdx] = BoneCS.GetRelativeTransform(ParentCS);
	}

	FPBIKSolver& Solver = SolverState->Solver;

	// Seed PBIK from the aligned pose, using analytical two-bone solutions for active limbs to preserve bend planes.
	for (int32 SolverIdx = 0; SolverIdx < SolverBones.Num(); ++SolverIdx)
	{
		const FGetUpFullBodySolverState::FSolverBoneEntry& Entry = SolverBones[SolverIdx];
		FTransform SeedCS = Working.Pose.GetComponentSpaceTransform(Entry.CompactIndex);
		const ELimbSlot Slot = static_cast<ELimbSlot>(Entry.LimbSlotRaw);
		if (const FLimbGoalSnapshot* Goal = FindLimbGoal(Slot))
		{
			if (Entry.CompactIndex == Goal->UpperIndex)
			{
				SeedCS = Goal->UpperCS;
			}
			else if (Entry.CompactIndex == Goal->MidIndex)
			{
				SeedCS = Goal->MidCS;
			}
			else if (Entry.CompactIndex == Goal->EndIndex)
			{
				SeedCS = Goal->EndCS;
			}
		}
		Solver.SetBoneTransform(Entry.SolverIndex, SeedCS);

		if (PBIK::FBoneSettings* BoneSettings = Solver.GetBoneSettings(Entry.SolverIndex))
		{
			if (Entry.bIsSpineBone)
			{
				BoneSettings->RotationStiffness = SpineStiffness;
			}
			else if (Entry.bIsClavicleBone)
			{
				BoneSettings->RotationStiffness = FMath::Clamp(SpineStiffness + 0.1f, 0.f, 0.95f);
			}
		}
	}

	SetLimbPBIKGoal(Working, LeftHandState, LeftHand, SolverState->LeftHandEffector);
	SetLimbPBIKGoal(Working, RightHandState, RightHand, SolverState->RightHandEffector);
	SetLimbPBIKGoal(Working, LeftFootState, LeftFoot, SolverState->LeftFootEffector);
	SetLimbPBIKGoal(Working, RightFootState, RightFoot, SolverState->RightFootEffector);

	// Smoothly ramp body probe and head clearance effectors so PBIK never pops on/off in a single frame.
	const FBoneContainer& Bones = Input.Pose.GetPose().GetBoneContainer();
	const FTransform& ComponentToWorld = Input.AnimInstanceProxy->GetComponentTransform();
	const FVector Up = -TraceDirection.GetSafeNormal();
	if (Up.IsNearlyZero())
	{
		BuildOutput(Working, BodySolveWeight, false, OutBoneTransforms);
		return;
	}
	const float ClearanceDeltaTime = SolverState->LastClearanceUpdate == AnimationUpdateCounter ? 0.f : UpdateDeltaTime;
	SolverState->LastClearanceUpdate = AnimationUpdateCounter;
	const float ClearanceFollow = ClearanceBlendSpeed > 0.f
	    ? 1.f - FMath::Exp(-ClearanceBlendSpeed * ClearanceDeltaTime)
	    : 1.f;

	const auto UpdateClearanceEffector = [&](int32 Effector, const FBoneReference& BoneRef, const FVector& SurfacePoint,
	                                         const FVector& SurfaceNormal, float Margin, bool bHasSurface,
	                                         bool bAllowEffector, float& InOutSmoothedRaise)
	{
		if (Effector == INDEX_NONE || !BoneRef.IsValidToEvaluate(Bones))
		{
			return;
		}
		const FCompactPoseBoneIndex BoneIdx = BoneRef.GetCompactPoseIndex(Bones);
		const FTransform& BoneCS = Working.Pose.GetComponentSpaceTransform(BoneIdx);
		const FVector BoneWorld = ComponentToWorld.TransformPosition(BoneCS.GetLocation());

		float DesiredRaise = 0.f;
		if (bAllowEffector && bHasSurface && Grounding.SlopeWeight > UE_KINDA_SMALL_NUMBER)
		{
			const double PenetrationDepth = Margin - FVector::DotProduct(BoneWorld - SurfacePoint, SurfaceNormal);
			const double NormalDotUp = FMath::Max(0.2, FVector::DotProduct(SurfaceNormal, Up));
			DesiredRaise = FMath::Clamp(static_cast<float>(PenetrationDepth / NormalDotUp), 0.f, MaxBodyHeightCorrection);
		}
		InOutSmoothedRaise = FMath::Lerp(InOutSmoothedRaise, DesiredRaise, ClearanceFollow);

		const float SmoothStrength = bAllowEffector
		    ? FMath::SmoothStep(0.f, ClearanceRampDistance, InOutSmoothedRaise) * BodySolveWeight * Grounding.SlopeWeight
		    : 0.f;
		PBIK::FEffectorSettings ClearanceSettings;
		ClearanceSettings.PositionAlpha = 1.f;
		ClearanceSettings.RotationAlpha = 0.f;
		ClearanceSettings.StrengthAlpha = SmoothStrength;
		ClearanceSettings.PullChainAlpha = 0.f;

		const FVector GoalCS = ComponentToWorld.InverseTransformPosition(BoneWorld + Up * InOutSmoothedRaise);
		Solver.SetEffectorGoal(Effector, GoalCS, BoneCS.GetRotation(), ClearanceSettings);
	};

	for (int32 ProbeIdx = 0; ProbeIdx < BodyProbes.Num(); ++ProbeIdx)
	{
		FBodyProbe& Probe = BodyProbes[ProbeIdx];
		const ELimbSlot ProbeSlot = SolverState->ProbeLimbSlots.IsValidIndex(ProbeIdx)
		    ? static_cast<ELimbSlot>(SolverState->ProbeLimbSlots[ProbeIdx])
		    : ELimbSlot::None;
		// Keep disabled limbs (e.g. legs when external FootPlacement is used) free of PBIK clearance pulls.
		const bool bAllowProbeEffector = ProbeSlot == ELimbSlot::None ||
		    FAnimWeight::IsRelevant(GetLimbEffectiveWeight(ProbeSlot));
		UpdateClearanceEffector(Probe.Effector, Probe.Bone,
		    Probe.bHit ? Probe.Point : Grounding.PlanePoint,
		    Probe.bHit ? Probe.Normal : Grounding.PlaneNormal,
		    BodyClearance, Probe.bHit || Grounding.bHasPlane, bAllowProbeEffector, Probe.SmoothedClearanceRaise);
	}
	UpdateClearanceEffector(SolverState->HeadEffector, HeadBone,
	    HeadProbe.bHit ? HeadProbe.Point : Grounding.PlanePoint,
	    HeadProbe.bHit ? HeadProbe.Normal : Grounding.PlaneNormal,
	    HeadClearance, HeadProbe.bHit || Grounding.bHasPlane, true, Grounding.HeadClearanceRaise);

	FPBIKSolverSettings SolverSettings;
	SolverSettings.Iterations = SolverIterations;
	SolverSettings.bAllowStretch = false;
	SolverSettings.RootBehavior = EPBIKRootBehavior::PinToInput;
	Solver.Solve(SolverSettings);

	BuildOutput(Working, BodySolveWeight, true, OutBoneTransforms);
}

float FAnimNode_GetUpFullBodyIK::GetLimbEffectiveWeight(ELimbSlot Slot) const
{
	switch (Slot)
	{
	case ELimbSlot::LeftHand:
		return LeftHandState.GoalSnapshot.bValid ? LeftHandState.GoalSnapshot.EffectiveWeight : 0.f;
	case ELimbSlot::RightHand:
		return RightHandState.GoalSnapshot.bValid ? RightHandState.GoalSnapshot.EffectiveWeight : 0.f;
	case ELimbSlot::LeftFoot:
		return LeftFootState.GoalSnapshot.bValid ? LeftFootState.GoalSnapshot.EffectiveWeight : 0.f;
	case ELimbSlot::RightFoot:
		return RightFootState.GoalSnapshot.bValid ? RightFootState.GoalSnapshot.EffectiveWeight : 0.f;
	default:
		return 0.f;
	}
}

const FAnimNode_GetUpFullBodyIK::FLimbGoalSnapshot* FAnimNode_GetUpFullBodyIK::FindLimbGoal(ELimbSlot Slot) const
{
	switch (Slot)
	{
	case ELimbSlot::LeftHand:
		return LeftHandState.GoalSnapshot.bValid ? &LeftHandState.GoalSnapshot : nullptr;
	case ELimbSlot::RightHand:
		return RightHandState.GoalSnapshot.bValid ? &RightHandState.GoalSnapshot : nullptr;
	case ELimbSlot::LeftFoot:
		return LeftFootState.GoalSnapshot.bValid ? &LeftFootState.GoalSnapshot : nullptr;
	case ELimbSlot::RightFoot:
		return RightFootState.GoalSnapshot.bValid ? &RightFootState.GoalSnapshot : nullptr;
	default:
		return nullptr;
	}
}

void FAnimNode_GetUpFullBodyIK::BuildOutput(FComponentSpacePoseContext& Working, float BodySolveWeight,
    bool bUsedPBIK, TArray<FBoneTransform>& OutBoneTransforms)
{
	const TArray<FGetUpFullBodySolverState::FSolverBoneEntry>& SolverBones = SolverState->SolverBones;

	// Fast path when body grounding is inactive: emit only the 3-bone analytical limbs (matches TraversalHandIK).
	if (!bUsedPBIK && !FAnimWeight::IsRelevant(BodySolveWeight))
	{
		for (const FLimbState* Limb : {&LeftHandState, &RightHandState, &LeftFootState, &RightFootState})
		{
			if (!Limb->GoalSnapshot.bValid)
			{
				continue;
			}
			const FLimbGoalSnapshot& Goal = Limb->GoalSnapshot;
			OutBoneTransforms.Emplace(Goal.UpperIndex, Goal.UpperCS);
			OutBoneTransforms.Emplace(Goal.MidIndex, Goal.MidCS);
			OutBoneTransforms.Emplace(Goal.EndIndex, Goal.EndCS);
		}
		if (OutBoneTransforms.Num() > 1)
		{
			OutBoneTransforms.Sort(FCompareBoneTransformIndex());
		}
		return;
	}

	// Rigid slope alignment + analytical limbs (when bUseFullBodySolver is disabled).
	if (!bUsedPBIK)
	{
		OutBoneTransforms.Reserve(SolverBones.Num());
		TArray<FTransform>& ReconstructedCS = SolverState->ReconstructedCS;
		ReconstructedCS.SetNum(SolverBones.Num(), EAllowShrinking::No);

		for (int32 Idx = 0; Idx < SolverBones.Num(); ++Idx)
		{
			const FGetUpFullBodySolverState::FSolverBoneEntry& Entry = SolverBones[Idx];
			FTransform OutCS = Working.Pose.GetComponentSpaceTransform(Entry.CompactIndex);
			const ELimbSlot Slot = static_cast<ELimbSlot>(Entry.LimbSlotRaw);
			if (const FLimbGoalSnapshot* Goal = FindLimbGoal(Slot))
			{
				if (Entry.CompactIndex == Goal->UpperIndex)
				{
					OutCS = Goal->UpperCS;
				}
				else if (Entry.CompactIndex == Goal->MidIndex)
				{
					OutCS = Goal->MidCS;
				}
				else if (Entry.CompactIndex == Goal->EndIndex)
				{
					OutCS = Goal->EndCS;
				}
			}
			if (!OutCS.IsValid())
			{
				OutBoneTransforms.Reset();
				return;
			}
			ReconstructedCS[Idx] = OutCS;
			OutBoneTransforms.Emplace(Entry.CompactIndex, OutCS);
		}
		return;
	}

	// Compact PBIK reconstruction: emit only the solved hierarchy; unmodified children (fingers, twist bones)
	// naturally follow their solved parent in local space via FCSPose::LocalBlendCSBoneTransforms.
	FPBIKSolver& Solver = SolverState->Solver;
	TArray<FTransform>& ReconstructedCS = SolverState->ReconstructedCS;
	ReconstructedCS.SetNum(SolverBones.Num(), EAllowShrinking::No);
	OutBoneTransforms.Reserve(SolverBones.Num());

	for (int32 Idx = 0; Idx < SolverBones.Num(); ++Idx)
	{
		const FGetUpFullBodySolverState::FSolverBoneEntry& Entry = SolverBones[Idx];
		const FTransform& BaseLocal = CachedBaseLocals[Idx];
		const FTransform OutParentCS = Entry.ParentSolverIndex != INDEX_NONE
		    ? ReconstructedCS[Entry.ParentSolverIndex]
		    : (Entry.ParentCompactIndex.IsValid()
		          ? Working.Pose.GetComponentSpaceTransform(Entry.ParentCompactIndex)
		          : FTransform::Identity);

		FTransform SolvedCS;
		Solver.GetBoneGlobalTransform(Entry.SolverIndex, SolvedCS);
		FTransform SolvedParentCS = OutParentCS;
		if (Entry.ParentSolverIndex != INDEX_NONE)
		{
			Solver.GetBoneGlobalTransform(Entry.ParentSolverIndex, SolvedParentCS);
		}
		FTransform Local = SolvedCS.GetRelativeTransform(SolvedParentCS);

		const ELimbSlot Slot = static_cast<ELimbSlot>(Entry.LimbSlotRaw);
		if (Slot != ELimbSlot::None)
		{
			const float LimbWeight = GetLimbEffectiveWeight(Slot);
			if (LimbWeight <= UE_KINDA_SMALL_NUMBER)
			{
				// Keep disabled limbs rigidly attached to their parent in local space (zero unwanted deformation).
				Local = BaseLocal;
			}
			else
			{
				// Guarantee C1 continuity near zero even when upstream clavicle/spine moved.
				const float ContinuityAlpha = FMath::SmoothStep(0.f, LimbSmoothBlendFloor, LimbWeight);
				if (ContinuityAlpha < 1.f)
				{
					Local.BlendWith(BaseLocal, 1.f - ContinuityAlpha);
				}
			}
		}
		else
		{
			// Rigid slope grounding already carries BodySolveWeight; blend only PBIK torso deformation here.
			if (BodySolveWeight < 1.f)
			{
				Local.BlendWith(BaseLocal, 1.f - BodySolveWeight);
			}
		}

		const FTransform FinalCS = Local * OutParentCS;
		if (!FinalCS.IsValid())
		{
			OutBoneTransforms.Reset();
			Solver.Reset();
			return;
		}
		ReconstructedCS[Idx] = FinalCS;
		OutBoneTransforms.Emplace(Entry.CompactIndex, FinalCS);
	}
}

void FAnimNode_GetUpFullBodyIK::DrawGroundDebug(FComponentSpacePoseContext& Output) const
{
#if ENABLE_ANIM_DRAW_DEBUG
	FAnimInstanceProxy& Proxy = *Output.AnimInstanceProxy;
	const auto DrawSingleProbe = [&](const FBodyProbe& Probe, const FColor& HitColor)
	{
		if (DebugDrawLevel >= 2 && Probe.bProbed)
		{
			Proxy.AnimDrawDebugLine(Probe.Start, Probe.End, Probe.bHit ? HitColor : FColor::Red);
		}
		if (DebugDrawLevel >= 2 && Probe.bHit)
		{
			Proxy.AnimDrawDebugSphere(Probe.Point, BodyTraceRadius, 12, HitColor);
			Proxy.AnimDrawDebugDirectionalArrow(Probe.Point, Probe.Point + Probe.Normal * GroundDebugNormalLength,
			    GroundDebugArrowSize, HitColor);
		}
	};
	for (const FBodyProbe& Probe : BodyProbes)
	{
		DrawSingleProbe(Probe, FColor::Yellow);
	}
	DrawSingleProbe(HeadProbe, FColor::Cyan);
	DrawSingleProbe(PelvisProbe, FColor::Orange);
	if (Grounding.bHasPlane || Grounding.bDetaching)
	{
		Proxy.AnimDrawDebugDirectionalArrow(Grounding.PlanePoint,
		    Grounding.PlanePoint + Grounding.SmoothedNormal * GroundDebugPlaneNormalLength,
		    GroundDebugPlaneArrowSize, Grounding.bDetaching ? FColor::Orange : FColor::Blue);
		Proxy.AnimDrawDebugInWorldMessage(
		    FString::Printf(TEXT("GetUp Body %.0f%% Slope %.0f%% Pivot %.1f Clear %.1f%s"),
		        BodyAlphaState.EffectiveAlpha * 100.f, Grounding.SlopeWeight * 100.f,
		        Grounding.SmoothedPivotOffset, Grounding.SmoothedClearanceOffset,
		        Grounding.bDetaching ? TEXT(" [Detaching]") : TEXT("")),
		    Grounding.PlanePoint, FColor::Yellow, 1.f);
	}
#endif
}
