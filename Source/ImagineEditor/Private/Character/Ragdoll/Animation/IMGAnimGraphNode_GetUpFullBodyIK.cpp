#include "Character/Ragdoll/Animation/IMGAnimGraphNode_GetUpFullBodyIK.h"

#include "Animation/Skeleton.h"
#include "DetailCategoryBuilder.h"
#include "DetailLayoutBuilder.h"
#include "EdGraph/EdGraphPin.h"
#include "Kismet2/BlueprintEditorUtils.h"
#include "Kismet2/CompilerResultsLog.h"
#include "PropertyHandle.h"
#include "ScopedTransaction.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(IMGAnimGraphNode_GetUpFullBodyIK)

#define LOCTEXT_NAMESPACE "IMGAnimGraphNode_GetUpFullBodyIK"

FText UIMGAnimGraphNode_GetUpFullBodyIK::GetNodeTitle(ENodeTitleType::Type TitleType) const
{
	return GetControllerDescription();
}

FText UIMGAnimGraphNode_GetUpFullBodyIK::GetControllerDescription() const
{
	return LOCTEXT("Title", "Get Up Full Body IK");
}

FText UIMGAnimGraphNode_GetUpFullBodyIK::GetTooltipText() const
{
	return LOCTEXT("Tooltip",
	    "Independent get-up slope alignment and local limb contact IK. Body, Left Hand, Right Hand, and optional Feet have independent Float/Curve weights. "
	    "GTA5-style distance-gated 6-point terrain probing applies bounded Pitch/Roll slope rotation with damped pelvis height projection and uphill clearance protection, "
	    "paired with TraversalHandIK-style surface-local analytical two-bone limb contact IK. Keep Base Alpha at 1, place after the recovery pose/slot blend, "
	    "and leave Foot Alpha at 0 when downstream FootPlacement handles feet. Use IMG.Ragdoll.DebugDraw 1 or 2 to inspect ground planes and limb contacts.");
}

FString UIMGAnimGraphNode_GetUpFullBodyIK::GetNodeCategory() const
{
	return TEXT("Animation|IK");
}

void UIMGAnimGraphNode_GetUpFullBodyIK::ValidateAnimNodeDuringCompilation(USkeleton* ForSkeleton,
    FCompilerResultsLog& MessageLog)
{
	Super::ValidateAnimNodeDuringCompilation(ForSkeleton, MessageLog);

	const auto ValidateRegionAlpha = [this, &MessageLog](EAnimAlphaInputType InputType, FName CurveProperty,
	                                                     FName CurveName, const TCHAR* RegionLabel)
	{
		if (!FAnimNode_GetUpFullBodyIK::IsSupportedAlphaInput(InputType))
		{
			MessageLog.Error(*FString::Printf(TEXT("@@ supports only Float or Curve alpha for %s."), RegionLabel), this);
			return false;
		}
		if (InputType == EAnimAlphaInputType::Curve)
		{
			const UEdGraphPin* CurvePin = FindPin(CurveProperty);
			const bool bDynamicCurveName = HasBinding(CurveProperty) || (CurvePin && !CurvePin->LinkedTo.IsEmpty());
			const FName DefaultCurveName = CurvePin ? FName(*CurvePin->GetDefaultAsString()) : CurveName;
			if (!bDynamicCurveName && DefaultCurveName.IsNone())
			{
				MessageLog.Warning(*FString::Printf(TEXT("@@ has no alpha curve name for %s."), RegionLabel), this);
			}
		}
		return true;
	};

	ValidateRegionAlpha(Node.BodyAlphaInputType,
	    GET_MEMBER_NAME_CHECKED(FAnimNode_GetUpFullBodyIK, BodyAlphaCurveName), Node.BodyAlphaCurveName, TEXT("Body"));
	ValidateRegionAlpha(Node.FootAlphaInputType,
	    GET_MEMBER_NAME_CHECKED(FAnimNode_GetUpFullBodyIK, FootAlphaCurveName), Node.FootAlphaCurveName, TEXT("Feet"));
	const bool bLeftInputSupported = ValidateRegionAlpha(Node.LeftAlphaInputType,
	    GET_MEMBER_NAME_CHECKED(FAnimNode_GetUpFullBodyIK, LeftAlphaCurveName), Node.LeftAlphaCurveName, TEXT("Left Hand"));
	const bool bRightInputSupported = ValidateRegionAlpha(Node.RightAlphaInputType,
	    GET_MEMBER_NAME_CHECKED(FAnimNode_GetUpFullBodyIK, RightAlphaCurveName), Node.RightAlphaCurveName, TEXT("Right Hand"));

	if (bLeftInputSupported && bRightInputSupported && !Node.LeftHand.BoneName.IsNone() &&
	    Node.LeftHand.BoneName == Node.RightHand.BoneName)
	{
		MessageLog.Error(TEXT("@@ requires different wrist bones for Left Hand and Right Hand."), this);
	}

	const auto ValidatePositive = [this, &MessageLog](const TCHAR* Name, float Value, bool bAllowZero = false)
	{
		if (!FMath::IsFinite(Value) || (bAllowZero ? Value < 0.f : Value <= 0.f))
		{
			MessageLog.Error(*FString::Printf(TEXT("@@ %s must be finite and %s."), Name,
			    bAllowZero ? TEXT("non-negative") : TEXT("positive")), this);
		}
	};
	const auto ValidateRange = [this, &MessageLog](const TCHAR* Name, float Value, float MinVal, float MaxVal)
	{
		if (!FMath::IsFinite(Value) || Value < MinVal || Value > MaxVal)
		{
			MessageLog.Error(*FString::Printf(TEXT("@@ %s must be finite and between %.2f and %.2f."), Name, MinVal, MaxVal), this);
		}
	};

	// Body & Slope Alignment validation
	if (Node.GroundProbeBones.Num() != 6)
	{
		MessageLog.Error(TEXT("@@ Ground Probe Bones must contain exactly 6 entries (left/right clavicle, thigh, calf)."), this);
	}
	ValidateRange(TEXT("Max Slope Pitch Angle"), Node.MaxSlopePitchAngle, 0.f, 60.f);
	ValidateRange(TEXT("Max Slope Roll Angle"), Node.MaxSlopeRollAngle, 0.f, 60.f);
	ValidatePositive(TEXT("Reprobe Distance Threshold"), Node.ReprobeDistanceThreshold, true);
	ValidateRange(TEXT("Plane Agreement Angle"), Node.PlaneAgreementAngle, 0.f, 45.f);
	ValidatePositive(TEXT("Body Attach Blend Time"), Node.BodyAttachBlendTime, true);
	ValidatePositive(TEXT("Body Detach Blend Time"), Node.BodyDetachBlendTime, true);
	ValidatePositive(TEXT("Normal Turn Speed"), Node.NormalTurnSpeed, true);
	ValidateRange(TEXT("Max Pelvis Lift"), Node.MaxPelvisLift, 0.f, 100.f);
	ValidateRange(TEXT("Max Pelvis Drop"), Node.MaxPelvisDrop, 0.f, 100.f);
	ValidatePositive(TEXT("Pelvis Height Interp Speed"), Node.PelvisHeightInterpSpeed, true);
	ValidateRange(TEXT("Min Body Ground Clearance"), Node.MinBodyGroundClearance, 0.f, 40.f);
	ValidatePositive(TEXT("Body Trace Up Distance"), Node.BodyTraceUpDistance);
	ValidatePositive(TEXT("Body Trace Down Distance"), Node.BodyTraceDownDistance);
	ValidatePositive(TEXT("Body Trace Radius"), Node.BodyTraceRadius, true);
	ValidateRange(TEXT("Standing Fade Start"), Node.StandingFadeStart, 0.f, 1.f);
	ValidateRange(TEXT("Standing Fade End"), Node.StandingFadeEnd, 0.f, 1.f);
	if (FMath::IsFinite(Node.StandingFadeStart) && FMath::IsFinite(Node.StandingFadeEnd) &&
	    Node.StandingFadeEnd <= Node.StandingFadeStart + UE_KINDA_SMALL_NUMBER)
	{
		MessageLog.Error(TEXT("@@ Standing Fade End must be greater than Standing Fade Start."), this);
	}

	// Limb Contact validation
	ValidatePositive(TEXT("Attach Blend Time"), Node.AttachBlendTime, true);
	ValidatePositive(TEXT("Detach Blend Time"), Node.DetachBlendTime, true);
	ValidatePositive(TEXT("Target Interp Speed"), Node.TargetInterpSpeed, true);
	ValidatePositive(TEXT("Trace Up Distance"), Node.TraceUpDistance);
	ValidatePositive(TEXT("Trace Down Distance"), Node.TraceDownDistance);
	ValidatePositive(TEXT("Vertical Trace Radius"), Node.VerticalTraceRadius, true);
	if (Node.TraceDirection.ContainsNaN() || Node.TraceDirection.GetSafeNormal().IsNearlyZero())
	{
		MessageLog.Error(TEXT("@@ Trace Direction must be finite and non-zero."), this);
	}
	if (Node.TraceChannel >= ECC_MAX)
	{
		MessageLog.Error(TEXT("@@ Trace Channel must be a valid collision channel."), this);
	}
	ValidateRange(TEXT("Min Support Normal Dot"), Node.MinSupportNormalDot, 0.f, 1.f);
	ValidatePositive(TEXT("Max Hand Correction Distance"), Node.MaxHandCorrectionDistance);
	ValidatePositive(TEXT("Max Foot Correction Distance"), Node.MaxFootCorrectionDistance);
	ValidateRange(TEXT("Knee Ground Clearance"), Node.KneeGroundClearance, 0.f, 25.f);
	ValidatePositive(TEXT("Contact Break Distance"), Node.ContactBreakDistance);
	if (FMath::IsFinite(Node.ContactBreakDistance) && FMath::IsFinite(Node.MaxHandCorrectionDistance) &&
	    Node.ContactBreakDistance < Node.MaxHandCorrectionDistance)
	{
		MessageLog.Warning(TEXT("@@ Contact Break Distance is smaller than Max Hand Correction Distance; runtime clamps it to Max Hand Correction Distance."), this);
	}
	if (!FMath::IsFinite(Node.MaxArmReachRatio) || Node.MaxArmReachRatio <= 0.f || Node.MaxArmReachRatio > 1.f)
	{
		MessageLog.Error(TEXT("@@ Max Arm Reach Ratio must be finite, greater than zero, and at most one."), this);
	}
	ValidateRange(TEXT("Max Hand Slope Angle"), Node.MaxHandSlopeAngle, 0.f, 60.f);
	if (!FMath::IsFinite(Node.MaxLegReachRatio) || Node.MaxLegReachRatio <= 0.f || Node.MaxLegReachRatio > 1.f)
	{
		MessageLog.Error(TEXT("@@ Max Leg Reach Ratio must be finite, greater than zero, and at most one."), this);
	}

	// Skeleton bone hierarchy validation
	if (ForSkeleton && !ForSkeleton->HasAnyFlags(RF_NeedPostLoad))
	{
		const FReferenceSkeleton& Ref = ForSkeleton->GetReferenceSkeleton();
		const int32 PelvisIdx = Ref.FindBoneIndex(Node.PelvisBone.BoneName);
		if (PelvisIdx == INDEX_NONE)
		{
			MessageLog.Error(*FString::Printf(TEXT("@@ Pelvis Bone '%s' does not exist on the target skeleton."),
			    *Node.PelvisBone.BoneName.ToString()), this);
		}
		else
		{
			TSet<FName> UniqueEffectors;
			const auto ValidateDescendantEffector = [&](FName BoneName, const TCHAR* RoleLabel, bool bRequireTwoBoneChain)
			{
				const int32 BoneIdx = Ref.FindBoneIndex(BoneName);
				bool bIsDescendant = false;
				for (int32 Ancestor = BoneIdx; Ancestor != INDEX_NONE; Ancestor = Ref.GetParentIndex(Ancestor))
				{
					if (Ancestor == PelvisIdx)
					{
						bIsDescendant = true;
						break;
					}
				}
				if (BoneIdx == INDEX_NONE || !bIsDescendant || BoneIdx == PelvisIdx)
				{
					MessageLog.Error(*FString::Printf(TEXT("@@ %s bone '%s' must be a valid descendant of Pelvis '%s'."),
					    RoleLabel, *BoneName.ToString(), *Node.PelvisBone.BoneName.ToString()), this);
					return;
				}
				if (UniqueEffectors.Contains(BoneName))
				{
					MessageLog.Error(*FString::Printf(TEXT("@@ %s bone '%s' duplicates another effector bone; all effector bones must be unique."),
					    RoleLabel, *BoneName.ToString()), this);
					return;
				}
				UniqueEffectors.Add(BoneName);

				if (bRequireTwoBoneChain)
				{
					const int32 MidIdx = Ref.GetParentIndex(BoneIdx);
					const int32 UpperIdx = MidIdx != INDEX_NONE ? Ref.GetParentIndex(MidIdx) : INDEX_NONE;
					if (UpperIdx == INDEX_NONE)
					{
						MessageLog.Error(*FString::Printf(TEXT("@@ %s bone '%s' requires at least two parent bones for two-bone IK."),
						    RoleLabel, *BoneName.ToString()), this);
					}
				}
			};

			ValidateDescendantEffector(Node.LeftHand.BoneName, TEXT("Left Hand"), true);
			ValidateDescendantEffector(Node.RightHand.BoneName, TEXT("Right Hand"), true);
			ValidateDescendantEffector(Node.LeftFoot.BoneName, TEXT("Left Foot"), true);
			ValidateDescendantEffector(Node.RightFoot.BoneName, TEXT("Right Foot"), true);
			for (const TPair<FName, const TCHAR*> FootPair :
			     {TPair<FName, const TCHAR*>(Node.LeftFoot.BoneName, TEXT("Left Foot")),
			      TPair<FName, const TCHAR*>(Node.RightFoot.BoneName, TEXT("Right Foot"))})
			{
				const int32 FootIdx = Ref.FindBoneIndex(FootPair.Key);
				const int32 MidIdx = FootIdx != INDEX_NONE ? Ref.GetParentIndex(FootIdx) : INDEX_NONE;
				const int32 UpperIdx = MidIdx != INDEX_NONE ? Ref.GetParentIndex(MidIdx) : INDEX_NONE;
				if (UpperIdx != INDEX_NONE && Ref.GetParentIndex(UpperIdx) != PelvisIdx)
				{
					MessageLog.Warning(*FString::Printf(
					    TEXT("@@ %s bone '%s' resolves two-bone IK on '%s -> %s -> %s' instead of a direct child of Pelvis '%s'. "
					         "Use the ankle/foot bone (e.g. foot_l/foot_r) and configure Sole Socket if ball contact is desired."),
					    FootPair.Value, *FootPair.Key.ToString(),
					    *Ref.GetBoneName(UpperIdx).ToString(), *Ref.GetBoneName(MidIdx).ToString(),
					    *FootPair.Key.ToString(), *Node.PelvisBone.BoneName.ToString()), this);
				}
			}
			if (!Node.HeadBone.BoneName.IsNone() && Ref.FindBoneIndex(Node.HeadBone.BoneName) == INDEX_NONE)
			{
				MessageLog.Warning(*FString::Printf(
				    TEXT("@@ Head Bone '%s' does not exist on the target skeleton; head slope clearance will be skipped."),
				    *Node.HeadBone.BoneName.ToString()), this);
			}
			for (int32 ProbeIdx = 0; ProbeIdx < Node.GroundProbeBones.Num(); ++ProbeIdx)
			{
				ValidateDescendantEffector(Node.GroundProbeBones[ProbeIdx].BoneName, TEXT("Ground Probe"), false);
			}
		}
	}
}

void UIMGAnimGraphNode_GetUpFullBodyIK::CustomizePinData(UEdGraphPin* Pin, FName SourcePropertyName,
    int32 ArrayIndex) const
{
	Super::CustomizePinData(Pin, SourcePropertyName, ArrayIndex);

	const auto CustomizeRegionPin = [Pin](EAnimAlphaInputType InputType, FName AlphaProperty, FName CurveProperty,
	                                      const FInputScaleBias& ScaleBias, const FInputScaleBiasClamp& ScaleBiasClamp)
	{
		const bool bIsFloatPin = Pin->PinName == AlphaProperty;
		if (!bIsFloatPin && Pin->PinName != CurveProperty)
		{
			return;
		}
		Pin->bHidden = InputType != (bIsFloatPin ? EAnimAlphaInputType::Float : EAnimAlphaInputType::Curve);
		if (!Pin->bHidden)
		{
			Pin->PinFriendlyName = ScaleBiasClamp.GetFriendlyName(Pin->PinFriendlyName);
			if (bIsFloatPin)
			{
				Pin->PinFriendlyName = ScaleBias.GetFriendlyName(Pin->PinFriendlyName);
			}
		}
	};

	CustomizeRegionPin(Node.BodyAlphaInputType,
	    GET_MEMBER_NAME_CHECKED(FAnimNode_GetUpFullBodyIK, BodyAlpha),
	    GET_MEMBER_NAME_CHECKED(FAnimNode_GetUpFullBodyIK, BodyAlphaCurveName),
	    Node.BodyAlphaScaleBias, Node.BodyAlphaScaleBiasClamp);
	CustomizeRegionPin(Node.FootAlphaInputType,
	    GET_MEMBER_NAME_CHECKED(FAnimNode_GetUpFullBodyIK, FootAlpha),
	    GET_MEMBER_NAME_CHECKED(FAnimNode_GetUpFullBodyIK, FootAlphaCurveName),
	    Node.FootAlphaScaleBias, Node.FootAlphaScaleBiasClamp);
	CustomizeRegionPin(Node.LeftAlphaInputType,
	    GET_MEMBER_NAME_CHECKED(FAnimNode_GetUpFullBodyIK, LeftAlpha),
	    GET_MEMBER_NAME_CHECKED(FAnimNode_GetUpFullBodyIK, LeftAlphaCurveName),
	    Node.LeftAlphaScaleBias, Node.LeftAlphaScaleBiasClamp);
	CustomizeRegionPin(Node.RightAlphaInputType,
	    GET_MEMBER_NAME_CHECKED(FAnimNode_GetUpFullBodyIK, RightAlpha),
	    GET_MEMBER_NAME_CHECKED(FAnimNode_GetUpFullBodyIK, RightAlphaCurveName),
	    Node.RightAlphaScaleBias, Node.RightAlphaScaleBiasClamp);
}

void UIMGAnimGraphNode_GetUpFullBodyIK::CustomizeDetails(IDetailLayoutBuilder& DetailBuilder)
{
	Super::CustomizeDetails(DetailBuilder);

	TSharedRef<IPropertyHandle> NodeHandle =
	    DetailBuilder.GetProperty(GET_MEMBER_NAME_CHECKED(UIMGAnimGraphNode_GetUpFullBodyIK, Node), GetClass());

	// Keep property rows native so Persona installs bone selectors and pin/property-binding widgets.
	int32 SortOrder = 0;
	DetailBuilder.EditCategory(TEXT("Body")).SetSortOrder(SortOrder++);
	DetailBuilder.EditCategory(TEXT("Left Hand")).SetSortOrder(SortOrder++);
	DetailBuilder.EditCategory(TEXT("Right Hand")).SetSortOrder(SortOrder++);
	DetailBuilder.EditCategory(TEXT("Slope Alignment")).InitiallyCollapsed(true).SetSortOrder(SortOrder++);
	DetailBuilder.EditCategory(TEXT("Limb Contact")).InitiallyCollapsed(true).SetSortOrder(SortOrder++);
	DetailBuilder.EditCategory(TEXT("Feet")).InitiallyCollapsed(true).SetSortOrder(SortOrder++);
	DetailBuilder.EditCategory(TEXT("Skeleton")).InitiallyCollapsed(true).SetSortOrder(SortOrder++);
	DetailBuilder.EditCategory(TEXT("Alpha")).InitiallyCollapsed(true).SetSortOrder(SortOrder++);
	DetailBuilder.EditCategory(TEXT("Performance")).InitiallyCollapsed(true).SetSortOrder(SortOrder++);
	DetailBuilder.EditCategory(TEXT("Functions")).InitiallyCollapsed(true).SetSortOrder(SortOrder++);
	DetailBuilder.EditCategory(TEXT("Tag")).InitiallyCollapsed(true).SetSortOrder(SortOrder++);

	const auto CustomizeRegionDetails = [&DetailBuilder, &NodeHandle](EAnimAlphaInputType InputType,
	                                                                  FName AlphaProperty, FName ScaleBiasProperty,
	                                                                  FName CurveProperty)
	{
		if (InputType != EAnimAlphaInputType::Float)
		{
			DetailBuilder.HideProperty(NodeHandle->GetChildHandle(AlphaProperty));
			DetailBuilder.HideProperty(NodeHandle->GetChildHandle(ScaleBiasProperty));
		}
		if (InputType != EAnimAlphaInputType::Curve)
		{
			DetailBuilder.HideProperty(NodeHandle->GetChildHandle(CurveProperty));
		}
	};

	CustomizeRegionDetails(Node.BodyAlphaInputType,
	    GET_MEMBER_NAME_CHECKED(FAnimNode_GetUpFullBodyIK, BodyAlpha),
	    GET_MEMBER_NAME_CHECKED(FAnimNode_GetUpFullBodyIK, BodyAlphaScaleBias),
	    GET_MEMBER_NAME_CHECKED(FAnimNode_GetUpFullBodyIK, BodyAlphaCurveName));
	CustomizeRegionDetails(Node.FootAlphaInputType,
	    GET_MEMBER_NAME_CHECKED(FAnimNode_GetUpFullBodyIK, FootAlpha),
	    GET_MEMBER_NAME_CHECKED(FAnimNode_GetUpFullBodyIK, FootAlphaScaleBias),
	    GET_MEMBER_NAME_CHECKED(FAnimNode_GetUpFullBodyIK, FootAlphaCurveName));
	CustomizeRegionDetails(Node.LeftAlphaInputType,
	    GET_MEMBER_NAME_CHECKED(FAnimNode_GetUpFullBodyIK, LeftAlpha),
	    GET_MEMBER_NAME_CHECKED(FAnimNode_GetUpFullBodyIK, LeftAlphaScaleBias),
	    GET_MEMBER_NAME_CHECKED(FAnimNode_GetUpFullBodyIK, LeftAlphaCurveName));
	CustomizeRegionDetails(Node.RightAlphaInputType,
	    GET_MEMBER_NAME_CHECKED(FAnimNode_GetUpFullBodyIK, RightAlpha),
	    GET_MEMBER_NAME_CHECKED(FAnimNode_GetUpFullBodyIK, RightAlphaScaleBias),
	    GET_MEMBER_NAME_CHECKED(FAnimNode_GetUpFullBodyIK, RightAlphaCurveName));
}

void UIMGAnimGraphNode_GetUpFullBodyIK::PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent)
{
	const FName PropertyName = PropertyChangedEvent.Property ? PropertyChangedEvent.Property->GetFName() : NAME_None;
	const FName MemberName = PropertyChangedEvent.MemberProperty ? PropertyChangedEvent.MemberProperty->GetFName() : NAME_None;

	const bool bLeftChanged = PropertyName == GET_MEMBER_NAME_CHECKED(FAnimNode_GetUpFullBodyIK, LeftAlphaInputType);
	const bool bRightChanged = PropertyName == GET_MEMBER_NAME_CHECKED(FAnimNode_GetUpFullBodyIK, RightAlphaInputType);
	const bool bBodyChanged = PropertyName == GET_MEMBER_NAME_CHECKED(FAnimNode_GetUpFullBodyIK, BodyAlphaInputType);
	const bool bFootChanged = PropertyName == GET_MEMBER_NAME_CHECKED(FAnimNode_GetUpFullBodyIK, FootAlphaInputType);

	if (bLeftChanged || bRightChanged || bBodyChanged || bFootChanged)
	{
		FScopedTransaction Transaction(LOCTEXT("ChangeRegionAlphaInputType", "Change IK Alpha Input Type"));
		Modify();

		const auto UpdateRegionAlphaPins = [this](EAnimAlphaInputType InputType, FName AlphaProperty, FName CurveProperty)
		{
			const FName ActiveProperty = FAnimNode_GetUpFullBodyIK::IsSupportedAlphaInput(InputType)
			    ? (InputType == EAnimAlphaInputType::Float ? AlphaProperty : CurveProperty)
			    : NAME_None;
			for (const FName CandidateProperty : {AlphaProperty, CurveProperty})
			{
				if (CandidateProperty == ActiveProperty)
				{
					continue;
				}
				if (UEdGraphPin* OldPin = FindPin(CandidateProperty))
				{
					OldPin->BreakAllPinLinks();
				}
				RemoveBindings(CandidateProperty);
			}

			// Reconstruction preserves saved optional-pin visibility rather than reapplying PinShownByDefault.
			for (FOptionalPinFromProperty& OptionalPin : ShowPinForProperties)
			{
				if (OptionalPin.PropertyName == ActiveProperty)
				{
					OptionalPin.bShowPin = true;
					break;
				}
			}
		};

		if (bLeftChanged)
		{
			UpdateRegionAlphaPins(Node.LeftAlphaInputType,
			    GET_MEMBER_NAME_CHECKED(FAnimNode_GetUpFullBodyIK, LeftAlpha),
			    GET_MEMBER_NAME_CHECKED(FAnimNode_GetUpFullBodyIK, LeftAlphaCurveName));
		}
		else if (bRightChanged)
		{
			UpdateRegionAlphaPins(Node.RightAlphaInputType,
			    GET_MEMBER_NAME_CHECKED(FAnimNode_GetUpFullBodyIK, RightAlpha),
			    GET_MEMBER_NAME_CHECKED(FAnimNode_GetUpFullBodyIK, RightAlphaCurveName));
		}
		else if (bBodyChanged)
		{
			UpdateRegionAlphaPins(Node.BodyAlphaInputType,
			    GET_MEMBER_NAME_CHECKED(FAnimNode_GetUpFullBodyIK, BodyAlpha),
			    GET_MEMBER_NAME_CHECKED(FAnimNode_GetUpFullBodyIK, BodyAlphaCurveName));
		}
		else if (bFootChanged)
		{
			UpdateRegionAlphaPins(Node.FootAlphaInputType,
			    GET_MEMBER_NAME_CHECKED(FAnimNode_GetUpFullBodyIK, FootAlpha),
			    GET_MEMBER_NAME_CHECKED(FAnimNode_GetUpFullBodyIK, FootAlphaCurveName));
		}

		ReconstructNode();
		FBlueprintEditorUtils::MarkBlueprintAsStructurallyModified(GetBlueprint());
	}
	else
	{
		const auto IsRegionModifierProperty = [](FName Name)
		{
			return Name == GET_MEMBER_NAME_CHECKED(FAnimNode_GetUpFullBodyIK, BodyAlphaScaleBias) ||
			    Name == GET_MEMBER_NAME_CHECKED(FAnimNode_GetUpFullBodyIK, FootAlphaScaleBias) ||
			    Name == GET_MEMBER_NAME_CHECKED(FAnimNode_GetUpFullBodyIK, LeftAlphaScaleBias) ||
			    Name == GET_MEMBER_NAME_CHECKED(FAnimNode_GetUpFullBodyIK, RightAlphaScaleBias) ||
			    Name == GET_MEMBER_NAME_CHECKED(FAnimNode_GetUpFullBodyIK, BodyAlphaScaleBiasClamp) ||
			    Name == GET_MEMBER_NAME_CHECKED(FAnimNode_GetUpFullBodyIK, FootAlphaScaleBiasClamp) ||
			    Name == GET_MEMBER_NAME_CHECKED(FAnimNode_GetUpFullBodyIK, LeftAlphaScaleBiasClamp) ||
			    Name == GET_MEMBER_NAME_CHECKED(FAnimNode_GetUpFullBodyIK, RightAlphaScaleBiasClamp);
		};
		if (IsRegionModifierProperty(PropertyName) || IsRegionModifierProperty(MemberName))
		{
			ReconstructNode();
		}
	}

	Super::PostEditChangeProperty(PropertyChangedEvent);
}

#undef LOCTEXT_NAMESPACE
