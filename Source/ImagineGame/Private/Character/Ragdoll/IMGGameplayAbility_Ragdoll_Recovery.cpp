#include "Character/Ragdoll/IMGGameplayAbility_Ragdoll.h"

#include "Abilities/Tasks/AbilityTask_PlayMontageAndWait.h"
#include "AbilitySystem/IMGAbilitySystemComponent.h"
#include "Animation/AnimInstance.h"
#include "Animation/AnimMontage.h"
#include "Animation/Skeleton.h"
#include "AnimNotifyState_MotionWarping.h"
#include "Character/IMGCharacterMovementComponent.h"
#include "Character/Ragdoll/IMGRagdollComponent.h"
#include "Character/Ragdoll/IMGRagdollDebug.h"
#include "Components/SkeletalMeshComponent.h"
#include "Engine/World.h"
#include "Engine/SkeletalMesh.h"
#include "GameFramework/Character.h"
#include "GameplayPrediction.h"
#include "IMGLogChannels.h"
#include "Templates/UnrealTemplate.h"
#include "TimerManager.h"


namespace
{
constexpr float StableSpeedTolerance = 0.1f;
constexpr float RecoveryCheckIntervalBudget = 2.f;
constexpr int32 MaxRecoveryReferenceSequenceLag = 64;
constexpr double MinSoftRecoveryRampSeconds = 1.0;
constexpr uint8 MaxSettlingSpikeGraceTicks = 1;
constexpr float SettlingSpikeHardResetMultiplier = 2.f;

bool CanPlayRecoverySelection(const FRagdollRecoverySelection& Selection, const USkeletalMeshComponent* Mesh)
{
	const UAnimMontage* Montage = Selection.Montage;
	float Position = -1.f;
	float Remaining = 0.f;
	if (!IsValid(Montage) || !IsValid(Mesh) || !IsValid(Montage->GetSkeleton()) ||
		!Montage->GetSkeleton()->IsCompatibleMesh(Mesh->GetSkeletalMeshAsset()) ||
		!Selection.GetPlaybackPosition(0.0, Position, Remaining))
	{
		return false;
	}
	const auto HasWarpWindow = [](const UAnimSequenceBase* Animation)
	{
		return Animation && Animation->Notifies.ContainsByPredicate([](const FAnimNotifyEvent& Notify)
		{
			return Notify.NotifyStateClass && Notify.NotifyStateClass->IsA<UAnimNotifyState_MotionWarping>();
		});
	};
	// Recovery currently has no warp-target contract; never consume another action's targets.
	if (HasWarpWindow(Montage))
	{
		return false;
	}
	for (const FSlotAnimationTrack& Track : Montage->SlotAnimTracks)
	{
		for (const FAnimSegment& Segment : Track.AnimTrack.AnimSegments)
		{
			if (HasWarpWindow(Segment.GetAnimReference()))
			{
				return false;
			}
		}
	}
	return true;
}
}

FRagdollRecoverySelection UIMGGameplayAbility_Ragdoll::SelectRecoveryAnimation_Implementation(
	const FRagdollRecoveryContext&) const
{
	return {};
}

void UIMGGameplayAbility_Ragdoll::GetEffectiveStableLimits(
	double ServerNow, double EarliestServerTime,
	float& OutMaxLinearSpeed, float& OutMaxAngularSpeedRadians, float& OutRequiredStableTime) const
{
	OutMaxLinearSpeed = MaxStableLinearSpeed;
	OutMaxAngularSpeedRadians = MaxStableAngularSpeedRadians;
	OutRequiredStableTime = RequiredStableTime;

	if (SoftRecoveryDelay <= 0.f || SoftRecoverySpeedMultiplier <= 1.f
		|| !FMath::IsFinite(ServerNow) || !FMath::IsFinite(EarliestServerTime))
	{
		return;
	}

	const double Elapsed = ServerNow - EarliestServerTime;
	if (Elapsed <= static_cast<double>(SoftRecoveryDelay))
	{
		return;
	}

	const double RampDuration = FMath::Max(MinSoftRecoveryRampSeconds,
		static_cast<double>(MaxRagdollTime - MinimumRagdollTime - SoftRecoveryDelay));
	const float Alpha = FMath::Clamp(static_cast<float>((Elapsed - static_cast<double>(SoftRecoveryDelay)) / RampDuration), 0.f, 1.f);
	const float SmoothAlpha = Alpha * Alpha * (3.f - 2.f * Alpha);
	const float SpeedScale = FMath::Lerp(1.f, SoftRecoverySpeedMultiplier, SmoothAlpha);
	OutMaxLinearSpeed = MaxStableLinearSpeed * SpeedScale;
	OutMaxAngularSpeedRadians = MaxStableAngularSpeedRadians * SpeedScale;
	OutRequiredStableTime = FMath::Lerp(RequiredStableTime, FMath::Min(MinSoftStableTime, RequiredStableTime), SmoothAlpha);
}

bool UIMGGameplayAbility_Ragdoll::TryEmergencyFallbackRecovery()
{
	const uint16 Session = Action.Session;
	if (!bAllowRecoveryWithoutMontage
		|| !CurrentActorInfo
		|| !CurrentActorInfo->IsNetAuthority()
		|| !IsActionCurrent(Session)
		|| Action.Stage == EActionStage::Recovering
		|| Action.Body->GetRagdollPhase() != ERagdollPhase::Simulating)
	{
		return false;
	}

	FTransform Placement;
	ERagdollIssue Issue;
	if (!Action.Body->QueryRecovery(Session, Placement, Issue) || !IsActionCurrent(Session))
	{
		return false;
	}

	uint32 Attempt = ++Action.NextAttempt;
	if (Attempt == 0)
	{
		Attempt = ++Action.NextAttempt;
	}

	Action.Stage = EActionStage::Recovering;
	Action.PlayingAttempt = Attempt;
	Action.RecoveryDeadline = GetWorld()->GetTimeSeconds() + RecoveryStartTimeout;
	if (!Action.Body->BeginRecoveryAt(Session, Placement))
	{
		if (!IsActionCurrent(Session))
		{
			return true;
		}
		if (Action.Body->GetRagdollPhase() == ERagdollPhase::Simulating)
		{
			Action.Stage = EActionStage::Settling;
		}
		return false;
	}
	if (!IsActionCurrent(Session))
	{
		return true;
	}
	if (!Action.Body->PublishApprovedRecovery(Session, Attempt, FRagdollRecoverySelection()))
	{
		AbortAction(TEXT("Emergency fallback recovery approval failed"));
		return true;
	}
	UE_LOG(LogIMGAbilitySystem, Verbose, TEXT("[RagdollGA] Emergency fallback recovery Avatar=%s Session=%u Attempt=%u"),
		*GetNameSafe(Action.Avatar.Get()), Action.Session, Attempt);
	CheckRecovery();
	return true;
}

bool UIMGGameplayAbility_Ragdoll::UpdateSettlingStability(
	double Now, const FVector& Linear, const FVector& Angular,
	float EffectiveMaxLinear, float EffectiveMaxAngular, float EffectiveRequiredStable, float& OutStableSeconds)
{
	OutStableSeconds = 0.f;
	const double LinearSq = Linear.SizeSquared();
	const double AngularSq = Angular.SizeSquared();
	const bool bStableSample = LinearSq <= FMath::Square(EffectiveMaxLinear)
		&& AngularSq <= FMath::Square(EffectiveMaxAngular);
	if (!bStableSample)
	{
		// Tolerate a single mild Chaos contact micro-spike once settling has begun; hard impulses reset immediately.
		const bool bMildSpike = Action.StableStartTime >= 0.0
			&& Action.UnstableGraceTicks < MaxSettlingSpikeGraceTicks
			&& LinearSq <= FMath::Square(EffectiveMaxLinear * SettlingSpikeHardResetMultiplier)
			&& AngularSq <= FMath::Square(EffectiveMaxAngular * SettlingSpikeHardResetMultiplier);
		if (bMildSpike)
		{
			++Action.UnstableGraceTicks;
		}
		else
		{
			Action.StableStartTime = -1.0;
			Action.UnstableGraceTicks = 0;
		}
		return false;
	}
	Action.UnstableGraceTicks = 0;

	if (Action.StableStartTime < 0.0 || Now < Action.StableStartTime)
	{
		// Only intervals following a confirmed stable sample count toward continuous settling.
		Action.StableStartTime = Now;
	}
	OutStableSeconds = static_cast<float>(Now - Action.StableStartTime);
	return OutStableSeconds + KINDA_SMALL_NUMBER >= EffectiveRequiredStable;
}

void UIMGGameplayAbility_Ragdoll::SubmitPredictedRecovery(const FRagdollRecoveryTargetData& Request)
{
	const uint16 Session = Request.Session;
	const uint32 Attempt = Request.Attempt;
	if (!IsActionCurrent(Session)
		|| !Action.Body->PredictRecovery(Session, Attempt, Request.Selection)
		|| !IsActionCurrent(Session))
	{
		return;
	}
	const double PredictionNow = GetWorld()->GetTimeSeconds();
	Action.Stage = EActionStage::Recovering;
	Action.PlayingAttempt = Attempt;
	Action.bPredictedRecovery = true;
	Action.PredictionDeadline = PredictionNow + RecoveryStartTimeout;
	Action.RecoveryDeadline = Action.PredictionDeadline;
	Action.RecoveryWaitReason = NAME_None;

	UIMGAbilitySystemComponent* ASC = Action.ASC.Get();
	FScopedPredictionWindow Prediction(ASC, true);
	if (Request.Selection.Montage)
	{
		float StartPosition = -1.f;
		float Remaining = 0.f;
		if (!Request.Selection.GetPlaybackPosition(0.0, StartPosition, Remaining)
			|| !LaunchRecoveryMontage(Session, Attempt, Request.Selection, StartPosition, Remaining, 0.0,
				/*bAuthority=*/false, /*bPredicted=*/true)
			|| !IsActionCurrent(Session)
			|| !Action.bPredictedRecovery
			|| Action.PlayingAttempt != Attempt)
		{
			if (IsActionCurrent(Session) && Action.bPredictedRecovery && Action.PlayingAttempt == Attempt)
			{
				RollbackPredictedRecovery(TEXT("Predicted recovery montage did not start"));
			}
			return;
		}
	}
	FGameplayAbilityTargetDataHandle Data(new FRagdollRecoveryTargetData(Request));
	ASC->CallServerSetReplicatedTargetData(Action.Spec, Action.ActivationKey, Data, FGameplayTag(), ASC->ScopedPredictionKey);
}

void UIMGGameplayAbility_Ragdoll::CheckSettling()
{
	if (!IsActionCurrent(Action.Session) || Action.Body->GetRagdollPhase() != ERagdollPhase::Simulating)
	{
		AbortAction(TEXT("Simulating session lost"));
		return;
	}
	const double ServerNow = Action.Body->GetRagdollServerTime();
	const double Earliest = Action.Body->GetRecoveryApproval().EarliestRecoveryServerTime;
	FVector Linear;
	FVector Angular;
	const bool bMeasured = Action.Body->GetRagdollBodyMotion(Linear, Angular);
	if (!bMeasured || !IsActionCurrent(Action.Session) || Linear.ContainsNaN() || Angular.ContainsNaN() ||
		ServerNow < Earliest)
	{
		Action.StableStartTime = -1.0;
		Action.UnstableGraceTicks = 0;
		return;
	}

	float EffectiveMaxLinear = MaxStableLinearSpeed;
	float EffectiveMaxAngular = MaxStableAngularSpeedRadians;
	float EffectiveRequiredStable = RequiredStableTime;
	GetEffectiveStableLimits(ServerNow, Earliest, EffectiveMaxLinear, EffectiveMaxAngular, EffectiveRequiredStable);

	const double Now = GetWorld()->GetTimeSeconds();
	float StableSeconds = 0.f;
	const bool bStable = UpdateSettlingStability(Now, Linear, Angular, EffectiveMaxLinear, EffectiveMaxAngular, EffectiveRequiredStable, StableSeconds);
	PublishDebugSnapshot(StableSeconds, EffectiveMaxLinear, EffectiveMaxAngular, EffectiveRequiredStable);
	if (!bStable || Now < Action.NextSelectionTime)
	{
		return;
	}
	Action.NextSelectionTime = Now + SelectionRetryInterval;
	FRagdollRecoveryTargetData Request;
	if (!BuildRecoveryRequest(Request, StableSeconds))
	{
		return;
	}
	if (CurrentActorInfo->IsNetAuthority())
	{
		ResolveRecoveryRequest(Request, false);
	}
	else
	{
		SubmitPredictedRecovery(Request);
	}
}

bool UIMGGameplayAbility_Ragdoll::BuildRecoveryRequest(FRagdollRecoveryTargetData& OutRequest, float StableSeconds)
{
	const uint16 Session = Action.Session;
	if (!IsActionCurrent(Session))
	{
		return false;
	}
	FRagdollRecoveryContext Context;
	Context.Session = Session;
	Context.bFaceUp = Action.Body->IsFaceUp();
	Context.StableSeconds = StableSeconds;
	ERagdollIssue Issue;
	if (!Action.Body->GetRagdollBodyMotion(Context.LinearVelocity, Context.AngularVelocityRadians) ||
		!IsActionCurrent(Session))
	{
		return false;
	}
	const ACharacter* Character = Cast<ACharacter>(Action.Avatar.Get());
	USkeletalMeshComponent* Mesh = Character ? Character->GetMesh() : nullptr;
	if (!Mesh)
	{
		return false;
	}
	// The selector has not provided BodyLocalOffset yet; a zero-offset miss cannot reject its result.
	Context.bHasPlacement = Action.Body->QueryRecovery(Session, Context.Placement, Issue);
	if (!Context.bHasPlacement)
	{
		Context.Placement = Character->GetActorTransform();
	}
	const TWeakObjectPtr<USkeletalMeshComponent> SelectedMesh = Mesh;
	const TWeakObjectPtr<UAnimInstance> SelectedAnim = Mesh->GetAnimInstance();
	const USkeletalMesh* MeshAsset = Mesh->GetSkeletalMeshAsset();
	const UPhysicsAsset* PhysicsAsset = Mesh->GetPhysicsAsset();
	const uint32 ImpactRevision = Action.Body->GetRecoveryApproval().ImpactRevision;
	const FRagdollAnimationProperties Properties = Action.Body->GetRagdollProperties();
	if (Properties.Session == Session && Properties.Phase == ERagdollPhase::Simulating)
	{
		Context.RagdollProperties = Properties;
	}
	Action.Stage = EActionStage::SelectingRecovery;
	PreSelectRecoveryAnimation(Context);
	if (!IsActionCurrent(Session) || Action.Body->GetRagdollPhase() != ERagdollPhase::Simulating
		|| !Action.Movement->IsRagdollMovementMode())
	{
		return false;
	}
	FRagdollRecoverySelection Selection = SelectRecoveryAnimation(Context);
	if (!IsActionCurrent(Session) || Action.Body->GetRagdollPhase() != ERagdollPhase::Simulating
		|| !Action.Movement->IsRagdollMovementMode() || !SelectedMesh.IsValid() || Character->GetMesh() != SelectedMesh.Get() ||
		Mesh->GetAnimInstance() != SelectedAnim.Get() || Mesh->GetSkeletalMeshAsset() != MeshAsset ||
		Mesh->GetPhysicsAsset() != PhysicsAsset ||
		ImpactRevision != Action.Body->GetRecoveryApproval().ImpactRevision)
	{
		if (IsActionCurrent(Session) && Action.Body->GetRagdollPhase() == ERagdollPhase::Simulating
			&& Action.Movement->IsRagdollMovementMode())
		{
			Action.Stage = EActionStage::Settling;
			Action.StableStartTime = -1.0;
		}
		return false;
	}
	Action.Stage = EActionStage::Settling;
	if (!CanPlayRecoverySelection(Selection, Mesh))
	{
		if (!bAllowRecoveryWithoutMontage)
		{
			return false;
		}
		UE_LOG(LogIMGAbilitySystem, Verbose, TEXT("[RagdollGA] Selection fallback Avatar=%s Role=%d Session=%u Montage=%s Start=%.3f Rate=%.3f"),
			*GetPathNameSafe(Action.Avatar.Get()), static_cast<int32>(Action.Avatar->GetLocalRole()), Session,
			*GetNameSafe(Selection.Montage), Selection.StartTime, Selection.PlayRate);
		// Blueprint overrides may return a default/partially filled struct; submit the existing fallback request.
		Selection = FRagdollRecoverySelection();
	}
	OutRequest.Session = Session;
	OutRequest.Attempt = ++Action.NextAttempt;
	if (!OutRequest.Attempt)
	{
		OutRequest.Attempt = ++Action.NextAttempt;
	}
	OutRequest.ImpactRevision = ImpactRevision;
	OutRequest.StableSeconds = StableSeconds;
	OutRequest.LinearVelocity = Context.LinearVelocity;
	OutRequest.AngularVelocityRadians = Context.AngularVelocityRadians;
	OutRequest.Selection = Selection;
	if (!CurrentActorInfo->IsNetAuthority())
	{
		FRagdollBodyReference Reference;
		if (!Action.Movement->GetRagdollBodyReference(Session, Reference))
		{
			return false;
		}
		OutRequest.BodyReferenceSequence = Reference.Sequence;
		OutRequest.SampleServerTime = Reference.ServerTime;
	}
	return true;
}

bool UIMGGameplayAbility_Ragdoll::ValidateRecoveryRequest(
	const FRagdollRecoveryTargetData& Request, bool bRemote, bool& bOutSkipMontage, FVector& OutBodyLocalOffset)
{
	bOutSkipMontage = false;
	OutBodyLocalOffset = FVector::ZeroVector;
	if (!CurrentActorInfo || !CurrentActorInfo->IsNetAuthority() || !IsActionCurrent(Request.Session) ||
		Action.Stage == EActionStage::Recovering || Request.Attempt == 0 ||
		Request.ImpactRevision != Action.Body->GetRecoveryApproval().ImpactRevision ||
		Action.Body->GetRagdollPhase() != ERagdollPhase::Simulating)
	{
		return false;
	}
	if (bRemote)
	{
		if (static_cast<int32>(Request.Attempt - Action.LastRemoteAttempt) <= 0)
		{
			return false;
		}
		Action.LastRemoteAttempt = Request.Attempt;
	}
	const double ServerNow = Action.Body->GetRagdollServerTime();
	const double Earliest = Action.Body->GetRecoveryApproval().EarliestRecoveryServerTime;
	float EffectiveMaxLinear = MaxStableLinearSpeed;
	float EffectiveMaxAngular = MaxStableAngularSpeedRadians;
	float EffectiveRequiredStable = RequiredStableTime;
	GetEffectiveStableLimits(ServerNow, Earliest, EffectiveMaxLinear, EffectiveMaxAngular, EffectiveRequiredStable);
	if (ServerNow < Earliest + EffectiveRequiredStable || !FMath::IsFinite(Request.StableSeconds) ||
		Request.StableSeconds + KINDA_SMALL_NUMBER < EffectiveRequiredStable || Request.StableSeconds > MaxRagdollTime * 2.f ||
		FVector(Request.LinearVelocity).ContainsNaN() || FVector(Request.AngularVelocityRadians).ContainsNaN() ||
		FVector(Request.LinearVelocity).SizeSquared() > FMath::Square(EffectiveMaxLinear + StableSpeedTolerance) ||
		FVector(Request.AngularVelocityRadians).SizeSquared() > FMath::Square(EffectiveMaxAngular + StableSpeedTolerance))
	{
		return false;
	}
	if (bRemote)
	{
		FRagdollBodyReference Reference;
		// Body motion is advisory; authority still owns accepted movement, timing, assets and placement.
		const float MaxAge = Action.Movement->GetRagdollMovementState().Settings.GetNetworkReferenceMaxAge()
			+ CheckInterval * RecoveryCheckIntervalBudget;
		if (!Action.Movement->GetRagdollBodyReference(Request.Session, Reference) ||
			Request.BodyReferenceSequence == 0 || !FMath::IsFinite(Request.SampleServerTime) ||
			Request.SampleServerTime > ServerNow || ServerNow - Request.SampleServerTime > MaxAge ||
			static_cast<int32>(Reference.Sequence - Request.BodyReferenceSequence) < 0 ||
			static_cast<int32>(Reference.Sequence - Request.BodyReferenceSequence) > MaxRecoveryReferenceSequenceLag)
		{
			return false;
		}
	}
	else
	{
		FVector Linear;
		FVector Angular;
		if (!Action.Body->GetRagdollBodyMotion(Linear, Angular) || !IsActionCurrent(Request.Session) ||
			Linear.ContainsNaN() || Angular.ContainsNaN() ||
			Linear.SizeSquared() > FMath::Square(EffectiveMaxLinear) ||
			Angular.SizeSquared() > FMath::Square(EffectiveMaxAngular))
		{
			Action.StableStartTime = -1.0;
			Action.UnstableGraceTicks = 0;
			return false;
		}
	}
	bOutSkipMontage = !IsValid(Request.Selection.Montage);
	if (bOutSkipMontage)
	{
		return bAllowRecoveryWithoutMontage;
	}
	const ACharacter* Character = Cast<ACharacter>(Action.Avatar.Get());
	const USkeletalMeshComponent* Mesh = Character ? Character->GetMesh() : nullptr;
	if (!CanPlayRecoverySelection(Request.Selection, Mesh))
	{
		UE_LOG(LogIMGAbilitySystem, Verbose, TEXT("[RagdollGA] Recovery selection rejected Avatar=%s Session=%u Montage=%s Start=%.3f Rate=%.3f: incompatible asset or invalid playback contract"),
			*GetNameSafe(Action.Avatar.Get()), Request.Session, *GetNameSafe(Request.Selection.Montage),
			Request.Selection.StartTime, Request.Selection.PlayRate);
		return false;
	}
	OutBodyLocalOffset = Request.Selection.BodyLocalOffset;
	return true;
}

bool UIMGGameplayAbility_Ragdoll::ResolveRecoveryRequest(const FRagdollRecoveryTargetData& Request, bool bRemote)
{
	bool bSkipMontage = false;
	FVector BodyLocalOffset = FVector::ZeroVector;
	if (!ValidateRecoveryRequest(Request, bRemote, bSkipMontage, BodyLocalOffset))
	{
		return false;
	}
	FTransform Placement;
	ERagdollIssue Issue;
	if (!Action.Body->QueryRecovery(Request.Session, Placement, Issue, BodyLocalOffset) || !IsActionCurrent(Request.Session))
	{
		return false;
	}
	Action.Stage = EActionStage::Recovering;
	Action.PlayingAttempt = Request.Attempt;
	Action.RecoveryDeadline = GetWorld()->GetTimeSeconds() + RecoveryStartTimeout;
	if (!Action.Body->BeginRecoveryAt(Request.Session, Placement, BodyLocalOffset))
	{
		if (!IsActionCurrent(Request.Session))
		{
			return false;
		}
		if (Action.Body->GetRagdollPhase() == ERagdollPhase::Simulating)
		{
			Action.Stage = EActionStage::Settling;
			return false;
		}
		AbortAction(TEXT("Recovery placement invalidated during handoff"));
		return false;
	}
	const FRagdollRecoverySelection ApprovedSelection = bSkipMontage ? FRagdollRecoverySelection() : Request.Selection;
	if (!IsActionCurrent(Request.Session))
	{
		return false;
	}
	if (!Action.Body->PublishApprovedRecovery(Request.Session, Request.Attempt, ApprovedSelection))
	{
		AbortAction(TEXT("Recovery approval failed"));
		return false;
	}
	UE_LOG(LogIMGAbilitySystem, Verbose, TEXT("[RagdollGA] Recovery approved Avatar=%s Role=%d Session=%u Attempt=%u Remote=%d SkipMontage=%d Montage=%s Start=%.3f Rate=%.3f"),
		*GetPathNameSafe(Action.Avatar.Get()), static_cast<int32>(Action.Avatar->GetLocalRole()),
		Request.Session, Request.Attempt, bRemote, bSkipMontage,
		*GetNameSafe(ApprovedSelection.Montage), ApprovedSelection.StartTime, ApprovedSelection.PlayRate);
	CheckRecovery();
	return true;
}

void UIMGGameplayAbility_Ragdoll::OnRecoveryTargetData(const FGameplayAbilityTargetDataHandle& Data, FGameplayTag)
{
	const FGameplayAbilityTargetDataHandle Retained = Data;
	if (Action.ASC.IsValid())
	{
		Action.ASC->ConsumeClientReplicatedTargetData(Action.Spec, Action.ActivationKey);
	}
	if (bProcessingAction || !IsActionCurrent() || Retained.Num() != 1 || !Retained.Get(0) ||
		Retained.Get(0)->GetScriptStruct() != FRagdollRecoveryTargetData::StaticStruct())
	{
		return;
	}
	TGuardValue<bool> Processing(bProcessingAction, true);
	const FRagdollRecoveryTargetData& Request = static_cast<const FRagdollRecoveryTargetData&>(*Retained.Get(0));
	if (!ResolveRecoveryRequest(Request, true)
		&& IsActionCurrent(Request.Session)
		&& Request.Attempt != 0
		&& Action.Stage != EActionStage::Recovering
		&& Action.Body->GetRagdollPhase() == ERagdollPhase::Simulating)
	{
		UE_LOG(LogIMGAbilitySystem, Verbose, TEXT("[RagdollGA] Remote recovery rejected Avatar=%s Session=%u Attempt=%u"),
			*GetPathNameSafe(Action.Avatar.Get()), Request.Session, Request.Attempt);
		Action.Body->PublishRejectedRecovery(Request.Session, Request.Attempt);
	}
}

void UIMGGameplayAbility_Ragdoll::ReconcilePredictedRecovery(const FRagdollRecoveryRepState& Approval, double Now)
{
	if (!Action.bPredictedRecovery || !IsActionCurrent(Action.Session))
	{
		return;
	}
	if (Approval.bApproved)
	{
		if (!Approval.bSkipMontage && !Approval.Selection.Montage)
		{
			if (Now > Action.PredictionDeadline)
			{
				RollbackPredictedRecovery(TEXT("Approved recovery montage reference timed out"));
			}
			else
			{
				SetRecoveryWaitReason(TEXT("MontageReference"));
			}
			return;
		}
		if (Action.Body->AcceptRecoveryPrediction(Action.Session, Approval.Attempt, Approval.Selection))
		{
			Action.bPredictedRecovery = false;
			Action.PredictionDeadline = 0.0;
			Action.RecoveryWaitReason = NAME_None;
			if (!Approval.bSkipMontage && Approval.Selection.Montage)
			{
				const double ServerNow = Action.Body->GetRagdollServerTime();
				const double Elapsed = FMath::IsFinite(ServerNow) && ServerNow >= 0.0
					? FMath::Max(0.0, ServerNow - Approval.PlaybackServerTime)
					: 0.0;
				float UnusedPosition = 0.f;
				float Remaining = 0.f;
				if (Approval.Selection.GetPlaybackPosition(Elapsed, UnusedPosition, Remaining))
				{
					const double ConfirmedDeadline = Now + Remaining
						+ Approval.Selection.Montage->BlendOut.GetBlendTime() + RecoveryStartTimeout;
					Action.RecoveryDeadline = FMath::Max(Action.RecoveryDeadline, ConfirmedDeadline);
				}
			}
			UE_LOG(LogIMGAbilitySystem, Verbose, TEXT("[RagdollGA] Prediction accepted Avatar=%s Session=%u Attempt=%u"),
				*GetPathNameSafe(Action.Avatar.Get()), Action.Session, Approval.Attempt);
			if (Action.bMontageStopPending)
			{
				OnRecoveryInterrupted();
			}
			return;
		}
		// Authority approved a different attempt or selection (e.g. emergency fallback). Adopt authority recovery directly.
		UE_LOG(LogIMGAbilitySystem, Verbose, TEXT("[RagdollGA] Prediction superseded Avatar=%s Session=%u PredictedAttempt=%u ApprovedAttempt=%u"),
			*GetPathNameSafe(Action.Avatar.Get()), Action.Session, Action.PlayingAttempt, Approval.Attempt);
		StopActiveRecoveryMontage(/*bImmediate=*/true);
		Action.Body->DiscardRecoveryPrediction();
		Action.bPredictedRecovery = false;
		Action.PredictionDeadline = 0.0;
		Action.PlayingAttempt = 0;
		Action.RecoveryWaitReason = NAME_None;
		return;
	}
	if (Approval.RejectedAttempt != 0 && static_cast<int32>(Approval.RejectedAttempt - Action.PlayingAttempt) >= 0)
	{
		RollbackPredictedRecovery(TEXT("Authority rejected predicted recovery"));
		return;
	}
	if (!Action.Body->HasRecoveryPrediction(Action.Session)
		&& Action.Body->GetRagdollPhase() == ERagdollPhase::Simulating)
	{
		RollbackPredictedRecovery(TEXT("Movement state rolled back predicted recovery"));
		return;
	}
	if (Now > Action.PredictionDeadline)
	{
		RollbackPredictedRecovery(TEXT("Predicted recovery confirmation timed out"));
	}
}

void UIMGGameplayAbility_Ragdoll::RollbackPredictedRecovery(const TCHAR* Reason)
{
	if (!Action.bPredictedRecovery)
	{
		return;
	}
	const uint16 Session = Action.Session;
	const uint32 Attempt = Action.PlayingAttempt;
	UE_LOG(LogIMGAbilitySystem, Verbose, TEXT("[RagdollGA] Prediction rollback Avatar=%s Session=%u Attempt=%u Reason=%s"),
		*GetPathNameSafe(Action.Avatar.Get()), Session, Attempt, Reason);
#if IMG_RAGDOLL_DEBUG_ENABLED
	if (IMGRagdollDebug::IsObserving(Action.Avatar.Get()))
	{
		IMGRagdollDebug::FScope Scope(Action.Avatar.Get(), IMGRagdollDebug::EPhase::Prediction);
		IMGRagdollDebug::Event(Action.Avatar.Get(), TEXT("PredictionRollback"),
			FString::Printf(TEXT("Session=%u Attempt=%u Reason=%s"), Session, Attempt, Reason),
			true, IMGRagdollDebug::EStage::Recovery, Action.Spec.ToString(), Action.ActivationKey.Current);
	}
#endif
	Action.bPredictedRecovery = false;
	Action.PredictionDeadline = 0.0;
	Action.PlayingAttempt = 0;
	Action.RecoveryWaitReason = NAME_None;
	StopActiveRecoveryMontage(/*bImmediate=*/true);
	if (UIMGRagdollComponent* Body = Action.Body.Get())
	{
		Body->RejectRecoveryPrediction(Session, Attempt);
	}
	if (!IsActionCurrent(Session))
	{
		return;
	}
	const double Now = GetWorld()->GetTimeSeconds();
	Action.Stage = EActionStage::Settling;
	Action.StableStartTime = -1.0;
	Action.UnstableGraceTicks = 0;
	Action.NextSelectionTime = Now + SelectionRetryInterval;
}

void UIMGGameplayAbility_Ragdoll::OnRecoveryTargetDataCancelled()
{
	if (IsActionCurrent() && Action.Stage == EActionStage::Recovering)
	{
		AbortAction(TEXT("Owning client reported recovery playback failure"));
	}
}

void UIMGGameplayAbility_Ragdoll::CheckRecovery()
{
	const uint16 Session = Action.Session;
	if (!IsActionCurrent(Session))
	{
		return;
	}
	const FRagdollRecoveryRepState& Approval = Action.Body->GetRecoveryApproval();
	if (!Approval.bApproved || Approval.bEnded)
	{
		return;
	}
	if (!Action.PlayingAttempt)
	{
		Action.PlayingAttempt = Approval.Attempt;
		Action.RecoveryDeadline = GetWorld()->GetTimeSeconds() + RecoveryStartTimeout;
	}
	if (Action.PlayingAttempt != Approval.Attempt)
	{
		AbortAction(TEXT("Recovery attempt replaced"));
		return;
	}
	if (Approval.bSkipMontage)
	{
		const bool bPrepared = Action.Body->PrepareRecoveryPresentation(Session, Approval.Attempt);
		if (!IsActionCurrent(Session))
		{
			return;
		}
		if (bPrepared && CurrentActorInfo->IsNetAuthority())
		{
			Action.bCompleted = true;
			Action.Body->CompleteRecovery(Session);
			if (IsActionCurrent(Session))
			{
				EndAbility(CurrentSpecHandle, CurrentActorInfo, CurrentActivationInfo, true, false);
			}
		}
		else if (!bPrepared && GetWorld()->GetTimeSeconds() > Action.RecoveryDeadline)
		{
			AbortAction(TEXT("Recovery pose release timed out"));
		}
		return;
	}
	if (CurrentActorInfo->IsNetAuthority() && Action.bMontageFinished && GFrameCounter > Action.CompletionFrame)
	{
		Action.bCompleted = true;
		Action.Body->CompleteRecovery(Session);
		if (IsActionCurrent(Session))
		{
			EndAbility(CurrentSpecHandle, CurrentActorInfo, CurrentActivationInfo, true, false);
		}
		return;
	}
	if (GetWorld()->GetTimeSeconds() > Action.RecoveryDeadline)
	{
		AbortAction(TEXT("Recovery playback or resources timed out"));
		return;
	}
	if (!MontageTask && !Action.bMontageFinished)
	{
		StartRecoveryMontage();
	}
}

void UIMGGameplayAbility_Ragdoll::SetRecoveryWaitReason(FName Reason)
{
	if (Action.RecoveryWaitReason == Reason)
	{
		return;
	}
	Action.RecoveryWaitReason = Reason;
	UE_LOG(LogIMGAbilitySystem, Verbose, TEXT("[RagdollGA] Playback wait Avatar=%s Role=%d Session=%u Attempt=%u Phase=%d Reason=%s"),
		*GetPathNameSafe(Action.Avatar.Get()), Action.Avatar.IsValid() ? static_cast<int32>(Action.Avatar->GetLocalRole()) : -1,
		Action.Session, Action.PlayingAttempt, Action.Body.IsValid() ? static_cast<int32>(Action.Body->GetRagdollPhase()) : -1,
		*Reason.ToString());
#if IMG_RAGDOLL_DEBUG_ENABLED
	if (!Reason.IsNone() && IMGRagdollDebug::IsObserving(Action.Avatar.Get()))
	{
		IMGRagdollDebug::FScope Scope(Action.Avatar.Get(), IMGRagdollDebug::EPhase::Recovery);
		IMGRagdollDebug::Event(Action.Avatar.Get(), TEXT("RecoveryWait"), Reason.ToString(),
			false, IMGRagdollDebug::EStage::Recovery, Action.Spec.ToString(), Action.ActivationKey.Current);
	}
#endif
}

void UIMGGameplayAbility_Ragdoll::StartRecoveryMontage()
{
	const uint16 Session = Action.Session;
	const FRagdollRecoveryRepState Approval = Action.Body->GetRecoveryApproval();
	const bool bAuthority = CurrentActorInfo->IsNetAuthority();
	if (!bAuthority && !Approval.bHasMontageInstance)
	{
		SetRecoveryWaitReason(TEXT("MontageInstance"));
		return;
	}
	if (!Approval.Selection.Montage)
	{
		SetRecoveryWaitReason(TEXT("MontageReference"));
		return;
	}
	if (!Action.Body->PrepareRecoveryPresentation(Session, Approval.Attempt) || !IsActionCurrent(Session)
		|| Action.Body->GetRagdollPhase() != ERagdollPhase::Recovering
		|| Action.Body->GetRecoveryApproval().Attempt != Approval.Attempt || Action.Body->GetRecoveryApproval().bEnded)
	{
		if (IsActionCurrent(Session))
		{
			SetRecoveryWaitReason(TEXT("PoseOrMovement"));
		}
		return;
	}
	float StartPosition = -1.f;
	float Remaining = 0.f;
	const double ServerNow = Action.Body->GetRagdollServerTime();
	if (!bAuthority && (!FMath::IsFinite(ServerNow) || ServerNow < 0.0))
	{
		SetRecoveryWaitReason(TEXT("ServerClock"));
		return;
	}
	const double Elapsed = bAuthority ? 0.0 : FMath::Max(
		0.0, ServerNow - Approval.PlaybackServerTime);
	if (!Approval.Selection.GetPlaybackPosition(Elapsed, StartPosition, Remaining))
	{
		if (!bAuthority && Elapsed > 0.0)
		{
			SetRecoveryWaitReason(TEXT("PlaybackAlreadyElapsed"));
			Action.bMontageFinished = true;
			return;
		}
		AbortAction(TEXT("Invalid recovery montage path"));
		return;
	}
	LaunchRecoveryMontage(Session, Approval.Attempt, Approval.Selection, StartPosition, Remaining, Elapsed,
		bAuthority, /*bPredicted=*/false);
}

bool UIMGGameplayAbility_Ragdoll::LaunchRecoveryMontage(
	uint16 Session, uint32 Attempt, const FRagdollRecoverySelection& Selection,
	float StartPosition, float Remaining, double Elapsed, bool bAuthority, bool bPredicted)
{
	if (!Selection.Montage || !IsActionCurrent(Session))
	{
		return false;
	}
	Action.RecoveryDeadline = GetWorld()->GetTimeSeconds() + Remaining +
		Selection.Montage->BlendOut.GetBlendTime() + RecoveryStartTimeout;
	Action.ActiveRecoveryMontage = Selection.Montage;
	Action.RecoveryWaitReason = NAME_None;
	UE_LOG(LogIMGAbilitySystem, Verbose, TEXT("[RagdollGA] Playback start Avatar=%s Role=%d Session=%u Attempt=%u Predicted=%d Montage=%s Position=%.3f Elapsed=%.3f Remaining=%.3f"),
		*GetPathNameSafe(Action.Avatar.Get()), static_cast<int32>(Action.Avatar->GetLocalRole()), Session, Attempt,
		bPredicted, *GetNameSafe(Selection.Montage), StartPosition, Elapsed, Remaining);
	// Leave bStopWhenAbilityEnds=false so normal BlendOut completions glide into locomotion; EndAbility stops on cancel.
	MontageTask = UAbilityTask_PlayMontageAndWait::CreatePlayMontageAndWaitProxy(
		this, NAME_None, Selection.Montage, Selection.PlayRate, NAME_None, false, 1.f, StartPosition, true);
	if (bCompleteOnMontageBlendOut)
	{
		MontageTask->OnBlendOut.AddDynamic(this, &ThisClass::OnRecoveryCompleted);
	}
	MontageTask->OnCompleted.AddDynamic(this, &ThisClass::OnRecoveryCompleted);
	MontageTask->OnInterrupted.AddDynamic(this, &ThisClass::OnRecoveryInterrupted);
	MontageTask->OnCancelled.AddDynamic(this, &ThisClass::OnRecoveryCancelled);
	MontageTask->ReadyForActivation();
	if (!IsActionCurrent(Session))
	{
		return false;
	}
	const ACharacter* Character = Cast<ACharacter>(Action.Avatar.Get());
	const UAnimInstance* Anim = Character && Character->GetMesh() ? Character->GetMesh()->GetAnimInstance() : nullptr;
	if (!Anim || !Anim->GetActiveInstanceForMontage(Selection.Montage))
	{
		if (!bPredicted)
		{
			AbortAction(TEXT("Recovery montage did not start"));
		}
		return false;
	}
	if (bAuthority)
	{
		uint8 PlayInstanceId = 0;
		if (!Action.ASC->GetActiveReplicatedMontagePlayInstanceId(Selection.Montage, PlayInstanceId) ||
			!Action.Body->PublishRecoveryMontageInstance(Session, Attempt, PlayInstanceId))
		{
			AbortAction(TEXT("Recovery montage instance could not be published"));
			return false;
		}
	}
	return true;
}

void UIMGGameplayAbility_Ragdoll::OnRecoveryCompleted()
{
	if (!IsActionCurrent(Action.Session) || Action.bMontageFinished)
	{
		return;
	}
	Action.bMontageFinished = true;
	Action.CompletionFrame = GFrameCounter;
	if (CurrentActorInfo && CurrentActorInfo->IsNetAuthority())
	{
		if (UWorld* World = GetWorld())
		{
			// Complete on the exact next frame instead of holding movement locked until the next CheckInterval tick.
			CompletionTimer = World->GetTimerManager().SetTimerForNextTick(this, &ThisClass::CheckRagdoll);
		}
	}
}

void UIMGGameplayAbility_Ragdoll::OnRecoveryInterrupted()
{
	if (!IsActionCurrent() || Action.bMontageFinished)
	{
		return;
	}
	if (IsDeathHandoff())
	{
		OnRecoveryCancelled();
		return;
	}
	if (Action.bPredictedRecovery)
	{
		// A notify may stop playback before approval arrives. Keep the attempt until authority accepts or rejects it.
		Action.bMontageStopPending = true;
		if (!bProcessingAction)
		{
			CheckRagdoll();
		}
		return;
	}
	AbortAction(TEXT("Recovery montage stopped"));
}

void UIMGGameplayAbility_Ragdoll::OnRecoveryCancelled()
{
	if (!IsActionCurrent())
	{
		return;
	}
	if (IsDeathHandoff())
	{
		AbortAction(TEXT("Recovery cancelled by death or disabled movement"));
		return;
	}
	if (Action.bPredictedRecovery && CurrentActorInfo && !CurrentActorInfo->IsNetAuthority())
	{
		const FRagdollRecoveryRepState& Approval = Action.Body->GetRecoveryApproval();
		if (!Approval.bApproved && !Approval.bEnded)
		{
			RollbackPredictedRecovery(TEXT("Predicted recovery montage task cancelled or failed"));
			return;
		}
	}
	AbortAction(TEXT("Recovery montage task cancelled or failed"));
}
