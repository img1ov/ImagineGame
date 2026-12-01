#include "Character/Traversal/Animation/IMGAnimNode_TraversalHandIK.h"

#include "Animation/AnimInstance.h"
#include "Animation/AnimMontage.h"
#include "Animation/AnimInstanceProxy.h"
#include "Character/IMGCharacter.h"
#include "Character/Traversal/IMGTraversalComponent.h"
#include "CollisionQueryParams.h"
#include "Components/PrimitiveComponent.h"
#include "Components/SkeletalMeshComponent.h"
#include "Engine/World.h"
#include "Character/Traversal/IMGTraversalDebug.h"
#include "TwoBoneIK.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(IMGAnimNode_TraversalHandIK)

namespace
{
constexpr double TraversalHandSampleMaxAge = 0.15;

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

const FIMGTraversalWarpTarget* ResolveContactReference(const UIMGTraversalComponent& Traversal,
    const UAnimInstance* AnimInstance, int32& OutMontageInstanceId)
{
	OutMontageInstanceId = INDEX_NONE;
	if (!Traversal.IsTraversalReady()) { return nullptr; }
	const FIMGTraversalWarpTarget* Target = Traversal.FindWarpTarget(EIMGTraversalAnchor::FrontLedge);
	const FIMGTraversalRepState& State = Traversal.GetActiveTraversalState();
	const AActor* Owner = Traversal.GetOwner();
	const UWorld* World = Traversal.GetWorld();
	const UPrimitiveComponent* Surface = Target ? Target->Component.Get() : nullptr;
	if (!Target || !IsValid(AnimInstance) || !IsValid(State.Montage) || !IsValid(Owner) ||
	    Owner->IsActorBeingDestroyed() || !World || World->GetNetMode() == NM_DedicatedServer ||
	    !IsValid(Surface) || !Surface->IsRegistered() || Surface->GetWorld() != World ||
	    !Target->LocalTransform.IsValid() || !Surface->GetComponentTransform().IsValid())
	{
		return nullptr;
	}
	if (Owner->GetLocalRole() == ROLE_SimulatedProxy && !Traversal.MatchesActiveReplicatedMontage())
	{
		return nullptr;
	}
	const FAnimMontageInstance* Instance = AnimInstance->GetActiveInstanceForMontage(State.Montage);
	if (!Instance) { Instance = AnimInstance->GetInstanceForMontage(State.Montage); }
	if (!Instance) { return nullptr; }
	OutMontageInstanceId = Instance->GetInstanceID();
	return Target;
}

TOptional<FVector> ResolvePalmOffsetLocal(const USkeletalMeshComponent& Mesh, const FBoneReference& Hand, FName Socket)
{
	const int32 HandBoneIndex = Mesh.GetBoneIndex(Hand.BoneName);
	if (HandBoneIndex == INDEX_NONE)
	{
		return {};
	}
	if (Socket.IsNone())
	{
		return FVector::ZeroVector;
	}
	FTransform Offset;
	int32 SocketBoneIndex = INDEX_NONE;
	if (!Mesh.GetSocketInfoByName(Socket, Offset, SocketBoneIndex) || SocketBoneIndex != HandBoneIndex ||
	    !Offset.IsValid())
	{
		return {};
	}
	return Offset.GetLocation();
}
}

FIMGAnimNode_TraversalHandIK::FIMGAnimNode_TraversalHandIK()
{
	LeftHand.BoneName = TEXT("hand_l");
	RightHand.BoneName = TEXT("hand_r");
}

void FIMGAnimNode_TraversalHandIK::Reset()
{
	LeftHandState = FHandState();
	RightHandState = FHandState();
	LeftAlphaScaleBiasClamp.Reinitialize();
	RightAlphaScaleBiasClamp.Reinitialize();
	ContactSource.Reset();
	MontageAnimInstance.Reset();
	MontageInstanceId = INDEX_NONE;
	ReferenceCarrier.Reset();
	ReferenceSurfaces.Reset();
	ReferenceName = NAME_None;
	ReferenceLocal = FTransform::Identity;
	LastPreUpdateTime = -1.0;
}

void FIMGAnimNode_TraversalHandIK::Initialize_AnyThread(const FAnimationInitializeContext& Context)
{
	FAnimNode_SkeletalControlBase::Initialize_AnyThread(Context);
	Reset();
	AnimationUpdateCounter = 0;
	UpdateDeltaTime = 0.f;
}

void FIMGAnimNode_TraversalHandIK::UpdateInternal(const FAnimationUpdateContext& Context)
{
	FAnimNode_SkeletalControlBase::UpdateInternal(Context);
	++AnimationUpdateCounter;
	UpdateDeltaTime = FMath::IsFinite(Context.GetDeltaTime()) ? FMath::Max(0.f, Context.GetDeltaTime()) : 0.f;
}

void FIMGAnimNode_TraversalHandIK::InitializeBoneReferences(const FBoneContainer& RequiredBones)
{
	InitializeAndValidateBoneRef(LeftHand, RequiredBones);
	InitializeAndValidateBoneRef(RightHand, RequiredBones);
	LeftHandState.ResetContact();
	RightHandState.ResetContact();
	LeftHandState.LastAlphaUpdateCounter = RightHandState.LastAlphaUpdateCounter = MAX_uint64;
	LeftAlphaScaleBiasClamp.Reinitialize();
	RightAlphaScaleBiasClamp.Reinitialize();
}

bool FIMGAnimNode_TraversalHandIK::IsValidToEvaluate(const USkeleton* Skeleton, const FBoneContainer& RequiredBones)
{
	return (IsSupportedHandAlphaInput(LeftAlphaInputType) && LeftHand.IsValidToEvaluate(RequiredBones)) ||
	    (IsSupportedHandAlphaInput(RightAlphaInputType) && RightHand.IsValidToEvaluate(RequiredBones));
}

FIMGTraversalHandContactSettings FIMGAnimNode_TraversalHandIK::MakeContactSettings() const
{
	return {VerticalTraceHalfHeight, VerticalTraceRadius, FrontEdgeTraceDistance, FrontEdgeTraceRadius,
	    MaxHandCorrectionDistance, ContactBreakDistance};
}

void FIMGAnimNode_TraversalHandIK::PreUpdate(const UAnimInstance* InAnimInstance)
{
	if (!InAnimInstance || (!IsSupportedHandAlphaInput(LeftAlphaInputType) && !IsSupportedHandAlphaInput(RightAlphaInputType)))
	{
		Reset();
		return;
	}
	const USkeletalMeshComponent* Mesh = InAnimInstance->GetSkelMeshComponent();
	const AIMGCharacter* Character = Mesh ? Cast<AIMGCharacter>(Mesh->GetOwner()) : nullptr;
	const UWorld* World = Character ? Character->GetWorld() : nullptr;
	if (!World || World->GetNetMode() == NM_DedicatedServer || Mesh != Character->GetMesh() ||
	    (GetLODThreshold() != INDEX_NONE && Mesh->GetPredictedLODLevel() > GetLODThreshold()))
	{
		Reset();
		return;
	}

	const UIMGTraversalComponent* Traversal = UIMGTraversalComponent::Get(Character);
	const UAnimInstance* MainAnimInstance = Mesh->GetAnimInstance();
	int32 NextMontageId = INDEX_NONE;
	const FIMGTraversalWarpTarget* Reference = Traversal
	    ? ResolveContactReference(*Traversal, MainAnimInstance, NextMontageId) : nullptr;
	if (!Reference)
	{
		Reset();
		return;
	}
	const FTransform FrontEdge = Reference->LocalTransform * Reference->Component->GetComponentTransform();
	if (!FrontEdge.IsValid())
	{
		Reset();
		return;
	}

	const TArray<TObjectPtr<UPrimitiveComponent>>& Surfaces = Traversal->GetActiveTraversalState().ObstacleComponents;
	const bool bSurfacesChanged = ReferenceSurfaces.Num() != Surfaces.Num() ||
	    Surfaces.ContainsByPredicate([this](const TObjectPtr<UPrimitiveComponent>& Surface) {
		    return !ReferenceSurfaces.Contains(TWeakObjectPtr<UPrimitiveComponent>(Surface.Get()));
	    });
	const double Now = World->GetTimeSeconds();
	const bool bSampleExpired = LastPreUpdateTime >= 0.0 &&
	    (Now < LastPreUpdateTime || Now - LastPreUpdateTime > TraversalHandSampleMaxAge);
	if (ContactSource.Get() != Traversal || MontageAnimInstance.Get() != MainAnimInstance ||
	    MontageInstanceId != NextMontageId || bSurfacesChanged || bSampleExpired ||
	    ReferenceCarrier.Get() != Reference->Component.Get() || ReferenceName != Reference->Name ||
	    !ReferenceLocal.Equals(Reference->LocalTransform))
	{
		// Neither a probe sample nor its result may cross a montage or a contact reference change.
		Reset();
		ContactSource = Traversal;
		MontageAnimInstance = MainAnimInstance;
		MontageInstanceId = NextMontageId;
		ReferenceCarrier = Reference->Component.Get();
		ReferenceName = Reference->Name;
		ReferenceLocal = Reference->LocalTransform;
		ReferenceSurfaces.Reserve(Surfaces.Num());
		for (const TObjectPtr<UPrimitiveComponent>& Surface : Surfaces)
		{
			ReferenceSurfaces.Emplace(Surface.Get());
		}
	}
	LastPreUpdateTime = Now;

	const FIMGTraversalDetectorSettings& DetectorSettings = Traversal->GetDetectorSettings();
	const FCollisionQueryParams Params(SCENE_QUERY_STAT(IMGTraversalHandContact), false, Character);
	const bool bRefineFrontEdge = Character->IsLocallyControlled() && Character->IsPlayerControlled();
	auto UpdateHandContact = [&](FHandState& Hand, const FBoneReference& Bone, EAnimAlphaInputType InputType,
	                             FName Socket, FInputScaleBiasClamp& ScaleBiasClamp,
	                             [[maybe_unused]] const FColor& Color) {
		const TOptional<FVector> Offset = IsSupportedHandAlphaInput(InputType)
		    ? ResolvePalmOffsetLocal(*Mesh, Bone, Socket) : TOptional<FVector>();
		if (Hand.HandBone != Bone.BoneName || Hand.PalmSocket != Socket || Hand.PalmOffsetLocal != Offset)
		{
			Hand = FHandState();
			ScaleBiasClamp.Reinitialize();
			Hand.PalmOffsetLocal = Offset;
			Hand.HandBone = Bone.BoneName;
			Hand.PalmSocket = Socket;
		}
		Hand.PalmTargetWorld.Reset();
		Hand.PalmNormalWorld.Reset();
		if (!Hand.PreIKPalmWorld)
		{
			// Do not reinitialize ScaleBiasClamp here: alpha may be 0 and waiting to interpolate up smoothly.
			Hand.ResetContact();
			return;
		}
		const FVector Sample = Hand.PreIKPalmWorld.GetValue();
		Hand.PreIKPalmWorld.Reset();
		FVector Target;
		FVector TargetNormal;
		bool bNewContact = false;
		if (!Hand.Contact.UpdateContact(*World, Params, DetectorSettings.TraceChannel, Surfaces, FrontEdge,
		        Sample, DetectorSettings.HandholdMinNormalZ, MakeContactSettings(), bRefineFrontEdge, Target,
		        TargetNormal, bNewContact))
		{
			// Preserve the detector's break state, but never keep smoothing an invalid contact.
			Hand.ResetPositionSmoothing();
			return;
		}
		const UPrimitiveComponent* Surface = Hand.Contact.GetContactSurface();
		if (!IsValid(Surface) || !Surface->GetComponentTransform().IsValid())
		{
			Hand.Contact.Reset();
			Hand.ResetPositionSmoothing();
			return;
		}
		if (bNewContact)
		{
			Hand.ResetPositionSmoothing();
		}
		Hand.PalmTargetWorld = Target;
		Hand.PalmNormalWorld = TargetNormal;
		Hand.ContactSurfaceToWorld = Surface->GetComponentTransform();
#if IMG_TRAVERSAL_DEBUG_ENABLED
		IMGTraversalDebug::HandContact(Character, Sample, Target, Color);
#endif
	};
	UpdateHandContact(LeftHandState, LeftHand, LeftAlphaInputType, LeftPalmSocket, LeftAlphaScaleBiasClamp, FColor::Green);
	UpdateHandContact(RightHandState, RightHand, RightAlphaInputType, RightPalmSocket, RightAlphaScaleBiasClamp, FColor::Magenta);
}

float FIMGAnimNode_TraversalHandIK::EvaluateHandAlpha(const FComponentSpacePoseContext& Output, FHandState& Hand,
    EAnimAlphaInputType InputType, float InputAlpha, FName CurveName, const FInputScaleBias& ScaleBias,
    FInputScaleBiasClamp& ScaleBiasClamp)
{
	const FName ActiveCurveName = InputType == EAnimAlphaInputType::Curve ? CurveName : NAME_None;
	if (Hand.AlphaInputType != InputType || Hand.AlphaCurveName != ActiveCurveName)
	{
		// Exposed inputs are updated after PreUpdate. Never reuse a probe across an alpha-source change.
		Hand.ResetContact();
		Hand.AlphaInputType = InputType;
		Hand.AlphaCurveName = ActiveCurveName;
		Hand.LastAlphaUpdateCounter = MAX_uint64;
		ScaleBiasClamp.Reinitialize();
	}
	const bool bFirstEvaluationSinceUpdate = Hand.LastAlphaUpdateCounter != AnimationUpdateCounter;
	Hand.LastAlphaUpdateCounter = AnimationUpdateCounter;
	Hand.EffectiveAlpha = 0.f;
	bool bHasInput = InputType == EAnimAlphaInputType::Float;
	const float Value = InputType == EAnimAlphaInputType::Curve
	    ? Output.Curve.Get(ActiveCurveName, bHasInput) : InputAlpha;
	if (!bHasInput || !FMath::IsFinite(Value) || !IsAlphaModifierValid(ScaleBiasClamp) ||
	    (InputType == EAnimAlphaInputType::Float && (!FMath::IsFinite(ScaleBias.Scale) || !FMath::IsFinite(ScaleBias.Bias))))
	{
		ScaleBiasClamp.Reinitialize();
		return 0.f;
	}
	float Weight = ScaleBiasClamp.ApplyTo(Value, bFirstEvaluationSinceUpdate ? UpdateDeltaTime : 0.f);
	if (FMath::IsFinite(Weight) && InputType == EAnimAlphaInputType::Float)
	{
		Weight = Weight * ScaleBias.Scale + ScaleBias.Bias;
	}
	if (FMath::IsFinite(Weight))
	{
		Hand.EffectiveAlpha = FMath::Clamp(Weight, 0.f, 1.f);
	}
	else
	{
		ScaleBiasClamp.Reinitialize();
	}
	return Hand.EffectiveAlpha;
}

FVector FIMGAnimNode_TraversalHandIK::InterpolatePalmTarget(FHandState& Hand, const FVector& PalmWorld,
    FVector& OutSmoothedNormalWorld, float& OutAttachWeight)
{
	const FTransform& SurfaceToWorld = Hand.ContactSurfaceToWorld;
	const FVector TargetLocal = SurfaceToWorld.InverseTransformPosition(Hand.PalmTargetWorld.GetValue());
	const FVector TargetNormalWorld = Hand.PalmNormalWorld.Get(FVector::UpVector).GetSafeNormal();
	FVector TargetNormalLocal = SurfaceToWorld.InverseTransformVectorNoScale(TargetNormalWorld).GetSafeNormal();
	if (TargetNormalLocal.IsNearlyZero())
	{
		TargetNormalLocal = FVector::UpVector;
	}

	if (!Hand.AttachStartLocal)
	{
		Hand.AttachStartLocal = SurfaceToWorld.InverseTransformPosition(PalmWorld);
		Hand.SmoothedTargetLocal = TargetLocal;
		Hand.SmoothedNormalLocal = TargetNormalLocal;
		Hand.AttachElapsedTime = 0.f;
		// The first valid evaluation starts at the input palm, even when alpha is already one.
		Hand.LastPositionUpdateCounter = AnimationUpdateCounter;
	}
	const float DeltaTime = Hand.LastPositionUpdateCounter != AnimationUpdateCounter ? UpdateDeltaTime : 0.f;
	Hand.LastPositionUpdateCounter = AnimationUpdateCounter;
	Hand.AttachElapsedTime = FMath::Min(Hand.AttachElapsedTime + DeltaTime, AttachBlendTime);
	if (TargetInterpSpeed <= 0.f)
	{
		Hand.SmoothedTargetLocal = TargetLocal;
		Hand.SmoothedNormalLocal = TargetNormalLocal;
	}
	else
	{
		// Only changes relative to the surface are damped; carrier motion is applied in full.
		const float FollowAlpha = 1.f - FMath::Exp(-TargetInterpSpeed * DeltaTime);
		Hand.SmoothedTargetLocal = FMath::Lerp(Hand.SmoothedTargetLocal, TargetLocal, FollowAlpha);
		const FQuat NormalDelta = FQuat::FindBetweenNormals(Hand.SmoothedNormalLocal.GetSafeNormal(), TargetNormalLocal);
		Hand.SmoothedNormalLocal = FQuat::Slerp(FQuat::Identity, NormalDelta, FollowAlpha)
		                               .RotateVector(Hand.SmoothedNormalLocal)
		                               .GetSafeNormal();
		if (Hand.SmoothedNormalLocal.IsNearlyZero())
		{
			Hand.SmoothedNormalLocal = TargetNormalLocal;
		}
	}
	OutAttachWeight = AttachBlendTime > 0.f
	    ? FMath::SmoothStep(0.f, 1.f, Hand.AttachElapsedTime / AttachBlendTime) : 1.f;
	OutSmoothedNormalWorld = SurfaceToWorld.TransformVectorNoScale(Hand.SmoothedNormalLocal).GetSafeNormal();
	return SurfaceToWorld.TransformPosition(
	    FMath::Lerp(Hand.AttachStartLocal.GetValue(), Hand.SmoothedTargetLocal, OutAttachWeight));
}

bool FIMGAnimNode_TraversalHandIK::SolveArmTwoBoneIK(FHandState& Hand, const FTransform& ComponentToWorld,
    const FVector& Sample, const FVector& Palm, FTransform& Shoulder, FTransform& Elbow, FTransform& Wrist)
{
	const FVector Root = Shoulder.GetLocation();
	const FVector Joint = Elbow.GetLocation();
	const FVector End = Wrist.GetLocation();
	const double UpperLength = FVector::Distance(Root, Joint);
	const double LowerLength = FVector::Distance(Joint, End);
	if (!Hand.PalmTargetWorld || !Hand.ContactSurfaceToWorld.IsValid() ||
	    FVector::DistSquared(Sample, Hand.PalmTargetWorld.GetValue()) >= FMath::Square(MaxHandCorrectionDistance))
	{
		return false;
	}
	FVector SmoothedNormalWorld = FVector::UpVector;
	float AttachWeight = 1.f;
	const FVector SmoothedPalmWorld = InterpolatePalmTarget(Hand, Sample, SmoothedNormalWorld, AttachWeight);
	if (SmoothedPalmWorld.ContainsNaN() ||
	    FVector::DistSquared(Sample, SmoothedPalmWorld) >= FMath::Square(MaxHandCorrectionDistance))
	{
		return false;
	}

	// Align wrist orientation to the sloped contact surface relative to horizontal Up, clamped to avoid over-twist.
	FQuat TargetWristRotation = Wrist.GetRotation();
	if (MaxHandSlopeAngle > 0.f && !SmoothedNormalWorld.IsNearlyZero())
	{
		const FQuat SlopeDeltaWorld = FQuat::FindBetweenNormals(FVector::UpVector, SmoothedNormalWorld);
		const double RawAngle = SlopeDeltaWorld.GetAngle();
		const double MaxAngleRad = FMath::DegreesToRadians(FMath::Clamp(MaxHandSlopeAngle, 0.f, 60.f));
		const double ClampRatio = RawAngle > UE_DOUBLE_SMALL_NUMBER ? FMath::Min(1.0, MaxAngleRad / RawAngle) : 1.0;
		const FQuat AppliedDeltaWorld = FQuat::Slerp(FQuat::Identity, SlopeDeltaWorld, ClampRatio * AttachWeight);
		const FQuat CompRot = ComponentToWorld.GetRotation();
		const FQuat DeltaCS = (CompRot.Inverse() * AppliedDeltaWorld * CompRot).GetNormalized();
		TargetWristRotation = (DeltaCS * TargetWristRotation).GetNormalized();
	}

	const FVector PalmTarget = ComponentToWorld.InverseTransformPosition(SmoothedPalmWorld);
	const FVector PalmOffsetLocal = Hand.PalmOffsetLocal.Get(FVector::ZeroVector);
	const FVector RotatedPalmOffsetCS = TargetWristRotation.RotateVector(PalmOffsetLocal * Wrist.GetScale3D());
	const FVector WristTarget = PalmOffsetLocal.IsNearlyZero()
	    ? End + (PalmTarget - Palm)
	    : PalmTarget - RotatedPalmOffsetCS;
	const FVector TargetOffset = WristTarget - Root;
	if (TargetOffset.ContainsNaN() || TargetOffset.IsNearlyZero())
	{
		return false;
	}
	const FVector GoalDirection = TargetOffset.GetSafeNormal();
	const FVector RefDirection = (End - Root).GetSafeNormal();
	FVector Bend = FVector::VectorPlaneProject(Joint - Root, RefDirection).GetSafeNormal();
	if (!RefDirection.IsNearlyZero() && !Bend.IsNearlyZero())
	{
		Bend = FQuat::FindBetweenNormals(RefDirection, GoalDirection).RotateVector(Bend);
	}
	else
	{
		Bend = FVector::VectorPlaneProject(Shoulder.GetUnitAxis(EAxis::Y), GoalDirection).GetSafeNormal();
		if (Bend.IsNearlyZero())
		{
			FVector UnusedAxis;
			GoalDirection.FindBestAxisVectors(Bend, UnusedAxis);
		}
	}
	const FVector Pole = Root + Bend * (UpperLength + LowerLength);
	const FVector Goal = Root + TargetOffset.GetClampedToMaxSize((UpperLength + LowerLength) * MaxArmReachRatio);
	AnimationCore::SolveTwoBoneIK(Shoulder, Elbow, Wrist, Pole, Goal, UpperLength, LowerLength, false, 1.0, 1.0);
	Wrist.SetRotation(TargetWristRotation);
	return Shoulder.IsValid() && Elbow.IsValid() && Wrist.IsValid();
}

bool FIMGAnimNode_TraversalHandIK::ApplyDetachRecovery(FHandState& Hand, bool bHasContact,
    const FTransform& InputShoulderLocal, const FTransform& InputElbowLocal, const FTransform& InputWristLocal,
    FTransform& ShoulderLocal, FTransform& ElbowLocal, FTransform& WristLocal)
{
	if (!bHasContact)
	{
		Hand.ResetPositionSmoothing();
		if (!Hand.bHasIKCorrection || DetachBlendTime <= 0.f)
		{
			Hand.ResetRecovery();
			return false;
		}
		if (Hand.bHadContact)
		{
			Hand.DetachCorrection = Hand.LastCorrection;
			Hand.DetachElapsedTime = 0.f;
			Hand.LastDetachUpdateCounter = AnimationUpdateCounter;
			Hand.bDetaching = true;
		}
	}
	if (!Hand.bDetaching)
	{
		return true;
	}
	const float DeltaTime = Hand.LastDetachUpdateCounter != AnimationUpdateCounter ? UpdateDeltaTime : 0.f;
	Hand.LastDetachUpdateCounter = AnimationUpdateCounter;
	Hand.DetachElapsedTime = FMath::Min(Hand.DetachElapsedTime + DeltaTime, DetachBlendTime);
	const float DetachWeight = DetachBlendTime > 0.f
	    ? 1.f - FMath::SmoothStep(0.f, 1.f, Hand.DetachElapsedTime / DetachBlendTime)
	    : 0.f;
	if (!bHasContact && DetachWeight <= 0.f)
	{
		Hand.ResetRecovery();
		return false;
	}
	FTransform RecoveryShoulder = InputShoulderLocal;
	FTransform RecoveryElbow = InputElbowLocal;
	FTransform RecoveryWrist = InputWristLocal;
	RecoveryShoulder.SetRotation(Hand.DetachCorrection.Shoulder * InputShoulderLocal.GetRotation());
	RecoveryElbow.SetRotation(Hand.DetachCorrection.Elbow * InputElbowLocal.GetRotation());
	RecoveryWrist.SetRotation(Hand.DetachCorrection.Wrist * InputWristLocal.GetRotation());
	RecoveryShoulder.BlendWith(InputShoulderLocal, 1.f - DetachWeight);
	RecoveryElbow.BlendWith(InputElbowLocal, 1.f - DetachWeight);
	RecoveryWrist.BlendWith(InputWristLocal, 1.f - DetachWeight);
	// Reacquisition blends from the outgoing correction instead of snapping back to the input palm.
	const float AttachWeight = bHasContact
	    ? (AttachBlendTime > 0.f ? FMath::SmoothStep(0.f, 1.f, Hand.AttachElapsedTime / AttachBlendTime) : 1.f)
	    : 0.f;
	RecoveryShoulder.BlendWith(ShoulderLocal, AttachWeight);
	RecoveryElbow.BlendWith(ElbowLocal, AttachWeight);
	RecoveryWrist.BlendWith(WristLocal, AttachWeight);
	ShoulderLocal = RecoveryShoulder;
	ElbowLocal = RecoveryElbow;
	WristLocal = RecoveryWrist;
	Hand.bDetaching = bHasContact ? AttachWeight < 1.f : DetachWeight > 0.f;
	return true;
}

void FIMGAnimNode_TraversalHandIK::EvaluateHandIK(FComponentSpacePoseContext& Output,
    TArray<FBoneTransform>& OutBoneTransforms, FHandState& Hand, const FBoneReference& Bone, float HandAlpha)
{
	Hand.PreIKPalmWorld.Reset();
	if (!Hand.PalmOffsetLocal || !FAnimWeight::IsRelevant(HandAlpha) ||
	    !FMath::IsFinite(MaxHandCorrectionDistance) || MaxHandCorrectionDistance <= 0.f ||
	    !FMath::IsFinite(MaxArmReachRatio) || MaxArmReachRatio <= 0.f || MaxArmReachRatio > 1.f ||
	    !FMath::IsFinite(MaxHandSlopeAngle) || MaxHandSlopeAngle < 0.f || MaxHandSlopeAngle > 60.f ||
	    !FMath::IsFinite(AttachBlendTime) || AttachBlendTime < 0.f ||
	    !FMath::IsFinite(DetachBlendTime) || DetachBlendTime < 0.f ||
	    !FMath::IsFinite(TargetInterpSpeed) || TargetInterpSpeed < 0.f)
	{
		Hand.ResetContact();
		return;
	}
	const FBoneContainer& Bones = Output.Pose.GetPose().GetBoneContainer();
	if (!Bone.IsValidToEvaluate(Bones))
	{
		Hand.ResetContact();
		return;
	}
	const FCompactPoseBoneIndex WristIndex = Bone.GetCompactPoseIndex(Bones);
	if (!WristIndex.IsValid())
	{
		Hand.ResetContact();
		return;
	}
	const FCompactPoseBoneIndex ElbowIndex = Bones.GetParentBoneIndex(WristIndex);
	const FCompactPoseBoneIndex ShoulderIndex = ElbowIndex.IsValid() ? Bones.GetParentBoneIndex(ElbowIndex)
	                                                               : FCompactPoseBoneIndex(INDEX_NONE);
	if (!ShoulderIndex.IsValid())
	{
		Hand.ResetContact();
		return;
	}
	const FTransform& ComponentToWorld = Output.AnimInstanceProxy->GetComponentTransform();
	FTransform Wrist = Output.Pose.GetComponentSpaceTransform(WristIndex);
	if (!ComponentToWorld.IsValid() || !Wrist.IsValid())
	{
		Hand.ResetContact();
		return;
	}
	const FVector Palm = Wrist.TransformPosition(Hand.PalmOffsetLocal.GetValue());
	const FVector Sample = ComponentToWorld.TransformPosition(Palm);
	if (Sample.ContainsNaN())
	{
		Hand.ResetContact();
		return;
	}
	Hand.PreIKPalmWorld = Sample;
	if (OutBoneTransforms.ContainsByPredicate([&](const FBoneTransform& Transform)
	        { return Transform.BoneIndex == WristIndex || Transform.BoneIndex == ElbowIndex || Transform.BoneIndex == ShoulderIndex; }))
	{
		Hand.ResetPositionSmoothing();
		Hand.ResetRecovery();
		return;
	}

	FTransform Shoulder = Output.Pose.GetComponentSpaceTransform(ShoulderIndex);
	FTransform Elbow = Output.Pose.GetComponentSpaceTransform(ElbowIndex);
	if (!Shoulder.IsValid() || !Elbow.IsValid() ||
	    FVector::Distance(Shoulder.GetLocation(), Elbow.GetLocation()) <= UE_SMALL_NUMBER ||
	    FVector::Distance(Elbow.GetLocation(), Wrist.GetLocation()) <= UE_SMALL_NUMBER)
	{
		Hand.ResetPositionSmoothing();
		Hand.ResetRecovery();
		return;
	}

	const bool bHasContact = SolveArmTwoBoneIK(Hand, ComponentToWorld, Sample, Palm, Shoulder, Elbow, Wrist);

	const FTransform& InputShoulder = Output.Pose.GetComponentSpaceTransform(ShoulderIndex);
	const FTransform& InputElbow = Output.Pose.GetComponentSpaceTransform(ElbowIndex);
	const FTransform& InputWrist = Output.Pose.GetComponentSpaceTransform(WristIndex);
	const FCompactPoseBoneIndex ParentIndex = Bones.GetParentBoneIndex(ShoulderIndex);
	const FTransform Parent =
	    ParentIndex.IsValid() ? Output.Pose.GetComponentSpaceTransform(ParentIndex) : FTransform::Identity;
	const FTransform InputShoulderLocal = InputShoulder.GetRelativeTransform(Parent);
	const FTransform InputElbowLocal = InputElbow.GetRelativeTransform(InputShoulder);
	const FTransform InputWristLocal = InputWrist.GetRelativeTransform(InputElbow);
	FTransform ShoulderLocal = bHasContact ? Shoulder.GetRelativeTransform(Parent) : InputShoulderLocal;
	FTransform ElbowLocal = bHasContact ? Elbow.GetRelativeTransform(Shoulder) : InputElbowLocal;
	FTransform WristLocal = bHasContact ? Wrist.GetRelativeTransform(Elbow) : InputWristLocal;

	if (!ApplyDetachRecovery(Hand, bHasContact, InputShoulderLocal, InputElbowLocal, InputWristLocal, ShoulderLocal,
	        ElbowLocal, WristLocal))
	{
		return;
	}

	Hand.bHadContact = bHasContact;
	if (bHasContact)
	{
		// Cache before alpha so recovery continues to honor the current curve without applying it twice.
		Hand.LastCorrection.Shoulder =
		    (ShoulderLocal.GetRotation() * InputShoulderLocal.GetRotation().Inverse()).GetNormalized();
		Hand.LastCorrection.Elbow =
		    (ElbowLocal.GetRotation() * InputElbowLocal.GetRotation().Inverse()).GetNormalized();
		Hand.LastCorrection.Wrist =
		    (WristLocal.GetRotation() * InputWristLocal.GetRotation().Inverse()).GetNormalized();
		Hand.bHasIKCorrection = true;
	}
	if (HandAlpha < 1.f)
	{
		ShoulderLocal.BlendWith(InputShoulderLocal, 1.f - HandAlpha);
		ElbowLocal.BlendWith(InputElbowLocal, 1.f - HandAlpha);
		WristLocal.BlendWith(InputWristLocal, 1.f - HandAlpha);
	}
	Shoulder = ShoulderLocal * Parent;
	Elbow = ElbowLocal * Shoulder;
	Wrist = WristLocal * Elbow;
	if (Shoulder.IsValid() && Elbow.IsValid() && Wrist.IsValid())
	{
		OutBoneTransforms.Emplace(ShoulderIndex, Shoulder);
		OutBoneTransforms.Emplace(ElbowIndex, Elbow);
		OutBoneTransforms.Emplace(WristIndex, Wrist);
	}
	else
	{
		Hand.ResetPositionSmoothing();
		Hand.ResetRecovery();
	}
}

void FIMGAnimNode_TraversalHandIK::EvaluateSkeletalControl_AnyThread(
    FComponentSpacePoseContext& Output, TArray<FBoneTransform>& OutBoneTransforms)
{
	// Both arms sample the same input pose; the base class applies transforms after this call.
	const float LeftWeight = EvaluateHandAlpha(Output, LeftHandState, LeftAlphaInputType, LeftAlpha, LeftAlphaCurveName,
	    LeftAlphaScaleBias, LeftAlphaScaleBiasClamp);
	const float RightWeight = EvaluateHandAlpha(Output, RightHandState, RightAlphaInputType, RightAlpha, RightAlphaCurveName,
	    RightAlphaScaleBias, RightAlphaScaleBiasClamp);
	EvaluateHandIK(Output, OutBoneTransforms, LeftHandState, LeftHand, LeftWeight);
	EvaluateHandIK(Output, OutBoneTransforms, RightHandState, RightHand, RightWeight);
	OutBoneTransforms.Sort(FCompareBoneTransformIndex());
}

void FIMGAnimNode_TraversalHandIK::GatherDebugData(FNodeDebugData& DebugData)
{
	FString Label = DebugData.GetNodeName(this);
	AddDebugNodeData(Label);
	Label += FString::Printf(TEXT(" Left: %.1f%% Right: %.1f%%"), LeftHandState.EffectiveAlpha * 100.f, RightHandState.EffectiveAlpha * 100.f);
	DebugData.AddDebugItem(Label);
	ComponentPose.GatherDebugData(DebugData);
}
