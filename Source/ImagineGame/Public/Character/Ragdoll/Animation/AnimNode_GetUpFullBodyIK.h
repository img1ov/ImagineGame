#pragma once

#include "BoneControllers/AnimNode_SkeletalControlBase.h"
#include "Engine/EngineTypes.h"
#include "Misc/Optional.h"

#include "AnimNode_GetUpFullBodyIK.generated.h"

class UPrimitiveComponent;
class USkeletalMesh;
class USkeletalMeshComponent;
class UWorld;
struct FAnimInstanceProxy;
struct FCollisionQueryParams;

/**
 * Independent get-up slope alignment and local limb contact IK node.
 *
 * Stage A (Body): GTA5 CRootSlopeFixupIkSolver-style distance-gated 6-point terrain probing
 * applies bounded Pitch/Roll slope rotation around root plus damped pelvis height projection
 * and uphill clearance protection, with smooth attach/detach blending and monotonic standing fade.
 * Stage B (Limbs): TraversalHandIK-style surface-local contact smoothing + analytical two-bone IK
 * with unweighted local rotation detach recovery (never pulls pelvis or spine).
 */
USTRUCT(BlueprintInternalUseOnly)
struct IMAGINEGAME_API FAnimNode_GetUpFullBodyIK : public FAnimNode_SkeletalControlBase
{
	GENERATED_BODY()

public:
	FAnimNode_GetUpFullBodyIK();

	static bool IsSupportedAlphaInput(EAnimAlphaInputType InputType)
	{
		return InputType == EAnimAlphaInputType::Float || InputType == EAnimAlphaInputType::Curve;
	}

	// -------------------------------------------------------------------------
	// Body Region
	// -------------------------------------------------------------------------

	UPROPERTY(EditAnywhere, Category = "Body", meta = (NeverAsPin, ValidEnumValues = "Float,Curve"))
	EAnimAlphaInputType BodyAlphaInputType = EAnimAlphaInputType::Float;

	/** Whole-body slope alignment weight. Zero disables body grounding. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Body", meta = (PinShownByDefault, ClampMin = "0", ClampMax = "1"))
	float BodyAlpha = 0.f;

	UPROPERTY(EditAnywhere, Category = "Body", AdvancedDisplay, meta = (NeverAsPin))
	FInputScaleBias BodyAlphaScaleBias;

	/** Curve mode reads the current input pose. A missing curve targets zero. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Body", meta = (PinShownByDefault))
	FName BodyAlphaCurveName = NAME_None;

	UPROPERTY(EditAnywhere, Category = "Body", AdvancedDisplay, meta = (NeverAsPin))
	FInputScaleBiasClamp BodyAlphaScaleBiasClamp;

	/** Optional current-pose curve controlling slope alignment (1 = lie on slope, 0 = upright standing). None uses monotonic pelvis-to-feet height fade. */
	UPROPERTY(EditAnywhere, Category = "Body", meta = (NeverAsPin))
	FName SlopeWeightCurve = NAME_None;

	/** Normalized pelvis-to-feet height ratio where automatic monotonic slope alignment begins fading back to upright. */
	UPROPERTY(EditAnywhere, Category = "Body", AdvancedDisplay, meta = (NeverAsPin, ClampMin = "0", ClampMax = "1"))
	float StandingFadeStart = 0.65f;

	/** Normalized pelvis-to-feet height ratio where automatic monotonic slope alignment finishes returning upright. */
	UPROPERTY(EditAnywhere, Category = "Body", AdvancedDisplay, meta = (NeverAsPin, ClampMin = "0", ClampMax = "1"))
	float StandingFadeEnd = 0.95f;

	// -------------------------------------------------------------------------
	// Skeleton Mapping (Set once per skeleton)
	// -------------------------------------------------------------------------

	UPROPERTY(EditAnywhere, Category = "Skeleton", meta = (NeverAsPin))
	FBoneReference PelvisBone;

	/** Optional head bone included in zero-raycast slope clearance checks (prevents supine helmet/upper-back clipping). */
	UPROPERTY(EditAnywhere, Category = "Skeleton", meta = (NeverAsPin))
	FBoneReference HeadBone;

	/** Exactly six probe bones in GTA5 order: left/right clavicle, left/right thigh, left/right calf. */
	UPROPERTY(EditAnywhere, Category = "Skeleton", meta = (NeverAsPin))
	TArray<FBoneReference> GroundProbeBones;

	// -------------------------------------------------------------------------
	// Slope Alignment & Smoothing (GTA5 CRootSlopeFixupIkSolver)
	// -------------------------------------------------------------------------

	/** Maximum forward/backward slope tilt applied to the body, in degrees (GTA5 default: 43 deg). */
	UPROPERTY(EditAnywhere, Category = "Slope Alignment", meta = (NeverAsPin, ClampMin = "0", ClampMax = "60", Units = "deg"))
	float MaxSlopePitchAngle = 43.f;

	/** Maximum side-to-side slope tilt applied to the body, in degrees (GTA5 default: 43 deg). */
	UPROPERTY(EditAnywhere, Category = "Slope Alignment", meta = (NeverAsPin, ClampMin = "0", ClampMax = "60", Units = "deg"))
	float MaxSlopeRollAngle = 43.f;

	/** Minimum root world displacement required before re-probing the 6 body ground points (GTA5 default: 25 cm). Zero probes every frame. */
	UPROPERTY(EditAnywhere, Category = "Slope Alignment", meta = (NeverAsPin, ClampMin = "0", Units = "cm"))
	float ReprobeDistanceThreshold = 25.f;

	/** Maximum normal angle difference allowed between upper-body and lower-body ground planes, in degrees. */
	UPROPERTY(EditAnywhere, Category = "Slope Alignment", AdvancedDisplay, meta = (NeverAsPin, ClampMin = "0", ClampMax = "45", Units = "deg"))
	float PlaneAgreementAngle = 15.f;

	/** When upper and lower planes disagree (e.g. stairs), fit a single least-squares ramp plane across the distance-gated 6-point hits instead of falling back to world Up. */
	UPROPERTY(EditAnywhere, Category = "Slope Alignment", AdvancedDisplay, meta = (NeverAsPin))
	bool bAllowLeastSquaresFallback = true;

	/** Seconds to ease from the input pose into slope alignment when body grounding activates (syncs with ragdoll snapshot blend-out). Zero attaches immediately. */
	UPROPERTY(EditAnywhere, Category = "Slope Alignment", meta = (NeverAsPin, ClampMin = "0", Units = "s"))
	float BodyAttachBlendTime = 0.2f;

	/** Seconds to ease the last body alignment back to the current animation pose when ground is lost or body weight exits abruptly. Zero restores immediately. */
	UPROPERTY(EditAnywhere, Category = "Slope Alignment", meta = (NeverAsPin, ClampMin = "0", Units = "s"))
	float BodyDetachBlendTime = 0.25f;

	/** Maximum angular slew rate when the locked ground normal updates after root movement, in degrees per second. */
	UPROPERTY(EditAnywhere, Category = "Slope Alignment", AdvancedDisplay, meta = (NeverAsPin, ClampMin = "0", Units = "deg/s"))
	float NormalTurnSpeed = 60.f;

	/** Maximum upward pelvis offset along the ground normal to prevent sinking into uphill slopes or steps, in cm. Zero disables upward lift. */
	UPROPERTY(EditAnywhere, Category = "Slope Alignment", meta = (NeverAsPin, ClampMin = "0", ClampMax = "100", Units = "cm"))
	float MaxPelvisLift = 45.f;

	/** Maximum downward pelvis offset along the ground normal to settle a floating capsule bottom onto a slope, in cm. Keep small (~6 cm) so pelvis never presses into slopes; zero disables. */
	UPROPERTY(EditAnywhere, Category = "Slope Alignment", meta = (NeverAsPin, ClampMin = "0", ClampMax = "100", Units = "cm"))
	float MaxPelvisDrop = 6.f;

	/** Exponential damping speed for pelvis height adjustments (1/seconds). Higher is snappier; zero follows immediately. */
	UPROPERTY(EditAnywhere, Category = "Slope Alignment", meta = (NeverAsPin, ClampMin = "0"))
	float PelvisHeightInterpSpeed = 12.f;

	/** Minimum surface clearance preserved for pelvis, head, and hit probe bones (capped by each bone's authored height above root), in cm. */
	UPROPERTY(EditAnywhere, Category = "Slope Alignment", AdvancedDisplay, meta = (NeverAsPin, ClampMin = "0", ClampMax = "40", Units = "cm"))
	float MinBodyGroundClearance = 24.f;

	/** Upper-body (clavicle) probe start distance opposite TraceDirection, in cm. Thighs use 0.75x and calves use 0.5x. */
	UPROPERTY(EditAnywhere, Category = "Slope Alignment", AdvancedDisplay, meta = (NeverAsPin, ClampMin = "1", Units = "cm"))
	float BodyTraceUpDistance = 200.f;

	/** Upper-body (clavicle) probe end distance along TraceDirection, in cm. Thighs use 0.67x and calves use 0.5x. */
	UPROPERTY(EditAnywhere, Category = "Slope Alignment", AdvancedDisplay, meta = (NeverAsPin, ClampMin = "1", Units = "cm"))
	float BodyTraceDownDistance = 300.f;

	/** Sphere sweep radius for the six body ground probes, in cm. Zero performs a line trace. */
	UPROPERTY(EditAnywhere, Category = "Slope Alignment", AdvancedDisplay, meta = (NeverAsPin, ClampMin = "0", Units = "cm"))
	float BodyTraceRadius = 15.f;

	// -------------------------------------------------------------------------
	// Left Hand
	// -------------------------------------------------------------------------

	UPROPERTY(EditAnywhere, Category = "Left Hand", meta = (NeverAsPin, DisplayName = "Left Hand Alpha Input Type", ValidEnumValues = "Float,Curve"))
	EAnimAlphaInputType LeftAlphaInputType = EAnimAlphaInputType::Float;

	/** Independent left-arm contact IK weight. May be bound directly to an animation curve. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Left Hand", meta = (PinShownByDefault, DisplayName = "Left Hand Alpha", ClampMin = "0", ClampMax = "1"))
	float LeftAlpha = 0.f;

	/** Curve mode reads this curve from the current input pose. A missing curve disables this side. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Left Hand", meta = (PinShownByDefault, DisplayName = "Left Hand Alpha Curve Name"))
	FName LeftAlphaCurveName = NAME_None;

	/** Optional socket attached directly to the left hand bone (recommended for accurate palm contact). */
	UPROPERTY(EditAnywhere, Category = "Left Hand", meta = (NeverAsPin))
	FName LeftPalmSocket = NAME_None;

	UPROPERTY(EditAnywhere, Category = "Left Hand", AdvancedDisplay, meta = (NeverAsPin, DisplayName = "Left Hand Bone"))
	FBoneReference LeftHand;

	UPROPERTY(EditAnywhere, Category = "Left Hand", AdvancedDisplay, meta = (NeverAsPin, DisplayName = "Left Hand Alpha Scale Bias"))
	FInputScaleBias LeftAlphaScaleBias;

	UPROPERTY(EditAnywhere, Category = "Left Hand", AdvancedDisplay, meta = (NeverAsPin, DisplayName = "Left Hand Alpha Scale Bias Clamp"))
	FInputScaleBiasClamp LeftAlphaScaleBiasClamp;

	// -------------------------------------------------------------------------
	// Right Hand
	// -------------------------------------------------------------------------

	UPROPERTY(EditAnywhere, Category = "Right Hand", meta = (NeverAsPin, DisplayName = "Right Hand Alpha Input Type", ValidEnumValues = "Float,Curve"))
	EAnimAlphaInputType RightAlphaInputType = EAnimAlphaInputType::Float;

	/** Independent right-arm contact IK weight. May be bound directly to an animation curve. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Right Hand", meta = (PinShownByDefault, DisplayName = "Right Hand Alpha", ClampMin = "0", ClampMax = "1"))
	float RightAlpha = 0.f;

	/** Curve mode reads this curve from the current input pose. A missing curve disables this side. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Right Hand", meta = (PinShownByDefault, DisplayName = "Right Hand Alpha Curve Name"))
	FName RightAlphaCurveName = NAME_None;

	/** Optional socket attached directly to the right hand bone (recommended for accurate palm contact). */
	UPROPERTY(EditAnywhere, Category = "Right Hand", meta = (NeverAsPin))
	FName RightPalmSocket = NAME_None;

	UPROPERTY(EditAnywhere, Category = "Right Hand", AdvancedDisplay, meta = (NeverAsPin, DisplayName = "Right Hand Bone"))
	FBoneReference RightHand;

	UPROPERTY(EditAnywhere, Category = "Right Hand", AdvancedDisplay, meta = (NeverAsPin, DisplayName = "Right Hand Alpha Scale Bias"))
	FInputScaleBias RightAlphaScaleBias;

	UPROPERTY(EditAnywhere, Category = "Right Hand", AdvancedDisplay, meta = (NeverAsPin, DisplayName = "Right Hand Alpha Scale Bias Clamp"))
	FInputScaleBiasClamp RightAlphaScaleBiasClamp;

	// -------------------------------------------------------------------------
	// Feet (Optional — leave FootAlpha at 0 when downstream FootPlacement handles feet)
	// -------------------------------------------------------------------------

	UPROPERTY(EditAnywhere, Category = "Feet", meta = (NeverAsPin, ValidEnumValues = "Float,Curve"))
	EAnimAlphaInputType FootAlphaInputType = EAnimAlphaInputType::Float;

	/** Optional foot contact IK weight. Leave at zero when external FootPlacement runs after this node. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Feet", meta = (PinHiddenByDefault, ClampMin = "0", ClampMax = "1"))
	float FootAlpha = 0.f;

	/** Curve mode reads this curve from the current input pose. A missing curve disables foot IK. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Feet", meta = (PinHiddenByDefault))
	FName FootAlphaCurveName = NAME_None;

	UPROPERTY(EditAnywhere, Category = "Feet", AdvancedDisplay, meta = (NeverAsPin))
	FInputScaleBias FootAlphaScaleBias;

	UPROPERTY(EditAnywhere, Category = "Feet", AdvancedDisplay, meta = (NeverAsPin))
	FInputScaleBiasClamp FootAlphaScaleBiasClamp;

	UPROPERTY(EditAnywhere, Category = "Feet", AdvancedDisplay, meta = (NeverAsPin))
	FBoneReference LeftFoot;

	UPROPERTY(EditAnywhere, Category = "Feet", AdvancedDisplay, meta = (NeverAsPin))
	FBoneReference RightFoot;

	/** Optional sole socket attached directly to LeftFoot. None derives sole offset from the reference pose. */
	UPROPERTY(EditAnywhere, Category = "Feet", AdvancedDisplay, meta = (NeverAsPin))
	FName LeftSoleSocket = NAME_None;

	/** Optional sole socket attached directly to RightFoot. None derives sole offset from the reference pose. */
	UPROPERTY(EditAnywhere, Category = "Feet", AdvancedDisplay, meta = (NeverAsPin))
	FName RightSoleSocket = NAME_None;

	/** Maximum 3D distance from the pre-IK foot sole to an accepted surface target, in cm (independent of MaxHandCorrectionDistance). */
	UPROPERTY(EditAnywhere, Category = "Feet", AdvancedDisplay, meta = (NeverAsPin, ClampMin = "0.01", Units = "cm"))
	float MaxFootCorrectionDistance = 35.f;

	/** Minimum knee (mid-joint) height above the foot contact plane along the surface normal, in cm. Gently biases upright/kneeling knee pole upward (skipped when knee bends downward while prone); zero disables. */
	UPROPERTY(EditAnywhere, Category = "Feet", AdvancedDisplay, meta = (NeverAsPin, ClampMin = "0", ClampMax = "25", Units = "cm"))
	float KneeGroundClearance = 4.f;

	// -------------------------------------------------------------------------
	// Limb Contact & Analytical Two-Bone IK (TraversalHandIK Pattern)
	// -------------------------------------------------------------------------

	/** Seconds to ease from the current pre-IK contact point into a newly acquired surface contact. Zero attaches immediately. */
	UPROPERTY(EditAnywhere, Category = "Limb Contact", meta = (NeverAsPin, ClampMin = "0", Units = "s"))
	float AttachBlendTime = 0.1f;

	/** Seconds to fade the last limb correction back to the current animation pose after contact loss. Zero restores immediately. */
	UPROPERTY(EditAnywhere, Category = "Limb Contact", meta = (NeverAsPin, ClampMin = "0", Units = "s"))
	float DetachBlendTime = 0.1f;

	/** Exponential follow rate for changing contact targets in surface-local space (1/seconds). Higher is faster; zero follows immediately. */
	UPROPERTY(EditAnywhere, Category = "Limb Contact", meta = (NeverAsPin, ClampMin = "0"))
	float TargetInterpSpeed = 20.f;

	/** Maximum 3D distance from the pre-IK contact point to an accepted surface target, in cm. */
	UPROPERTY(EditAnywhere, Category = "Limb Contact", meta = (NeverAsPin, ClampMin = "0.01", Units = "cm"))
	float MaxHandCorrectionDistance = 30.f;

	/** Release a tracked contact if its cached target drifts farther from the pre-IK contact point, in cm. Keep at least MaxHandCorrectionDistance. */
	UPROPERTY(EditAnywhere, Category = "Limb Contact", meta = (NeverAsPin, ClampMin = "0.01", Units = "cm"))
	float ContactBreakDistance = 55.f;

	/** Maximum wrist tilt applied to align a planted hand to a sloped contact surface relative to the body-aligned pose, in degrees. Zero disables wrist slope alignment. */
	UPROPERTY(EditAnywhere, Category = "Limb Contact", meta = (NeverAsPin, ClampMin = "0", ClampMax = "60", Units = "deg"))
	float MaxHandSlopeAngle = 35.f;

	UPROPERTY(EditAnywhere, Category = "Limb Contact", meta = (NeverAsPin))
	TEnumAsByte<ECollisionChannel> TraceChannel = ECC_Visibility;

	/** Limb sweep starts this far opposite TraceDirection from each pre-IK contact point, in cm. */
	UPROPERTY(EditAnywhere, Category = "Limb Contact", AdvancedDisplay, meta = (NeverAsPin, ClampMin = "0.01", Units = "cm"))
	float TraceUpDistance = 35.f;

	/** Limb sweep ends this far along TraceDirection from each pre-IK contact point, in cm. */
	UPROPERTY(EditAnywhere, Category = "Limb Contact", AdvancedDisplay, meta = (NeverAsPin, ClampMin = "0.01", Units = "cm"))
	float TraceDownDistance = 35.f;

	/** Sphere sweep radius for hand/foot probes, in cm. Zero performs a line trace. */
	UPROPERTY(EditAnywhere, Category = "Limb Contact", AdvancedDisplay, meta = (NeverAsPin, ClampMin = "0", Units = "cm"))
	float VerticalTraceRadius = 7.5f;

	/** World-space probe direction; normalized at runtime. */
	UPROPERTY(EditAnywhere, Category = "Limb Contact", AdvancedDisplay, meta = (NeverAsPin))
	FVector TraceDirection = FVector::DownVector;

	/** Minimum dot product between support surface normal and -TraceDirection. */
	UPROPERTY(EditAnywhere, Category = "Limb Contact", AdvancedDisplay, meta = (NeverAsPin, ClampMin = "0", ClampMax = "1"))
	float MinSupportNormalDot = 0.5f;

	UPROPERTY(EditAnywhere, Category = "Limb Contact", AdvancedDisplay, meta = (NeverAsPin))
	bool bTraceComplex = false;

	/** Maximum shoulder-to-wrist reach as a fraction of combined arm length. Bones never stretch. */
	UPROPERTY(EditAnywhere, Category = "Limb Contact", AdvancedDisplay, meta = (NeverAsPin, ClampMin = "0.01", ClampMax = "1"))
	float MaxArmReachRatio = 0.98f;

	/** Maximum hip-to-ankle reach as a fraction of combined leg length. Bones never stretch. */
	UPROPERTY(EditAnywhere, Category = "Limb Contact", AdvancedDisplay, meta = (NeverAsPin, ClampMin = "0.01", ClampMax = "1"))
	float MaxLegReachRatio = 1.f;

	bool AreGroundingSettingsValid() const;

	virtual void Initialize_AnyThread(const FAnimationInitializeContext& Context) override;
	virtual bool HasPreUpdate() const override { return true; }
	virtual void PreUpdate(const UAnimInstance* InAnimInstance) override;
	virtual void GatherDebugData(FNodeDebugData& DebugData) override;

protected:
	virtual void UpdateInternal(const FAnimationUpdateContext& Context) override;
	virtual void InitializeBoneReferences(const FBoneContainer& RequiredBones) override;
	virtual bool IsValidToEvaluate(const USkeleton* Skeleton, const FBoneContainer& RequiredBones) override;
	virtual void EvaluateSkeletalControl_AnyThread(
	    FComponentSpacePoseContext& Output, TArray<FBoneTransform>& OutBoneTransforms) override;

private:
	struct FContactSettings
	{
		float TraceUp = 0.f;
		float TraceDown = 0.f;
		float Radius = 0.f;
		float MaxCorrection = 0.f;
		float MaxFootCorrection = 0.f;
		float BreakDistance = 0.f;
		float MinNormalDot = 0.f;
		FVector Direction = FVector::ZeroVector;
		ECollisionChannel Channel = ECC_Visibility;
		bool bComplex = false;

		bool IsValid() const;
		bool operator==(const FContactSettings& Other) const;
	};

	struct FLimbContact
	{
		void Reset() { *this = FLimbContact(); }

		TWeakObjectPtr<UPrimitiveComponent> Surface;
		FVector PointLocal = FVector::ZeroVector;
		FVector NormalLocal = FVector::UpVector;
		double StartTime = -1.0;
		double LastValidHitTime = -1.0;
		double LastUpdateTime = -1.0;
	};

	struct FLimbPose
	{
		FTransform Upper = FTransform::Identity;
		FTransform Mid = FTransform::Identity;
		FTransform End = FTransform::Identity;
	};

	struct FLimbCorrection
	{
		FQuat Upper = FQuat::Identity;
		FQuat Mid = FQuat::Identity;
		FQuat End = FQuat::Identity;

		void Reset()
		{
			Upper = FQuat::Identity;
			Mid = FQuat::Identity;
			End = FQuat::Identity;
		}
	};

	struct FProbeDebugData
	{
		FVector Start = FVector::ZeroVector;
		FVector End = FVector::ZeroVector;
		FVector HitPoint = FVector::ZeroVector;
		FVector HitNormal = FVector::ZeroVector;
		bool bHasProbe = false;
		bool bBlockingHit = false;
		bool bAccepted = false;
		bool bReused = false;
	};

	struct FAlphaState
	{
		void Reset() { *this = FAlphaState(); }

		EAnimAlphaInputType AlphaInputType = EAnimAlphaInputType::Float;
		FName AlphaCurveName = NAME_None;
		uint64 LastAlphaUpdateCounter = MAX_uint64;
		float EffectiveAlpha = 0.f;
		bool bInputChanged = false;
	};

	struct FLimbGoalSnapshot
	{
		void Reset() { *this = FLimbGoalSnapshot(); }

		FCompactPoseBoneIndex UpperIndex = FCompactPoseBoneIndex(INDEX_NONE);
		FCompactPoseBoneIndex MidIndex = FCompactPoseBoneIndex(INDEX_NONE);
		FCompactPoseBoneIndex EndIndex = FCompactPoseBoneIndex(INDEX_NONE);
		FTransform UpperCS = FTransform::Identity;
		FTransform MidCS = FTransform::Identity;
		FTransform EndCS = FTransform::Identity;
		bool bValid = false;
	};

	class FLimbState : public FAlphaState
	{
	public:
		void ResetContact()
		{
			Contact.Reset();
			PreIKContactWorld.Reset();
			ContactTargetWorld.Reset();
			ContactSurfaceToWorld = FTransform::Identity;
			ProbeDebug = FProbeDebugData();
			GoalSnapshot.Reset();
			ResetPositionSmoothing();
			ResetRecovery();
		}

		void ResetRecovery()
		{
			FootNormalWorld.Reset();
			LastNormalUpdateCounter = MAX_uint64;
			bHasIKCorrection = false;
			bHadContact = false;
			bDetaching = false;
			bDetachByAlphaDrop = false;
			DetachStartAlpha = 0.f;
			LastAppliedAlpha = 0.f;
			DetachElapsedTime = 0.f;
			LastDetachUpdateCounter = MAX_uint64;
			LastCorrection.Reset();
			DetachCorrection.Reset();
		}

		void ResetPositionSmoothing()
		{
			AttachStartLocal.Reset();
			SmoothedTargetLocal = FVector::ZeroVector;
			SmoothedNormalLocal = FVector::UpVector;
			AttachElapsedTime = 0.f;
			LastPositionUpdateCounter = MAX_uint64;
		}

		FVector FootUpLocal = FVector::UpVector;
		TOptional<FVector> FootNormalWorld;
		uint64 LastNormalUpdateCounter = MAX_uint64;
		FLimbContact Contact;
		FProbeDebugData ProbeDebug;
		FLimbGoalSnapshot GoalSnapshot;
		TOptional<FVector> ContactOffsetLocal;
		TOptional<FVector> PreIKContactWorld;
		TOptional<FVector> ContactTargetWorld;
		// Value snapshot from the actual contacted surface; evaluation never reads the component.
		FTransform ContactSurfaceToWorld = FTransform::Identity;
		TOptional<FVector> AttachStartLocal;
		FVector SmoothedTargetLocal = FVector::ZeroVector;
		FVector SmoothedNormalLocal = FVector::UpVector;
		float AttachElapsedTime = 0.f;
		uint64 LastPositionUpdateCounter = MAX_uint64;
		// Unweighted local rotation deltas preserve live animation and bone lengths during detach recovery.
		FLimbCorrection LastCorrection;
		FLimbCorrection DetachCorrection;
		float DetachElapsedTime = 0.f;
		float DetachStartAlpha = 0.f;
		float LastAppliedAlpha = 0.f;
		uint64 LastDetachUpdateCounter = MAX_uint64;
		bool bHasIKCorrection = false;
		bool bHadContact = false;
		bool bDetaching = false;
		bool bDetachByAlphaDrop = false;
		FName BoneName = NAME_None;
		FName SocketName = NAME_None;
	};

	struct FBodyProbe
	{
		void ResetRuntime()
		{
			SampleWorld.Reset();
			Point = FVector::ZeroVector;
			Normal = FVector::UpVector;
			Start = FVector::ZeroVector;
			End = FVector::ZeroVector;
			bProbed = false;
			bHit = false;
		}

		FBoneReference Bone;
		TOptional<FVector> SampleWorld;
		FVector Point = FVector::ZeroVector;
		FVector Normal = FVector::UpVector;
		FVector Start = FVector::ZeroVector;
		FVector End = FVector::ZeroVector;
		bool bProbed = false;
		bool bHit = false;
	};

	struct FGroundingState
	{
		void Reset(const FVector& InUp = FVector::UpVector)
		{
			*this = FGroundingState();
			PlaneNormal = InUp;
			SmoothedNormal = InUp;
		}

		void ResetAttach()
		{
			bWasAligned = false;
			AttachElapsedTime = 0.f;
			MinAutoSlopeWeight = 1.f;
			SmoothedHeightOffset = 0.f;
			bStandingComplete = false;
		}

		void ResetDetach()
		{
			bDetaching = false;
			DetachElapsedTime = 0.f;
			DetachRotation = FQuat::Identity;
			DetachOffsetWorld = FVector::ZeroVector;
		}

		TOptional<FVector> RootSampleWorld;
		FVector LastProbeRootWorld = FVector::ZeroVector;
		FVector PlanePoint = FVector::ZeroVector;
		FVector PlaneNormal = FVector::UpVector;
		FVector SmoothedNormal = FVector::UpVector;
		double LastPlaneTime = -1.0;
		float SlopeWeight = 0.f;
		float MinAutoSlopeWeight = 1.f;
		float SmoothedHeightOffset = 0.f;
		float AttachElapsedTime = 0.f;
		float DetachElapsedTime = 0.f;
		float LastAppliedBlendWeight = 0.f;
		FQuat LastAppliedRotation = FQuat::Identity;
		FQuat DetachRotation = FQuat::Identity;
		FVector LastAppliedOffsetWorld = FVector::ZeroVector;
		FVector DetachOffsetWorld = FVector::ZeroVector;
		uint64 LastSolveUpdate = MAX_uint64;
		bool bHasProbeAnchor = false;
		bool bHasPlane = false;
		bool bWasAligned = false;
		bool bDetaching = false;
		bool bStandingComplete = false;
	};

	// Lifecycle & contact helpers (AnimNode_GetUpFullBodyIK.cpp)
	void Reset();
	FContactSettings MakeContactSettings() const;
	bool UpdateContact(FLimbState& Limb, const UWorld& World, const FCollisionQueryParams& Params,
	    const FVector& ContactWorld, double Now, bool bFoot);
	void UpdateLimbContact(FLimbState& Limb, const USkeletalMeshComponent& Mesh, const FBoneReference& Bone,
	    FName Socket, const FCollisionQueryParams& Params, double Now, bool bFoot = false);
	void EvaluateRegionAlphas(const FComponentSpacePoseContext& Output);
	float EvaluateAlpha(const FComponentSpacePoseContext& Output, FAlphaState& State, EAnimAlphaInputType InputType,
	    float InputAlpha, FName CurveName, const FInputScaleBias& ScaleBias, FInputScaleBiasClamp& ScaleBiasClamp);
	FVector InterpolateContactTarget(FLimbState& Limb, const FVector& ContactWorld, FVector& OutSmoothedNormalWorld,
	    float& OutAttachWeight);
	bool SolveLimbTwoBoneIK(FLimbState& Limb, bool bIsFoot, const FTransform& ComponentToWorld,
	    const FVector& ReferenceNormalWorld, const FVector& Sample, const FVector& ContactPointCS,
	    FTransform& Upper, FTransform& Mid, FTransform& End);
	bool ApplyDetachRecovery(FLimbState& Limb, bool bHasContact, float LimbAlpha, const FLimbPose& InputLocal,
	    FLimbPose& SolvedLocal, float& OutFinalBlendWeight);
	void UpdateFootOrientationGoal(FLimbState& Limb, const FTransform& ComponentToWorld, const FTransform& FootCS,
	    float FootWeight, FQuat& OutGoalRotationCS, float& OutRotationAlpha);
	void EvaluateLimbIK(FComponentSpacePoseContext& Working, FLimbState& Limb, const FBoneReference& Bone,
	    bool bIsFoot, float LimbAlpha, const FVector& ReferenceNormalWorld);
	const TCHAR* DescribeLimbContact(const FLimbState& Limb) const;
	void SubmitDebug(const AActor* Owner) const;

	// Grounding helpers (AnimNode_GetUpFullBodyIK_Grounding.cpp)
	void ProbeGround(const USkeletalMeshComponent& Mesh, const FCollisionQueryParams& Params, double Now);
	void CaptureBodySamples(FComponentSpacePoseContext& Output);
	float ComputeTargetPelvisHeightOffset(FComponentSpacePoseContext& Input, const FBoneContainer& Bones,
	    const FTransform& ComponentToWorld, const FVector& RootWorld, const FVector& PelvisWorld, const FVector& Up,
	    const FQuat& AppliedRotation, float SlopeWeight) const;
	bool AlignBodyToSlope(FComponentSpacePoseContext& Input, FComponentSpacePoseContext& Working,
	    FQuat& OutAppliedRotation, FBoneTransform& OutPelvisTransform);
	void BuildOutput(bool bHasBodyTransform, const FBoneTransform& PelvisTransform,
	    TArray<FBoneTransform>& OutBoneTransforms) const;

	// Region & grounding state
	TArray<FBodyProbe> BodyProbes;
	FGroundingState Grounding;
	FAlphaState BodyAlphaState;
	FAlphaState FootAlphaState;
	FLimbState LeftHandState;
	FLimbState RightHandState;
	FLimbState LeftFootState;
	FLimbState RightFootState;
	float ReferenceStandingHeight = 90.f;

	// Game-thread identity snapshots (never dereferenced on worker threads)
	TWeakObjectPtr<const USkeletalMeshComponent> SourceMesh;
	TWeakObjectPtr<const UAnimInstance> SourceAnimInstance;
	TWeakObjectPtr<const USkeletalMesh> SourceMeshAsset;
	FContactSettings CachedContactSettings;
	FGraphTraversalCounter UpdateCounter;
	double LastPreUpdateTime = -1.0;
	uint64 AnimationUpdateCounter = 0;
	uint64 LastPreUpdateAnimationCounter = 0;
	float UpdateDeltaTime = 0.f;
	bool bDebugObserving = false;
};
