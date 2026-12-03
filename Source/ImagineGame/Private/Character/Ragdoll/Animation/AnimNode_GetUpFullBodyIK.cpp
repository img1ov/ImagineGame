#include "Character/Ragdoll/Animation/AnimNode_GetUpFullBodyIK.h"
#include "Character/Ragdoll/IMGRagdollDebug.h"

#include "Animation/AnimInstance.h"
#include "Animation/AnimInstanceProxy.h"
#include "CollisionQueryParams.h"
#include "CollisionShape.h"
#include "Components/PrimitiveComponent.h"
#include "Components/SkeletalMeshComponent.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "TwoBoneIK.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(AnimNode_GetUpFullBodyIK)

namespace
{
constexpr double SampleMaxAge = 0.15;
constexpr double ContactMissGracePeriod = 0.10;
constexpr double UnrestrictedHeightUpdateDuration = 0.10;
constexpr double MaxContactHeightSpeed = 60.0;
constexpr float AbruptAlphaDropThreshold = 0.05f;
constexpr double MaxKneePoleBiasDeg = 20.0;
constexpr double MinKneeUpwardDotForBias = 0.15;
constexpr float FootAlignMinUprightDot = 0.35f;
constexpr float FootAlignFullUprightDot = 0.75f;

bool IsAlphaModifierValid(const FInputScaleBiasClamp& Modifier)
{
	return FMath::IsFinite(Modifier.Scale) && FMath::IsFinite(Modifier.Bias) &&
	    (!Modifier.bMapRange || (FMath::IsFinite(Modifier.InRange.Min) && FMath::IsFinite(Modifier.InRange.Max) &&
	        FMath::IsFinite(Modifier.OutRange.Min) && FMath::IsFinite(Modifier.OutRange.Max))) &&
	    (!Modifier.bClampResult || (FMath::IsFinite(Modifier.ClampMin) && FMath::IsFinite(Modifier.ClampMax) &&
	        Modifier.ClampMin <= Modifier.ClampMax)) &&
	    (!Modifier.bInterpResult || (FMath::IsFinite(Modifier.InterpSpeedIncreasing) && Modifier.InterpSpeedIncreasing >= 0.f &&
	        FMath::IsFinite(Modifier.InterpSpeedDecreasing) && Modifier.InterpSpeedDecreasing >= 0.f));
}

TOptional<FVector> ResolveContactOffsetLocal(const USkeletalMeshComponent& Mesh, const FBoneReference& BoneRef, FName Socket)
{
	const int32 BoneIndex = Mesh.GetBoneIndex(BoneRef.BoneName);
	if (BoneIndex == INDEX_NONE)
	{
		return {};
	}
	if (Socket.IsNone())
	{
		return FVector::ZeroVector;
	}
	FTransform SocketOffset;
	int32 SocketBoneIndex = INDEX_NONE;
	if (!Mesh.GetSocketInfoByName(Socket, SocketOffset, SocketBoneIndex) || SocketBoneIndex != BoneIndex ||
	    !SocketOffset.IsValid())
	{
		return {};
	}
	return SocketOffset.GetLocation();
}

void IgnoreAttachedActors(const AActor& Owner, FCollisionQueryParams& Params)
{
	Owner.ForEachAttachedActors([&Params](AActor* Attached)
	{
		if (IsValid(Attached))
		{
			Params.AddIgnoredActor(Attached);
			IgnoreAttachedActors(*Attached, Params);
		}
		return true;
	});
}
} // namespace

FAnimNode_GetUpFullBodyIK::FAnimNode_GetUpFullBodyIK()
{
	LeftHand.BoneName = TEXT("hand_l");
	RightHand.BoneName = TEXT("hand_r");
	PelvisBone.BoneName = TEXT("pelvis");
	HeadBone.BoneName = TEXT("head");
	LeftFoot.BoneName = TEXT("foot_l");
	RightFoot.BoneName = TEXT("foot_r");

	GroundProbeBones.Reserve(6);
	for (const TCHAR* ProbeBoneName : {
	         TEXT("clavicle_l"), TEXT("clavicle_r"),
	         TEXT("thigh_l"), TEXT("thigh_r"),
	         TEXT("calf_l"), TEXT("calf_r")})
	{
		FBoneReference& ProbeRef = GroundProbeBones.AddDefaulted_GetRef();
		ProbeRef.BoneName = ProbeBoneName;
	}
}

bool FAnimNode_GetUpFullBodyIK::FContactSettings::IsValid() const
{
	return FMath::IsFinite(TraceUp) && TraceUp > 0.f &&
	    FMath::IsFinite(TraceDown) && TraceDown > 0.f &&
	    FMath::IsFinite(Radius) && Radius >= 0.f &&
	    FMath::IsFinite(MaxCorrection) && MaxCorrection > 0.f &&
	    FMath::IsFinite(MaxFootCorrection) && MaxFootCorrection > 0.f &&
	    FMath::IsFinite(BreakDistance) && BreakDistance >= MaxCorrection &&
	    FMath::IsFinite(MinNormalDot) && MinNormalDot >= 0.f && MinNormalDot <= 1.f &&
	    !Direction.ContainsNaN() && Direction.IsNormalized() &&
	    Channel >= 0 && Channel < ECC_MAX;
}

bool FAnimNode_GetUpFullBodyIK::FContactSettings::operator==(const FContactSettings& Other) const
{
	return TraceUp == Other.TraceUp && TraceDown == Other.TraceDown && Radius == Other.Radius &&
	    MaxCorrection == Other.MaxCorrection && MaxFootCorrection == Other.MaxFootCorrection &&
	    BreakDistance == Other.BreakDistance &&
	    MinNormalDot == Other.MinNormalDot && Direction == Other.Direction &&
	    Channel == Other.Channel && bComplex == Other.bComplex;
}

FAnimNode_GetUpFullBodyIK::FContactSettings FAnimNode_GetUpFullBodyIK::MakeContactSettings() const
{
	const float ClampedBreakDistance = FMath::IsFinite(ContactBreakDistance)
	    ? FMath::Max(ContactBreakDistance, MaxHandCorrectionDistance)
	    : ContactBreakDistance;
	return {
	    TraceUpDistance, TraceDownDistance, VerticalTraceRadius, MaxHandCorrectionDistance,
	    MaxFootCorrectionDistance, ClampedBreakDistance, MinSupportNormalDot, TraceDirection.GetSafeNormal(),
	    TraceChannel.GetValue(), bTraceComplex
	};
}

void FAnimNode_GetUpFullBodyIK::Reset()
{
	const FVector SafeUp = -TraceDirection.GetSafeNormal();
	Grounding.Reset(SafeUp.IsNearlyZero() ? FVector::UpVector : SafeUp);
	BodyAlphaState.Reset();
	FootAlphaState.Reset();
	BodyAlphaScaleBiasClamp.Reinitialize();
	FootAlphaScaleBiasClamp.Reinitialize();
	LeftAlphaScaleBiasClamp.Reinitialize();
	RightAlphaScaleBiasClamp.Reinitialize();
	LeftHandState = FLimbState();
	RightHandState = FLimbState();
	LeftFootState = FLimbState();
	RightFootState = FLimbState();
	for (FBodyProbe& Probe : BodyProbes)
	{
		Probe.ResetRuntime();
	}
	SourceMesh.Reset();
	SourceAnimInstance.Reset();
	SourceMeshAsset.Reset();
	CachedContactSettings = FContactSettings();
	LastPreUpdateTime = -1.0;
	LastPreUpdateAnimationCounter = AnimationUpdateCounter;
	bDebugObserving = false;
}

void FAnimNode_GetUpFullBodyIK::Initialize_AnyThread(const FAnimationInitializeContext& Context)
{
	FAnimNode_SkeletalControlBase::Initialize_AnyThread(Context);
	AnimationUpdateCounter = 0;
	Reset();
	UpdateCounter.Reset();
	UpdateDeltaTime = 0.f;
}

void FAnimNode_GetUpFullBodyIK::UpdateInternal(const FAnimationUpdateContext& Context)
{
	FAnimNode_SkeletalControlBase::UpdateInternal(Context);
	const FGraphTraversalCounter& CurrentCounter = Context.AnimInstanceProxy->GetUpdateCounter();
	if (!UpdateCounter.WasSynchronizedCounter(CurrentCounter))
	{
		const FVector SafeUp = -TraceDirection.GetSafeNormal();
		Grounding.Reset(SafeUp.IsNearlyZero() ? FVector::UpVector : SafeUp);
		LeftHandState.ResetContact();
		RightHandState.ResetContact();
		LeftFootState.ResetContact();
		RightFootState.ResetContact();
		BodyAlphaState.Reset();
		FootAlphaState.Reset();
		LeftHandState.LastAlphaUpdateCounter = MAX_uint64;
		RightHandState.LastAlphaUpdateCounter = MAX_uint64;
		BodyAlphaScaleBiasClamp.Reinitialize();
		FootAlphaScaleBiasClamp.Reinitialize();
		LeftAlphaScaleBiasClamp.Reinitialize();
		RightAlphaScaleBiasClamp.Reinitialize();
	}
	// Cached poses may evaluate the node more than once per frame; advance timers once per animation update.
	if (!UpdateCounter.IsSynchronized_Counter(CurrentCounter))
	{
		++AnimationUpdateCounter;
		UpdateDeltaTime = FMath::IsFinite(Context.GetDeltaTime()) ? FMath::Max(0.f, Context.GetDeltaTime()) : 0.f;
	}
	UpdateCounter.SynchronizeWith(CurrentCounter);
}

void FAnimNode_GetUpFullBodyIK::InitializeBoneReferences(const FBoneContainer& RequiredBones)
{
	InitializeAndValidateBoneRef(LeftHand, RequiredBones);
	InitializeAndValidateBoneRef(RightHand, RequiredBones);
	InitializeAndValidateBoneRef(PelvisBone, RequiredBones);
	InitializeAndValidateBoneRef(HeadBone, RequiredBones);
	InitializeAndValidateBoneRef(LeftFoot, RequiredBones);
	InitializeAndValidateBoneRef(RightFoot, RequiredBones);

	BodyProbes.SetNum(GroundProbeBones.Num());
	for (int32 Index = 0; Index < GroundProbeBones.Num(); ++Index)
	{
		FBodyProbe& Probe = BodyProbes[Index];
		if (Probe.Bone.BoneName != GroundProbeBones[Index].BoneName)
		{
			Probe = FBodyProbe();
			Grounding.bHasProbeAnchor = false;
			Grounding.bHasPlane = false;
		}
		Probe.Bone = GroundProbeBones[Index];
		InitializeAndValidateBoneRef(Probe.Bone, RequiredBones);
	}

	ReferenceStandingHeight = 90.f;
	if (PelvisBone.IsValidToEvaluate(RequiredBones) &&
	    LeftFoot.IsValidToEvaluate(RequiredBones) && RightFoot.IsValidToEvaluate(RequiredBones))
	{
		const auto ComputeRefPoseCS = [&RequiredBones](FCompactPoseBoneIndex Index)
		{
			FTransform CS = RequiredBones.GetRefPoseTransform(Index);
			for (FCompactPoseBoneIndex Parent = RequiredBones.GetParentBoneIndex(Index);
			     Parent.IsValid(); Parent = RequiredBones.GetParentBoneIndex(Parent))
			{
				CS *= RequiredBones.GetRefPoseTransform(Parent);
			}
			return CS;
		};
		const double PelvisRefZ = ComputeRefPoseCS(PelvisBone.GetCompactPoseIndex(RequiredBones)).GetLocation().Z;
		const double MeanFootRefZ = (ComputeRefPoseCS(LeftFoot.GetCompactPoseIndex(RequiredBones)).GetLocation().Z +
		    ComputeRefPoseCS(RightFoot.GetCompactPoseIndex(RequiredBones)).GetLocation().Z) * 0.5;
		ReferenceStandingHeight = FMath::Max(1.f, static_cast<float>(PelvisRefZ - MeanFootRefZ));
	}

	const FVector SafeUp = -TraceDirection.GetSafeNormal();
	Grounding.Reset(SafeUp.IsNearlyZero() ? FVector::UpVector : SafeUp);
	LeftHandState.ResetContact();
	RightHandState.ResetContact();
	LeftFootState.ResetContact();
	RightFootState.ResetContact();
	BodyAlphaState.Reset();
	FootAlphaState.Reset();
	LeftHandState.LastAlphaUpdateCounter = MAX_uint64;
	RightHandState.LastAlphaUpdateCounter = MAX_uint64;
	BodyAlphaScaleBiasClamp.Reinitialize();
	FootAlphaScaleBiasClamp.Reinitialize();
	LeftAlphaScaleBiasClamp.Reinitialize();
	RightAlphaScaleBiasClamp.Reinitialize();
}

bool FAnimNode_GetUpFullBodyIK::IsValidToEvaluate(const USkeleton* Skeleton, const FBoneContainer& RequiredBones)
{
	return PelvisBone.IsValidToEvaluate(RequiredBones) &&
	    LeftHand.IsValidToEvaluate(RequiredBones) && RightHand.IsValidToEvaluate(RequiredBones) &&
	    LeftFoot.IsValidToEvaluate(RequiredBones) && RightFoot.IsValidToEvaluate(RequiredBones);
}

void FAnimNode_GetUpFullBodyIK::PreUpdate(const UAnimInstance* InAnimInstance)
{
	const USkeletalMeshComponent* Mesh = InAnimInstance ? InAnimInstance->GetSkelMeshComponent() : nullptr;
	const UWorld* World = IsValid(Mesh) ? Mesh->GetWorld() : nullptr;
	const FContactSettings CurrentSettings = MakeContactSettings();
	if (!IsValid(InAnimInstance) || !World || !Mesh->IsRegistered() || Mesh->IsBeingDestroyed() ||
	    !IsValid(Mesh->GetSkeletalMeshAsset()) || World->GetNetMode() == NM_DedicatedServer ||
	    !CurrentSettings.IsValid() || !AreGroundingSettingsValid() ||
	    (GetLODThreshold() != INDEX_NONE && Mesh->GetPredictedLODLevel() > GetLODThreshold()))
	{
		Reset();
		return;
	}

	const double Now = World->GetTimeSeconds();
	if (!FMath::IsFinite(Now))
	{
		Reset();
		return;
	}

	const bool bSampleExpired = LastPreUpdateTime >= 0.0 &&
	    (Now < LastPreUpdateTime || Now - LastPreUpdateTime > SampleMaxAge);
	if (SourceMesh.Get() != Mesh || SourceAnimInstance.Get() != InAnimInstance ||
	    SourceMeshAsset.Get() != Mesh->GetSkeletalMeshAsset() ||
	    !(CurrentSettings == CachedContactSettings) || bSampleExpired)
	{
		Reset();
		SourceMesh = Mesh;
		SourceAnimInstance = InAnimInstance;
		SourceMeshAsset = Mesh->GetSkeletalMeshAsset();
		CachedContactSettings = CurrentSettings;
	}
	LastPreUpdateTime = Now;

	// PreUpdate runs on all nodes with HasPreUpdate() even in dormant AnimGraph branches;
	// gate on AnimationUpdateCounter advancing so inactive branches and zero-alpha nodes stop probing and debug draw.
	const bool bWasUpdated = AnimationUpdateCounter != LastPreUpdateAnimationCounter;
	LastPreUpdateAnimationCounter = AnimationUpdateCounter;
	if (!bWasUpdated || !FMath::IsFinite(ActualAlpha) || !FAnimWeight::IsRelevant(ActualAlpha))
	{
		const FVector SafeUp = -CurrentSettings.Direction;
		Grounding.Reset(SafeUp);
		for (FBodyProbe& Probe : BodyProbes)
		{
			Probe.ResetRuntime();
		}
		LeftHandState.ResetContact();
		RightHandState.ResetContact();
		LeftFootState.ResetContact();
		RightFootState.ResetContact();
		LeftHandState.EffectiveAlpha = 0.f;
		RightHandState.EffectiveAlpha = 0.f;
		LeftFootState.EffectiveAlpha = 0.f;
		RightFootState.EffectiveAlpha = 0.f;
		BodyAlphaState.Reset();
		FootAlphaState.Reset();
		LeftHandState.LastAlphaUpdateCounter = MAX_uint64;
		RightHandState.LastAlphaUpdateCounter = MAX_uint64;
		return;
	}

#if IMG_RAGDOLL_DEBUG_ENABLED
	bDebugObserving = IMGRagdollDebug::IsObserving(Mesh->GetOwner());
#else
	bDebugObserving = false;
#endif

	const bool bBodyAlphaActive = FAnimWeight::IsRelevant(BodyAlphaState.EffectiveAlpha) ||
	    (BodyAlphaInputType == EAnimAlphaInputType::Float && FMath::IsFinite(BodyAlpha) && FAnimWeight::IsRelevant(BodyAlpha));
	const bool bShouldProbeBody = bBodyAlphaActive && !Grounding.bStandingComplete;
	const bool bShouldProbeLimbs = FAnimWeight::IsRelevant(FootAlphaState.EffectiveAlpha) ||
	    FAnimWeight::IsRelevant(LeftHandState.EffectiveAlpha) ||
	    FAnimWeight::IsRelevant(RightHandState.EffectiveAlpha) ||
	    LeftHandState.PreIKContactWorld.IsSet() || RightHandState.PreIKContactWorld.IsSet() ||
	    LeftFootState.PreIKContactWorld.IsSet() || RightFootState.PreIKContactWorld.IsSet();

	if (!bShouldProbeBody && !bShouldProbeLimbs)
	{
		Grounding.bHasProbeAnchor = false;
		Grounding.bHasPlane = false;
		for (FBodyProbe& Probe : BodyProbes)
		{
			Probe.bHit = false;
			Probe.bProbed = false;
		}
		return;
	}

	FCollisionQueryParams QueryParams(SCENE_QUERY_STAT(GetUpFullBodyContact), CurrentSettings.bComplex, Mesh->GetOwner());
	QueryParams.AddIgnoredComponent(Mesh);
	if (IsValid(Mesh->GetOwner()))
	{
		IgnoreAttachedActors(*Mesh->GetOwner(), QueryParams);
	}

	if (bShouldProbeBody)
	{
		ProbeGround(*Mesh, QueryParams, Now);
	}
	else
	{
		Grounding.bHasProbeAnchor = false;
		Grounding.bHasPlane = false;
		for (FBodyProbe& Probe : BodyProbes)
		{
			Probe.bHit = false;
			Probe.bProbed = false;
		}
	}

	UpdateLimbContact(LeftHandState, *Mesh, LeftHand, LeftPalmSocket, QueryParams, Now, false);
	UpdateLimbContact(RightHandState, *Mesh, RightHand, RightPalmSocket, QueryParams, Now, false);
	UpdateLimbContact(LeftFootState, *Mesh, LeftFoot, LeftSoleSocket, QueryParams, Now, true);
	UpdateLimbContact(RightFootState, *Mesh, RightFoot, RightSoleSocket, QueryParams, Now, true);

	if (bDebugObserving && (bShouldProbeBody || bShouldProbeLimbs))
	{
		SubmitDebug(Mesh->GetOwner());
	}
}

void FAnimNode_GetUpFullBodyIK::UpdateLimbContact(FLimbState& Limb, const USkeletalMeshComponent& Mesh,
    const FBoneReference& Bone, FName Socket, const FCollisionQueryParams& Params, double Now, bool bFoot)
{
	TOptional<FVector> Offset = ResolveContactOffsetLocal(Mesh, Bone, Socket);
	FVector DerivedFootUpLocal = FVector::UpVector;
	if (bFoot && Offset.IsSet())
	{
		const FReferenceSkeleton& RefSkeleton = Mesh.GetSkeletalMeshAsset()->GetRefSkeleton();
		const int32 BoneIndex = RefSkeleton.FindBoneIndex(Bone.BoneName);
		if (BoneIndex != INDEX_NONE)
		{
			FTransform BoneRefCS = RefSkeleton.GetRefBonePose()[BoneIndex];
			for (int32 ParentIdx = RefSkeleton.GetParentIndex(BoneIndex); ParentIdx != INDEX_NONE;
			     ParentIdx = RefSkeleton.GetParentIndex(ParentIdx))
			{
				BoneRefCS *= RefSkeleton.GetRefBonePose()[ParentIdx];
			}
			DerivedFootUpLocal = BoneRefCS.InverseTransformVectorNoScale(FVector::UpVector).GetSafeNormal();
			if (DerivedFootUpLocal.IsNearlyZero())
			{
				DerivedFootUpLocal = FVector::UpVector;
			}
			if (Socket.IsNone())
			{
				const double RootRefZ = RefSkeleton.GetRefBonePose()[0].GetLocation().Z;
				Offset = BoneRefCS.InverseTransformVectorNoScale(
				    FVector(0.0, 0.0, RootRefZ - BoneRefCS.GetLocation().Z));
			}
		}
	}

	if (Limb.BoneName != Bone.BoneName || Limb.SocketName != Socket || Limb.ContactOffsetLocal != Offset)
	{
		Limb = FLimbState();
		Limb.ContactOffsetLocal = Offset;
		Limb.BoneName = Bone.BoneName;
		Limb.SocketName = Socket;
	}
	Limb.FootUpLocal = DerivedFootUpLocal;
	Limb.ContactTargetWorld.Reset();
	Limb.ProbeDebug = FProbeDebugData();

	if (!Limb.PreIKContactWorld.IsSet())
	{
		// Preserve detach recovery and alpha history when no sample was captured (e.g. alpha-zero frames).
		Limb.Contact.Reset();
		Limb.ResetPositionSmoothing();
		return;
	}

	const FVector SampleWorld = Limb.PreIKContactWorld.GetValue();
	Limb.PreIKContactWorld.Reset();
	if (!UpdateContact(Limb, *Mesh.GetWorld(), Params, SampleWorld, Now, bFoot))
	{
		Limb.ResetPositionSmoothing();
	}
}

bool FAnimNode_GetUpFullBodyIK::UpdateContact(FLimbState& Limb, const UWorld& World,
    const FCollisionQueryParams& Params, const FVector& ContactWorld, double Now, bool bFoot)
{
	FLimbContact& Contact = Limb.Contact;
	const FContactSettings& Settings = CachedContactSettings;
	const float MaxCorrection = bFoot ? Settings.MaxFootCorrection : Settings.MaxCorrection;
	const float BreakDistance = FMath::Max(Settings.BreakDistance, MaxCorrection);
	if (ContactWorld.ContainsNaN())
	{
		Contact.Reset();
		return false;
	}

	const auto IsUsableSurface = [&World, &Settings, &Params](const UPrimitiveComponent* Surface)
	{
		return IsValid(Surface) && Surface->IsRegistered() && !Surface->IsBeingDestroyed() &&
		    Surface->GetWorld() == &World && Surface->GetComponentTransform().IsValid() &&
		    Surface->IsQueryCollisionEnabled() &&
		    Surface->GetCollisionResponseToChannel(Settings.Channel) == ECR_Block &&
		    !Params.GetIgnoredComponents().Contains(Surface->GetUniqueID()) &&
		    (!Surface->GetOwner() || !Params.GetIgnoredSourceObjects().Contains(Surface->GetOwner()->GetUniqueID()));
	};

	const UPrimitiveComponent* PreviousSurface = Contact.Surface.Get();
	bool bHasPrevious = IsUsableSurface(PreviousSurface);
	const FVector PreviousTarget = bHasPrevious
	    ? PreviousSurface->GetComponentTransform().TransformPosition(Contact.PointLocal)
	    : FVector::ZeroVector;
	const double DeltaTime = Contact.LastUpdateTime >= 0.0 ? FMath::Max(0.0, Now - Contact.LastUpdateTime) : 0.0;
	Contact.LastUpdateTime = Now;

	// Unlike single-ledge traversal, a get-up/roll animation can release one contact and replant later.
	// Breaking releases the old tracked contact cleanly without permanently disabling future re-acquisition.
	if (bHasPrevious && FVector::DistSquared(PreviousTarget, ContactWorld) > FMath::Square(BreakDistance))
	{
		Contact.Reset();
		Limb.ResetPositionSmoothing();
		PreviousSurface = nullptr;
		bHasPrevious = false;
	}

	const FVector Start = ContactWorld - Settings.Direction * Settings.TraceUp;
	const FVector End = ContactWorld + Settings.Direction * Settings.TraceDown;
	Limb.ProbeDebug.bHasProbe = true;
	if (bDebugObserving)
	{
		Limb.ProbeDebug.Start = Start;
		Limb.ProbeDebug.End = End;
	}

	FHitResult Hit;
	const bool bHit = Settings.Radius > 0.f
	    ? World.SweepSingleByChannel(Hit, Start, End, FQuat::Identity, Settings.Channel,
	        FCollisionShape::MakeSphere(Settings.Radius), Params)
	    : World.LineTraceSingleByChannel(Hit, Start, End, Settings.Channel, Params);
	const UPrimitiveComponent* HitSurface = Hit.GetComponent();
	Limb.ProbeDebug.bBlockingHit = bHit;
	if (bDebugObserving && bHit)
	{
		Limb.ProbeDebug.HitPoint = Hit.ImpactPoint;
		Limb.ProbeDebug.HitNormal = Hit.ImpactNormal;
	}

	if (bHit && Hit.IsValidBlockingHit() && !Hit.bStartPenetrating && IsUsableSurface(HitSurface) &&
	    !Hit.ImpactPoint.ContainsNaN() && !Hit.ImpactNormal.ContainsNaN() &&
	    FVector::DotProduct(Hit.ImpactNormal, -Settings.Direction) >= Settings.MinNormalDot &&
	    FVector::DistSquared(Hit.ImpactPoint, ContactWorld) < FMath::Square(MaxCorrection))
	{
		const FTransform& SurfaceToWorld = HitSurface->GetComponentTransform();
		const bool bSameSurface = bHasPrevious && PreviousSurface == HitSurface;
		FVector Candidate = Hit.ImpactPoint;
		if (bSameSurface && Contact.StartTime >= 0.0 && Now - Contact.StartTime > UnrestrictedHeightUpdateDuration)
		{
			// Limit height step rate along the probe axis so micro-bumps never snap the limb.
			const double HeightDelta = FVector::DotProduct(Candidate - PreviousTarget, Settings.Direction);
			const double MaxStep = MaxContactHeightSpeed * DeltaTime;
			Candidate += Settings.Direction * (FMath::Clamp(HeightDelta, -MaxStep, MaxStep) - HeightDelta);
		}
		const FVector PointLocal = SurfaceToWorld.InverseTransformPosition(Candidate);
		const FVector NormalLocal = SurfaceToWorld.InverseTransformVectorNoScale(Hit.ImpactNormal).GetSafeNormal();
		if (!PointLocal.ContainsNaN() && !NormalLocal.IsNearlyZero() &&
		    FVector::DistSquared(Candidate, ContactWorld) < FMath::Square(MaxCorrection))
		{
			if (!bSameSurface)
			{
				Limb.ResetPositionSmoothing();
				Contact.StartTime = Now;
			}
			Contact.Surface = Hit.GetComponent();
			Contact.PointLocal = PointLocal;
			Contact.NormalLocal = NormalLocal;
			Contact.LastValidHitTime = Now;
			Limb.ContactTargetWorld = Candidate;
			Limb.ContactSurfaceToWorld = SurfaceToWorld;
			Limb.ProbeDebug.bAccepted = true;
			return true;
		}
	}

	// Only bridge an actual miss; an unsuitable blocking surface invalidates the prior contact immediately.
	if (!bHit && bHasPrevious && Now - Contact.LastValidHitTime <= ContactMissGracePeriod &&
	    FVector::DistSquared(PreviousTarget, ContactWorld) < FMath::Square(MaxCorrection))
	{
		const FTransform& SurfaceToWorld = PreviousSurface->GetComponentTransform();
		const FVector WorldNormal = SurfaceToWorld.TransformVectorNoScale(Contact.NormalLocal).GetSafeNormal();
		if (FVector::DotProduct(WorldNormal, -Settings.Direction) >= Settings.MinNormalDot)
		{
			Limb.ContactTargetWorld = PreviousTarget;
			Limb.ContactSurfaceToWorld = SurfaceToWorld;
			Limb.ProbeDebug.bReused = true;
			return true;
		}
	}

	Contact.Reset();
	return false;
}

float FAnimNode_GetUpFullBodyIK::EvaluateAlpha(const FComponentSpacePoseContext& Output, FAlphaState& State,
    EAnimAlphaInputType InputType, float InputAlpha, FName CurveName, const FInputScaleBias& ScaleBias,
    FInputScaleBiasClamp& ScaleBiasClamp)
{
	const FName ActiveCurveName = InputType == EAnimAlphaInputType::Curve ? CurveName : NAME_None;
	State.bInputChanged = State.AlphaInputType != InputType || State.AlphaCurveName != ActiveCurveName;
	if (State.bInputChanged)
	{
		State.EffectiveAlpha = 0.f;
		State.LastAlphaUpdateCounter = MAX_uint64;
		State.AlphaInputType = InputType;
		State.AlphaCurveName = ActiveCurveName;
		ScaleBiasClamp.Reinitialize();
	}

	const bool bFirstEvalThisUpdate = State.LastAlphaUpdateCounter != AnimationUpdateCounter;
	State.LastAlphaUpdateCounter = AnimationUpdateCounter;

	if (!IsSupportedAlphaInput(InputType) || !IsAlphaModifierValid(ScaleBiasClamp) ||
	    (InputType == EAnimAlphaInputType::Float && (!FMath::IsFinite(ScaleBias.Scale) || !FMath::IsFinite(ScaleBias.Bias))))
	{
		State.EffectiveAlpha = 0.f;
		ScaleBiasClamp.Reinitialize();
		return 0.f;
	}

	bool bHasInput = InputType == EAnimAlphaInputType::Float;
	const float RawValue = InputType == EAnimAlphaInputType::Curve
	    ? Output.Curve.Get(ActiveCurveName, bHasInput)
	    : InputAlpha;

	if (!bHasInput || !FMath::IsFinite(RawValue))
	{
		// Missing curve targets 0 without forcing ScaleBiasClamp.Reinitialize() so optional user interp still works.
		const float MissingFallback = ScaleBiasClamp.bInterpResult
		    ? ScaleBiasClamp.ApplyTo(0.f, bFirstEvalThisUpdate ? UpdateDeltaTime : 0.f)
		    : 0.f;
		State.EffectiveAlpha = FMath::IsFinite(MissingFallback) ? FMath::Clamp(MissingFallback, 0.f, 1.f) : 0.f;
		return State.EffectiveAlpha;
	}

	float Weight = ScaleBiasClamp.ApplyTo(RawValue, bFirstEvalThisUpdate ? UpdateDeltaTime : 0.f);
	if (FMath::IsFinite(Weight) && InputType == EAnimAlphaInputType::Float)
	{
		Weight = ScaleBias.ApplyTo(Weight);
	}
	if (FMath::IsFinite(Weight))
	{
		State.EffectiveAlpha = FMath::Clamp(Weight, 0.f, 1.f);
	}
	else
	{
		State.EffectiveAlpha = 0.f;
		ScaleBiasClamp.Reinitialize();
	}
	return State.EffectiveAlpha;
}

void FAnimNode_GetUpFullBodyIK::EvaluateRegionAlphas(const FComponentSpacePoseContext& Output)
{
	EvaluateAlpha(Output, BodyAlphaState, BodyAlphaInputType, BodyAlpha, BodyAlphaCurveName,
	    BodyAlphaScaleBias, BodyAlphaScaleBiasClamp);
	EvaluateAlpha(Output, FootAlphaState, FootAlphaInputType, FootAlpha, FootAlphaCurveName,
	    FootAlphaScaleBias, FootAlphaScaleBiasClamp);
	EvaluateAlpha(Output, LeftHandState, LeftAlphaInputType, LeftAlpha, LeftAlphaCurveName,
	    LeftAlphaScaleBias, LeftAlphaScaleBiasClamp);
	EvaluateAlpha(Output, RightHandState, RightAlphaInputType, RightAlpha, RightAlphaCurveName,
	    RightAlphaScaleBias, RightAlphaScaleBiasClamp);

	LeftFootState.EffectiveAlpha = FootAlphaState.EffectiveAlpha;
	RightFootState.EffectiveAlpha = FootAlphaState.EffectiveAlpha;
	LeftFootState.bInputChanged = FootAlphaState.bInputChanged;
	RightFootState.bInputChanged = FootAlphaState.bInputChanged;

	for (FLimbState* Limb : {&LeftHandState, &RightHandState, &LeftFootState, &RightFootState})
	{
		if (Limb->bInputChanged)
		{
			Limb->ResetContact();
		}
	}
	if (BodyAlphaState.bInputChanged)
	{
		const FVector SafeUp = -TraceDirection.GetSafeNormal();
		Grounding.Reset(SafeUp.IsNearlyZero() ? FVector::UpVector : SafeUp);
	}
}

FVector FAnimNode_GetUpFullBodyIK::InterpolateContactTarget(FLimbState& Limb, const FVector& ContactWorld,
    FVector& OutSmoothedNormalWorld, float& OutAttachWeight)
{
	const FTransform& SurfaceToWorld = Limb.ContactSurfaceToWorld;
	const FVector TargetLocal = SurfaceToWorld.InverseTransformPosition(Limb.ContactTargetWorld.GetValue());
	FVector TargetNormalLocal = Limb.Contact.NormalLocal.GetSafeNormal();
	if (TargetNormalLocal.IsNearlyZero())
	{
		TargetNormalLocal = FVector::UpVector;
	}

	if (!Limb.AttachStartLocal.IsSet())
	{
		Limb.AttachStartLocal = SurfaceToWorld.InverseTransformPosition(ContactWorld);
		Limb.SmoothedTargetLocal = TargetLocal;
		Limb.SmoothedNormalLocal = TargetNormalLocal;
		Limb.AttachElapsedTime = 0.f;
		// First valid evaluation starts at the live pre-IK contact point even when alpha is already 1.
		Limb.LastPositionUpdateCounter = AnimationUpdateCounter;
	}

	const float DeltaTime = Limb.LastPositionUpdateCounter != AnimationUpdateCounter ? UpdateDeltaTime : 0.f;
	Limb.LastPositionUpdateCounter = AnimationUpdateCounter;
	Limb.AttachElapsedTime = FMath::Min(Limb.AttachElapsedTime + DeltaTime, AttachBlendTime);

	if (TargetInterpSpeed <= 0.f)
	{
		Limb.SmoothedTargetLocal = TargetLocal;
		Limb.SmoothedNormalLocal = TargetNormalLocal;
	}
	else
	{
		// Damp only changes relative to the contacted surface; moving carrier motion applies in full.
		const float FollowAlpha = 1.f - FMath::Exp(-TargetInterpSpeed * DeltaTime);
		Limb.SmoothedTargetLocal = FMath::Lerp(Limb.SmoothedTargetLocal, TargetLocal, FollowAlpha);
		const FQuat NormalDelta = FQuat::FindBetweenNormals(Limb.SmoothedNormalLocal.GetSafeNormal(), TargetNormalLocal);
		Limb.SmoothedNormalLocal = FQuat::Slerp(FQuat::Identity, NormalDelta, FollowAlpha)
		                               .RotateVector(Limb.SmoothedNormalLocal)
		                               .GetSafeNormal();
		if (Limb.SmoothedNormalLocal.IsNearlyZero())
		{
			Limb.SmoothedNormalLocal = TargetNormalLocal;
		}
	}

	OutAttachWeight = AttachBlendTime > 0.f
	    ? FMath::SmoothStep(0.f, 1.f, Limb.AttachElapsedTime / AttachBlendTime)
	    : 1.f;
	OutSmoothedNormalWorld = SurfaceToWorld.TransformVectorNoScale(Limb.SmoothedNormalLocal).GetSafeNormal();
	return SurfaceToWorld.TransformPosition(
	    FMath::Lerp(Limb.AttachStartLocal.GetValue(), Limb.SmoothedTargetLocal, OutAttachWeight));
}

bool FAnimNode_GetUpFullBodyIK::SolveLimbTwoBoneIK(FLimbState& Limb, bool bIsFoot, const FTransform& ComponentToWorld,
    const FVector& ReferenceNormalWorld, const FVector& Sample, const FVector& ContactPointCS,
    FTransform& Upper, FTransform& Mid, FTransform& End)
{
	const FVector RootPos = Upper.GetLocation();
	const FVector JointPos = Mid.GetLocation();
	const FVector EndPos = End.GetLocation();
	const double UpperLength = FVector::Distance(RootPos, JointPos);
	const double LowerLength = FVector::Distance(JointPos, EndPos);
	const float MaxCorrection = bIsFoot ? MaxFootCorrectionDistance : MaxHandCorrectionDistance;
	if (!Limb.ContactTargetWorld.IsSet() || !Limb.ContactSurfaceToWorld.IsValid() ||
	    FVector::DistSquared(Sample, Limb.ContactTargetWorld.GetValue()) >= FMath::Square(MaxCorrection))
	{
		return false;
	}

	FVector SmoothedNormalWorld = ReferenceNormalWorld;
	float AttachWeight = 1.f;
	const FVector SmoothedWorld = InterpolateContactTarget(Limb, Sample, SmoothedNormalWorld, AttachWeight);
	if (SmoothedWorld.ContainsNaN() ||
	    FVector::DistSquared(Sample, SmoothedWorld) >= FMath::Square(MaxCorrection))
	{
		return false;
	}

	// Align hand orientation to local surface slope relative to the body-aligned reference normal (no double-tilt).
	FQuat TargetEndRotationCS = End.GetRotation();
	if (!bIsFoot && MaxHandSlopeAngle > 0.f && !ReferenceNormalWorld.IsNearlyZero() && !SmoothedNormalWorld.IsNearlyZero())
	{
		const FQuat SlopeDeltaWorld = FQuat::FindBetweenNormals(ReferenceNormalWorld, SmoothedNormalWorld);
		const double RawAngle = SlopeDeltaWorld.GetAngle();
		const double MaxAngleRad = FMath::DegreesToRadians(FMath::Clamp(MaxHandSlopeAngle, 0.f, 60.f));
		const double ClampRatio = RawAngle > UE_DOUBLE_SMALL_NUMBER ? FMath::Min(1.0, MaxAngleRad / RawAngle) : 1.0;
		const FQuat AppliedDeltaWorld = FQuat::Slerp(FQuat::Identity, SlopeDeltaWorld, ClampRatio * AttachWeight);
		const FQuat CompRot = ComponentToWorld.GetRotation();
		const FQuat DeltaCS = (CompRot.Inverse() * AppliedDeltaWorld * CompRot).GetNormalized();
		TargetEndRotationCS = (DeltaCS * TargetEndRotationCS).GetNormalized();
	}

	const FVector ContactTargetCS = ComponentToWorld.InverseTransformPosition(SmoothedWorld);
	const FVector ContactOffsetLocal = Limb.ContactOffsetLocal.Get(FVector::ZeroVector);
	const FVector EndTargetCS = (!bIsFoot && !ContactOffsetLocal.IsNearlyZero())
	    ? ContactTargetCS - TargetEndRotationCS.RotateVector(ContactOffsetLocal * End.GetScale3D())
	    : EndPos + (ContactTargetCS - ContactPointCS);
	const FVector TargetOffset = EndTargetCS - RootPos;
	if (TargetOffset.ContainsNaN() || TargetOffset.IsNearlyZero())
	{
		return false;
	}

	const FVector GoalDirection = TargetOffset.GetSafeNormal();
	const FVector RefDirection = (EndPos - RootPos).GetSafeNormal();
	FVector BendDirection = FVector::VectorPlaneProject(JointPos - RootPos, RefDirection).GetSafeNormal();
	if (!RefDirection.IsNearlyZero() && !BendDirection.IsNearlyZero())
	{
		BendDirection = FQuat::FindBetweenNormals(RefDirection, GoalDirection).RotateVector(BendDirection);
	}
	else
	{
		BendDirection = FVector::VectorPlaneProject(Upper.GetUnitAxis(EAxis::Y), GoalDirection).GetSafeNormal();
		if (BendDirection.IsNearlyZero())
		{
			FVector UnusedAxis;
			GoalDirection.FindBestAxisVectors(BendDirection, UnusedAxis);
		}
	}

	const FTransform PreIKUpper = Upper;
	const FTransform PreIKMid = Mid;
	const FTransform PreIKEnd = End;
	const FVector Pole = RootPos + BendDirection * (UpperLength + LowerLength);
	const float ReachRatio = bIsFoot ? MaxLegReachRatio : MaxArmReachRatio;
	const FVector Goal = RootPos + TargetOffset.GetClampedToMaxSize((UpperLength + LowerLength) * ReachRatio);
	AnimationCore::SolveTwoBoneIK(Upper, Mid, End, Pole, Goal, UpperLength, LowerLength, false, 1.0, 1.0);

	// Prevent kneeling leg IK from driving the knee joint (Mid) below the local slope surface.
	if (bIsFoot && KneeGroundClearance > 0.f && !SmoothedNormalWorld.IsNearlyZero())
	{
		const FVector KneeWorld = ComponentToWorld.TransformPosition(Mid.GetLocation());
		const double KneeClearance = FVector::DotProduct(KneeWorld - SmoothedWorld, SmoothedNormalWorld);
		if (KneeClearance < static_cast<double>(KneeGroundClearance))
		{
			const FVector SlopeNormalCS = ComponentToWorld.InverseTransformVectorNoScale(SmoothedNormalWorld).GetSafeNormal();
			const FVector UpBendDir = FVector::VectorPlaneProject(SlopeNormalCS, GoalDirection).GetSafeNormal();
			const double KneeRadius = FVector::VectorPlaneProject(Mid.GetLocation() - RootPos, GoalDirection).Size();
			const double NormalProj = FVector::DotProduct(UpBendDir, SlopeNormalCS);
			if (!UpBendDir.IsNearlyZero() && KneeRadius > UE_SMALL_NUMBER && NormalProj > 0.1)
			{
				const double CurrentNormalDot = FMath::Clamp(FVector::DotProduct(BendDirection, UpBendDir), -1.0, 1.0);
				// Only bias knees that already bend somewhat upward/forward (crouching/standing);
				// never twist prone legs whose knees naturally bend downward toward the ground.
				if (CurrentNormalDot > MinKneeUpwardDotForBias)
				{
					const double Deficit = static_cast<double>(KneeGroundClearance) - KneeClearance;
					const double DesiredNormalDot = FMath::Clamp(
					    CurrentNormalDot + Deficit / (KneeRadius * NormalProj), CurrentNormalDot, 1.0);
					const double DesiredDeltaRad = FMath::Clamp(
					    FMath::Acos(CurrentNormalDot) - FMath::Acos(DesiredNormalDot),
					    0.0, FMath::DegreesToRadians(MaxKneePoleBiasDeg));
					const FQuat FullPoleRot = FQuat::FindBetweenNormals(BendDirection, UpBendDir);
					const double FullAngle = FullPoleRot.GetAngle();
					if (DesiredDeltaRad > UE_DOUBLE_SMALL_NUMBER && FullAngle > UE_DOUBLE_SMALL_NUMBER)
					{
						const double BlendRatio = FMath::Min(1.0, DesiredDeltaRad / FullAngle);
						const FVector AdjustedBend = FQuat::Slerp(FQuat::Identity, FullPoleRot, BlendRatio)
						                                 .RotateVector(BendDirection)
						                                 .GetSafeNormal();
						if (!AdjustedBend.IsNearlyZero())
						{
							Upper = PreIKUpper;
							Mid = PreIKMid;
							End = PreIKEnd;
							const FVector AdjustedPole = RootPos + AdjustedBend * (UpperLength + LowerLength);
							AnimationCore::SolveTwoBoneIK(Upper, Mid, End, AdjustedPole, Goal, UpperLength, LowerLength, false, 1.0, 1.0);
						}
					}
				}
			}
		}
	}

	if (!bIsFoot)
	{
		End.SetRotation(TargetEndRotationCS);
	}
	return Upper.IsValid() && Mid.IsValid() && End.IsValid();
}

bool FAnimNode_GetUpFullBodyIK::ApplyDetachRecovery(FLimbState& Limb, bool bHasContact, float LimbAlpha,
    const FLimbPose& InputLocal, FLimbPose& SolvedLocal, float& OutFinalBlendWeight)
{
	const bool bAlphaRelevant = FAnimWeight::IsRelevant(LimbAlpha);
	const bool bEffectiveContact = bHasContact && bAlphaRelevant;

	if (!bEffectiveContact)
	{
		Limb.ResetPositionSmoothing();
		if (!Limb.bHasIKCorrection || DetachBlendTime <= 0.f)
		{
			Limb.ResetRecovery();
			OutFinalBlendWeight = 0.f;
			return false;
		}
		if (Limb.bHadContact)
		{
			const bool bAbruptAlphaDrop = !bAlphaRelevant && Limb.LastAppliedAlpha >= AbruptAlphaDropThreshold;
			if (!bAlphaRelevant && !bAbruptAlphaDrop)
			{
				// Normal smooth curve release already approached zero; finish cleanly without artificial lag.
				Limb.ResetRecovery();
				OutFinalBlendWeight = 0.f;
				return false;
			}
			Limb.DetachCorrection = Limb.LastCorrection;
			Limb.DetachElapsedTime = 0.f;
			Limb.LastDetachUpdateCounter = AnimationUpdateCounter;
			Limb.bDetaching = true;
			Limb.bDetachByAlphaDrop = bAbruptAlphaDrop;
			Limb.DetachStartAlpha = bAbruptAlphaDrop ? Limb.LastAppliedAlpha : 1.f;
		}
	}

	if (!Limb.bDetaching)
	{
		OutFinalBlendWeight = LimbAlpha;
		return bEffectiveContact;
	}

	const float DeltaTime = Limb.LastDetachUpdateCounter != AnimationUpdateCounter ? UpdateDeltaTime : 0.f;
	Limb.LastDetachUpdateCounter = AnimationUpdateCounter;
	Limb.DetachElapsedTime = FMath::Min(Limb.DetachElapsedTime + DeltaTime, DetachBlendTime);
	const float DetachWeight = DetachBlendTime > 0.f
	    ? 1.f - FMath::SmoothStep(0.f, 1.f, Limb.DetachElapsedTime / DetachBlendTime)
	    : 0.f;

	if (!bEffectiveContact && DetachWeight <= 0.f)
	{
		Limb.ResetRecovery();
		OutFinalBlendWeight = 0.f;
		return false;
	}

	FTransform RecoveryUpper = InputLocal.Upper;
	FTransform RecoveryMid = InputLocal.Mid;
	FTransform RecoveryEnd = InputLocal.End;
	RecoveryUpper.SetRotation((Limb.DetachCorrection.Upper * InputLocal.Upper.GetRotation()).GetNormalized());
	RecoveryMid.SetRotation((Limb.DetachCorrection.Mid * InputLocal.Mid.GetRotation()).GetNormalized());
	RecoveryEnd.SetRotation((Limb.DetachCorrection.End * InputLocal.End.GetRotation()).GetNormalized());
	RecoveryUpper.BlendWith(InputLocal.Upper, 1.f - DetachWeight);
	RecoveryMid.BlendWith(InputLocal.Mid, 1.f - DetachWeight);
	RecoveryEnd.BlendWith(InputLocal.End, 1.f - DetachWeight);

	if (bEffectiveContact)
	{
		// Re-acquisition cross-blends smoothly from the outgoing recovery pose instead of snapping.
		const float AttachWeight = AttachBlendTime > 0.f
		    ? FMath::SmoothStep(0.f, 1.f, Limb.AttachElapsedTime / AttachBlendTime)
		    : 1.f;
		RecoveryUpper.BlendWith(SolvedLocal.Upper, AttachWeight);
		RecoveryMid.BlendWith(SolvedLocal.Mid, AttachWeight);
		RecoveryEnd.BlendWith(SolvedLocal.End, AttachWeight);
		SolvedLocal.Upper = RecoveryUpper;
		SolvedLocal.Mid = RecoveryMid;
		SolvedLocal.End = RecoveryEnd;
		Limb.bDetaching = AttachWeight < 1.f;
		if (!Limb.bDetaching)
		{
			Limb.bDetachByAlphaDrop = false;
		}
		OutFinalBlendWeight = LimbAlpha;
		return true;
	}

	SolvedLocal.Upper = RecoveryUpper;
	SolvedLocal.Mid = RecoveryMid;
	SolvedLocal.End = RecoveryEnd;
	Limb.bDetaching = DetachWeight > 0.f;
	OutFinalBlendWeight = Limb.bDetachByAlphaDrop ? Limb.DetachStartAlpha : LimbAlpha;
	return FAnimWeight::IsRelevant(OutFinalBlendWeight);
}

void FAnimNode_GetUpFullBodyIK::UpdateFootOrientationGoal(FLimbState& Limb, const FTransform& ComponentToWorld,
    const FTransform& FootCS, float FootWeight, FQuat& OutGoalRotationCS, float& OutRotationAlpha)
{
	OutGoalRotationCS = FootCS.GetRotation();
	OutRotationAlpha = 0.f;

	const FVector CurrentNormal = ComponentToWorld.TransformVectorNoScale(
	    FootCS.TransformVectorNoScale(Limb.FootUpLocal)).GetSafeNormal();
	if (CurrentNormal.IsNearlyZero())
	{
		return;
	}

	float OrientationWeight = 0.f;
	if (Limb.bHadContact && Limb.ContactTargetWorld.IsSet())
	{
		const FVector TargetNormal = Limb.ContactSurfaceToWorld.TransformVectorNoScale(Limb.Contact.NormalLocal).GetSafeNormal();
		if (!TargetNormal.IsNearlyZero())
		{
			if (!Limb.FootNormalWorld.IsSet())
			{
				Limb.FootNormalWorld = CurrentNormal;
			}
			const float DeltaTime = Limb.LastNormalUpdateCounter == AnimationUpdateCounter ? 0.f : UpdateDeltaTime;
			Limb.LastNormalUpdateCounter = AnimationUpdateCounter;
			const float Follow = TargetInterpSpeed > 0.f ? 1.f - FMath::Exp(-TargetInterpSpeed * DeltaTime) : 1.f;
			const FQuat NormalDelta = FQuat::FindBetweenNormals(Limb.FootNormalWorld.GetValue(), TargetNormal);
			Limb.FootNormalWorld = FQuat::Slerp(FQuat::Identity, NormalDelta, Follow)
			                           .RotateVector(Limb.FootNormalWorld.GetValue())
			                           .GetSafeNormal();
			OrientationWeight = FootWeight;
		}
	}
	else if (Limb.bDetaching && Limb.FootNormalWorld.IsSet() && DetachBlendTime > UE_SMALL_NUMBER)
	{
		const float DetachWeight = 1.f - FMath::SmoothStep(0.f, 1.f, Limb.DetachElapsedTime / DetachBlendTime);
		OrientationWeight = FootWeight * DetachWeight;
	}

	if (Limb.FootNormalWorld.IsSet() && OrientationWeight > UE_KINDA_SMALL_NUMBER)
	{
		// Only align foot pitch/roll to the slope when the foot is reasonably upright (planted);
		// avoid twisting ankles when feet lie sideways or instep-down during prone/supine poses.
		const float UprightFactor = FMath::SmoothStep(
		    FootAlignMinUprightDot, FootAlignFullUprightDot,
		    static_cast<float>(FVector::DotProduct(CurrentNormal, Limb.FootNormalWorld.GetValue())));
		const float EffectiveOrientationWeight = OrientationWeight * UprightFactor;
		if (EffectiveOrientationWeight <= UE_KINDA_SMALL_NUMBER)
		{
			return;
		}
		const FQuat Delta = FQuat::FindBetweenNormals(CurrentNormal, Limb.FootNormalWorld.GetValue());
		const double Angle = Delta.GetAngle();
		const double MaxFootTilt = FMath::DegreesToRadians(FMath::Max(MaxSlopePitchAngle, MaxSlopeRollAngle));
		const double ClampAlpha = Angle > UE_DOUBLE_SMALL_NUMBER ? FMath::Min(1.0, MaxFootTilt / Angle) : 1.0;
		const FQuat LimitedDelta = FQuat::Slerp(FQuat::Identity, Delta, ClampAlpha);
		OutGoalRotationCS = (ComponentToWorld.GetRotation().Inverse() * LimitedDelta *
		    ComponentToWorld.GetRotation() * FootCS.GetRotation()).GetNormalized();
		OutRotationAlpha = FMath::Clamp(EffectiveOrientationWeight, 0.f, 1.f);
	}
}

void FAnimNode_GetUpFullBodyIK::EvaluateLimbIK(FComponentSpacePoseContext& Working, FLimbState& Limb,
    const FBoneReference& Bone, bool bIsFoot, float LimbAlpha, const FVector& ReferenceNormalWorld)
{
	Limb.PreIKContactWorld.Reset();
	Limb.GoalSnapshot.Reset();

	const bool bCanContinueDetach = Limb.bDetaching ||
	    (Limb.bHadContact && Limb.bHasIKCorrection && Limb.LastAppliedAlpha >= AbruptAlphaDropThreshold && DetachBlendTime > 0.f);
	if (!Limb.ContactOffsetLocal.IsSet() ||
	    (!FAnimWeight::IsRelevant(LimbAlpha) && !bCanContinueDetach) ||
	    !FMath::IsFinite(MaxHandCorrectionDistance) || MaxHandCorrectionDistance <= 0.f ||
	    !FMath::IsFinite(MaxFootCorrectionDistance) || MaxFootCorrectionDistance <= 0.f ||
	    !FMath::IsFinite(KneeGroundClearance) || KneeGroundClearance < 0.f || KneeGroundClearance > 25.f ||
	    !FMath::IsFinite(MaxArmReachRatio) || MaxArmReachRatio <= 0.f || MaxArmReachRatio > 1.f ||
	    !FMath::IsFinite(MaxLegReachRatio) || MaxLegReachRatio <= 0.f || MaxLegReachRatio > 1.f ||
	    !FMath::IsFinite(MaxHandSlopeAngle) || MaxHandSlopeAngle < 0.f || MaxHandSlopeAngle > 60.f ||
	    !FMath::IsFinite(AttachBlendTime) || AttachBlendTime < 0.f ||
	    !FMath::IsFinite(DetachBlendTime) || DetachBlendTime < 0.f ||
	    !FMath::IsFinite(TargetInterpSpeed) || TargetInterpSpeed < 0.f)
	{
		Limb.ResetContact();
		return;
	}

	const FBoneContainer& Bones = Working.Pose.GetPose().GetBoneContainer();
	if (!Bone.IsValidToEvaluate(Bones))
	{
		Limb.ResetContact();
		return;
	}

	const FCompactPoseBoneIndex EndIndex = Bone.GetCompactPoseIndex(Bones);
	const FCompactPoseBoneIndex MidIndex = EndIndex.IsValid() ? Bones.GetParentBoneIndex(EndIndex) : FCompactPoseBoneIndex(INDEX_NONE);
	const FCompactPoseBoneIndex UpperIndex = MidIndex.IsValid() ? Bones.GetParentBoneIndex(MidIndex) : FCompactPoseBoneIndex(INDEX_NONE);
	if (!UpperIndex.IsValid())
	{
		Limb.ResetContact();
		return;
	}

	const FTransform& ComponentToWorld = Working.AnimInstanceProxy->GetComponentTransform();
	FTransform EndCS = Working.Pose.GetComponentSpaceTransform(EndIndex);
	FTransform MidCS = Working.Pose.GetComponentSpaceTransform(MidIndex);
	FTransform UpperCS = Working.Pose.GetComponentSpaceTransform(UpperIndex);
	if (!ComponentToWorld.IsValid() || !UpperCS.IsValid() || !MidCS.IsValid() || !EndCS.IsValid() ||
	    FVector::Distance(UpperCS.GetLocation(), MidCS.GetLocation()) <= UE_SMALL_NUMBER ||
	    FVector::Distance(MidCS.GetLocation(), EndCS.GetLocation()) <= UE_SMALL_NUMBER)
	{
		Limb.ResetContact();
		return;
	}

	const FVector ContactPointCS = EndCS.TransformPosition(Limb.ContactOffsetLocal.GetValue());
	const FVector SampleWorld = ComponentToWorld.TransformPosition(ContactPointCS);
	if (SampleWorld.ContainsNaN())
	{
		Limb.ResetContact();
		return;
	}

	// Only request next-frame probes while this limb region is actively weighted.
	if (FAnimWeight::IsRelevant(LimbAlpha))
	{
		Limb.PreIKContactWorld = SampleWorld;
	}

	const bool bHasContact = FAnimWeight::IsRelevant(LimbAlpha) &&
	    SolveLimbTwoBoneIK(Limb, bIsFoot, ComponentToWorld, ReferenceNormalWorld, SampleWorld, ContactPointCS,
	        UpperCS, MidCS, EndCS);

	const FTransform& InputUpperCS = Working.Pose.GetComponentSpaceTransform(UpperIndex);
	const FTransform& InputMidCS = Working.Pose.GetComponentSpaceTransform(MidIndex);
	const FTransform& InputEndCS = Working.Pose.GetComponentSpaceTransform(EndIndex);
	const FCompactPoseBoneIndex ParentIndex = Bones.GetParentBoneIndex(UpperIndex);
	const FTransform ParentCS = ParentIndex.IsValid()
	    ? Working.Pose.GetComponentSpaceTransform(ParentIndex)
	    : FTransform::Identity;
	if (!ParentCS.IsValid())
	{
		Limb.ResetContact();
		return;
	}

	const FLimbPose InputLocal{
	    InputUpperCS.GetRelativeTransform(ParentCS),
	    InputMidCS.GetRelativeTransform(InputUpperCS),
	    InputEndCS.GetRelativeTransform(InputMidCS)
	};
	FLimbPose SolvedLocal = bHasContact
	    ? FLimbPose{UpperCS.GetRelativeTransform(ParentCS), MidCS.GetRelativeTransform(UpperCS), EndCS.GetRelativeTransform(MidCS)}
	    : InputLocal;

	float FinalBlendWeight = 0.f;
	if (!ApplyDetachRecovery(Limb, bHasContact, LimbAlpha, InputLocal, SolvedLocal, FinalBlendWeight))
	{
		Limb.bHadContact = false;
		return;
	}

	Limb.bHadContact = bHasContact;
	if (bHasContact)
	{
		// Cache unweighted local rotation deltas so detach recovery respects live curves without double-scaling.
		Limb.LastCorrection.Upper = (SolvedLocal.Upper.GetRotation() * InputLocal.Upper.GetRotation().Inverse()).GetNormalized();
		Limb.LastCorrection.Mid = (SolvedLocal.Mid.GetRotation() * InputLocal.Mid.GetRotation().Inverse()).GetNormalized();
		Limb.LastCorrection.End = (SolvedLocal.End.GetRotation() * InputLocal.End.GetRotation().Inverse()).GetNormalized();
		Limb.bHasIKCorrection = true;
		Limb.LastAppliedAlpha = FinalBlendWeight;
	}

	if (FinalBlendWeight < 1.f)
	{
		SolvedLocal.Upper.BlendWith(InputLocal.Upper, 1.f - FinalBlendWeight);
		SolvedLocal.Mid.BlendWith(InputLocal.Mid, 1.f - FinalBlendWeight);
		SolvedLocal.End.BlendWith(InputLocal.End, 1.f - FinalBlendWeight);
	}

	UpperCS = SolvedLocal.Upper * ParentCS;
	MidCS = SolvedLocal.Mid * UpperCS;
	EndCS = SolvedLocal.End * MidCS;
	if (!UpperCS.IsValid() || !MidCS.IsValid() || !EndCS.IsValid())
	{
		Limb.ResetPositionSmoothing();
		Limb.ResetRecovery();
		return;
	}

	if (bIsFoot)
	{
		FQuat FootGoalRotCS = EndCS.GetRotation();
		float FootRotAlpha = 0.f;
		UpdateFootOrientationGoal(Limb, ComponentToWorld, EndCS, FinalBlendWeight, FootGoalRotCS, FootRotAlpha);
		if (FootRotAlpha > UE_KINDA_SMALL_NUMBER)
		{
			EndCS.SetRotation(FQuat::Slerp(EndCS.GetRotation(), FootGoalRotCS, FootRotAlpha).GetNormalized());
		}
	}

	Limb.GoalSnapshot.UpperIndex = UpperIndex;
	Limb.GoalSnapshot.MidIndex = MidIndex;
	Limb.GoalSnapshot.EndIndex = EndIndex;
	Limb.GoalSnapshot.UpperCS = UpperCS;
	Limb.GoalSnapshot.MidCS = MidCS;
	Limb.GoalSnapshot.EndCS = EndCS;
	Limb.GoalSnapshot.bValid = true;
}

void FAnimNode_GetUpFullBodyIK::EvaluateSkeletalControl_AnyThread(
    FComponentSpacePoseContext& Output, TArray<FBoneTransform>& OutBoneTransforms)
{
	EvaluateRegionAlphas(Output);
	CaptureBodySamples(Output);

	if (!AreGroundingSettingsValid())
	{
		return;
	}

	const bool bNeedBodyOrDetach = FAnimWeight::IsRelevant(BodyAlphaState.EffectiveAlpha) || Grounding.bDetaching ||
	    (Grounding.bWasAligned && Grounding.LastAppliedBlendWeight >= AbruptAlphaDropThreshold && BodyDetachBlendTime > 0.f);
	const bool bNeedAnyLimb = FAnimWeight::IsRelevant(FootAlphaState.EffectiveAlpha) || LeftFootState.bDetaching || RightFootState.bDetaching ||
	    FAnimWeight::IsRelevant(LeftHandState.EffectiveAlpha) || LeftHandState.bDetaching ||
	    FAnimWeight::IsRelevant(RightHandState.EffectiveAlpha) || RightHandState.bDetaching ||
	    LeftHandState.bHadContact || RightHandState.bHadContact || LeftFootState.bHadContact || RightFootState.bHadContact;

	if (!bNeedBodyOrDetach && !bNeedAnyLimb)
	{
		return;
	}

	FComponentSpacePoseContext Working(Output);
	Working.Pose = Output.Pose;
	Working.Curve = Output.Curve;

	FQuat AppliedBodyRotation = FQuat::Identity;
	FBoneTransform PelvisTransform;
	const bool bHasBodyTransform = AlignBodyToSlope(Output, Working, AppliedBodyRotation, PelvisTransform);

	const FVector UpWorld = -TraceDirection.GetSafeNormal();
	const FVector BodyAlignedUpWorld = UpWorld.IsNearlyZero()
	    ? FVector::UpVector
	    : AppliedBodyRotation.RotateVector(UpWorld).GetSafeNormal();

	EvaluateLimbIK(Working, LeftHandState, LeftHand, false, LeftHandState.EffectiveAlpha, BodyAlignedUpWorld);
	EvaluateLimbIK(Working, RightHandState, RightHand, false, RightHandState.EffectiveAlpha, BodyAlignedUpWorld);
	EvaluateLimbIK(Working, LeftFootState, LeftFoot, true, FootAlphaState.EffectiveAlpha, BodyAlignedUpWorld);
	EvaluateLimbIK(Working, RightFootState, RightFoot, true, FootAlphaState.EffectiveAlpha, BodyAlignedUpWorld);

	BuildOutput(bHasBodyTransform, PelvisTransform, OutBoneTransforms);
}

const TCHAR* FAnimNode_GetUpFullBodyIK::DescribeLimbContact(const FLimbState& Limb) const
{
	if (!FAnimWeight::IsRelevant(Limb.EffectiveAlpha) && !Limb.bDetaching)
	{
		return TEXT("Inactive");
	}
	if (Limb.bDetaching)
	{
		return Limb.bHadContact ? TEXT("Reacquiring") : TEXT("Detaching");
	}
	if (Limb.ProbeDebug.bReused)
	{
		return TEXT("Grace");
	}
	if (Limb.bHadContact)
	{
		return TEXT("Contact");
	}
	if (Limb.ProbeDebug.bHasProbe)
	{
		return Limb.ProbeDebug.bBlockingHit ? TEXT("Rejected") : TEXT("Miss");
	}
	return TEXT("Sampling");
}

void FAnimNode_GetUpFullBodyIK::SubmitDebug(const AActor* Owner) const
{
#if IMG_RAGDOLL_DEBUG_ENABLED
	if (!IMGRagdollDebug::IsObserving(Owner))
	{
		return;
	}

	auto SubmitLimb = [this, Owner](const FLimbState& Limb, const FColor& SideColor)
	{
		if (!Limb.PreIKContactWorld.IsSet())
		{
			return;
		}
		const FVector ContactPos = Limb.PreIKContactWorld.GetValue();
		const FProbeDebugData& Probe = Limb.ProbeDebug;
		const FColor ContactColor = Probe.bReused ? FColor::Orange : (Probe.bAccepted ? SideColor : FColor::Red);
		const FVector* TargetPtr = Limb.ContactTargetWorld.IsSet() ? &Limb.ContactTargetWorld.GetValue() : nullptr;
		const FVector* StartPtr = Probe.bHasProbe ? &Probe.Start : nullptr;
		const FVector* EndPtr = Probe.bHasProbe ? &Probe.End : nullptr;
		const FVector* HitPointPtr = (Probe.bHasProbe && Probe.bBlockingHit) ? &Probe.HitPoint : nullptr;
		const FVector* HitNormalPtr = (Probe.bHasProbe && Probe.bBlockingHit) ? &Probe.HitNormal : nullptr;
		IMGRagdollDebug::LimbContact(
			Owner,
			ContactPos,
			TargetPtr,
			StartPtr,
			EndPtr,
			CachedContactSettings.Radius,
			HitPointPtr,
			HitNormalPtr,
			ContactColor,
			SideColor);
	};

	SubmitLimb(LeftHandState, FColor::Green);
	SubmitLimb(RightHandState, FColor::Magenta);
	SubmitLimb(LeftFootState, FColor::Cyan);
	SubmitLimb(RightFootState, FColor::Emerald);

	for (const FBodyProbe& Probe : BodyProbes)
	{
		if (Probe.bProbed)
		{
			IMGRagdollDebug::GroundingProbe(Owner, Probe.Start, Probe.End, BodyTraceRadius, Probe.bHit, Probe.Point, Probe.Normal);
		}
	}
	if (Grounding.bHasPlane || Grounding.bDetaching)
	{
		IMGRagdollDebug::GroundingPlane(Owner, Grounding.PlanePoint, Grounding.SmoothedNormal);
	}
#else
	(void)Owner;
#endif
}

void FAnimNode_GetUpFullBodyIK::GatherDebugData(FNodeDebugData& DebugData)
{
	FString Label = DebugData.GetNodeName(this);
	AddDebugNodeData(Label);
	Label += FString::Printf(TEXT(" Slope: %.1f%% Height: %.1fcm Plane: %s%s Body: %.1f%% Feet: %.1f%% Left: %.1f%% %s Right: %.1f%% %s"),
	    Grounding.SlopeWeight * 100.f,
	    Grounding.SmoothedHeightOffset,
	    Grounding.bHasPlane ? TEXT("valid") : TEXT("missing"),
	    Grounding.bDetaching ? TEXT(" (detaching)") : (Grounding.bStandingComplete ? TEXT(" (standing)") : TEXT("")),
	    BodyAlphaState.EffectiveAlpha * 100.f,
	    FootAlphaState.EffectiveAlpha * 100.f,
	    LeftHandState.EffectiveAlpha * 100.f, DescribeLimbContact(LeftHandState),
	    RightHandState.EffectiveAlpha * 100.f, DescribeLimbContact(RightHandState));
	DebugData.AddDebugItem(Label);
	ComponentPose.GatherDebugData(DebugData);
}
