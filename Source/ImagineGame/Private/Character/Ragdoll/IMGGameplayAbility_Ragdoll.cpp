#include "Character/Ragdoll/IMGGameplayAbility_Ragdoll.h"

#include "AbilitySystem/IMGAbilitySystemComponent.h"
#include "Abilities/Tasks/AbilityTask_PlayMontageAndWait.h"
#include "Animation/AnimInstance.h"
#include "Animation/AnimMontage.h"
#include "Character/IMGCharacterMovementComponent.h"
#include "Character/IMGHealthComponent.h"
#include "Character/Ragdoll/IMGRagdollComponent.h"
#include "Character/Ragdoll/IMGRagdollDebug.h"
#include "Components/SkeletalMeshComponent.h"
#include "Engine/PackageMapClient.h"
#include "Engine/World.h"
#include "GameFramework/Character.h"
#include "GameplayPrediction.h"
#include "IMGGameplayTags.h"
#include "IMGLogChannels.h"
#include "Templates/UnrealTemplate.h"
#include "TimerManager.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(IMGGameplayAbility_Ragdoll)

namespace IMGRagdollAbility
{
	constexpr double MaxTotalRagdollTimeMultiplier = 2.0;
}

bool FRagdollRecoveryTargetData::NetSerialize(FArchive& Ar, UPackageMap* Map, bool& bOutSuccess)
{
	bOutSuccess = Map != nullptr;
	if (!Map)
	{
		return false;
	}
	Ar << Session << Attempt << ImpactRevision << BodyReferenceSequence << SampleServerTime << StableSeconds;
	bool bLinearSuccess = false;
	bool bAngularSuccess = false;
	LinearVelocity.NetSerialize(Ar, Map, bLinearSuccess);
	AngularVelocityRadians.NetSerialize(Ar, Map, bAngularSuccess);
	UObject* MontageObject = Selection.Montage.Get();
	bOutSuccess &= Map->SerializeObject(Ar, UAnimMontage::StaticClass(), MontageObject);
	if (Ar.IsLoading())
	{
		Selection.Montage = Cast<UAnimMontage>(MontageObject);
	}
	Ar << Selection.StartTime << Selection.PlayRate << Selection.BodyLocalOffset;
	bOutSuccess &= bLinearSuccess && bAngularSuccess && !Ar.IsError();
	return true;
}

UIMGGameplayAbility_Ragdoll::UIMGGameplayAbility_Ragdoll(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	InstancingPolicy = EGameplayAbilityInstancingPolicy::InstancedPerActor;
	NetExecutionPolicy = EGameplayAbilityNetExecutionPolicy::ServerInitiated;
	ActivationPolicy = EIMGAbilityActivationPolicy::OnInputTriggered;
	ActivationGroup = EIMGAbilityActivationGroup::Independent;
	bServerRespectsRemoteAbilityCancellation = false;
	SetAssetTags(FGameplayTagContainer(IMGGameplayTags::Ability_Type_Action_Ragdoll));
	ActivationOwnedTags.AddTag(IMGGameplayTags::Status_Ragdoll);
	ActivationOwnedTags.AddTag(TAG_Gameplay_AbilityInputBlocked);
	ActivationBlockedTags.AddTag(IMGGameplayTags::Status_Ragdoll);
	ActivationBlockedTags.AddTag(IMGGameplayTags::Status_Death);
	if (HasAnyFlags(RF_ClassDefaultObject))
	{
		FAbilityTriggerData Trigger;
		Trigger.TriggerTag = IMGGameplayTags::GameplayEvent_Ragdoll;
		Trigger.TriggerSource = EGameplayAbilityTriggerSource::GameplayEvent;
		AbilityTriggers.Add(Trigger);
	}
}

bool UIMGGameplayAbility_Ragdoll::AreSettingsValid() const
{
	return FMath::IsFinite(MinimumRagdollTime) && MinimumRagdollTime >= 0.f &&
		FMath::IsFinite(RequiredStableTime) && RequiredStableTime > 0.f &&
		FMath::IsFinite(MaxStableLinearSpeed) && MaxStableLinearSpeed >= 0.f &&
		FMath::IsFinite(MaxStableAngularSpeedRadians) && MaxStableAngularSpeedRadians >= 0.f &&
		FMath::IsFinite(CheckInterval) && CheckInterval > 0.f &&
		FMath::IsFinite(SelectionRetryInterval) && SelectionRetryInterval > 0.f &&
		FMath::IsFinite(MaxRagdollTime) && MaxRagdollTime >= MinimumRagdollTime + RequiredStableTime &&
		FMath::IsFinite(SoftRecoveryDelay) && SoftRecoveryDelay >= 0.f &&
		FMath::IsFinite(SoftRecoverySpeedMultiplier) && SoftRecoverySpeedMultiplier >= 1.f &&
		FMath::IsFinite(MinSoftStableTime) && MinSoftStableTime > 0.f &&
		FMath::IsFinite(RecoveryStartTimeout) && RecoveryStartTimeout > 0.f && !AdditionalVelocity.ContainsNaN();
}

bool UIMGGameplayAbility_Ragdoll::ShouldAbilityRespondToEvent(
	const FGameplayAbilityActorInfo* ActorInfo, const FGameplayEventData* Payload) const
{
	return Payload && Payload->EventTag == IMGGameplayTags::GameplayEvent_Ragdoll &&
		Super::ShouldAbilityRespondToEvent(ActorInfo, Payload);
}

bool UIMGGameplayAbility_Ragdoll::CanActivateAbility(
	FGameplayAbilitySpecHandle Handle, const FGameplayAbilityActorInfo* ActorInfo,
	const FGameplayTagContainer* SourceTags, const FGameplayTagContainer* TargetTags,
	FGameplayTagContainer* OptionalRelevantTags) const
{
	if (bProcessingAction || !AreSettingsValid() || !ActorInfo || !ActorInfo->AvatarActor.IsValid() ||
		!Super::CanActivateAbility(Handle, ActorInfo, SourceTags, TargetTags, OptionalRelevantTags))
	{
		return false;
	}
	const ACharacter* Character = Cast<ACharacter>(ActorInfo->AvatarActor.Get());
	const UIMGRagdollComponent* Body = UIMGRagdollComponent::FindRagdollComponent(Character);
	const UIMGHealthComponent* Health = UIMGHealthComponent::FindHealthComponent(Character);
	if (!Body || !Body->IsRagdollAvailable() || (Health && (Health->IsDeadOrDying() || Health->GetHealth() <= 0.f)))
	{
		return false;
	}
	return !ActorInfo->IsNetAuthority() ||
		(Body->IsRagdollReady() && Body->GetRagdollPhase() == ERagdollPhase::Inactive);
}

bool UIMGGameplayAbility_Ragdoll::IsActionCurrent(uint16 ExpectedSession) const
{
	return IsActive() && !bIsAbilityEnding && Action.Stage != EActionStage::Ending &&
		Action.Avatar.IsValid() && !Action.Avatar->IsActorBeingDestroyed() &&
		Action.ASC.IsValid() && Action.ASC->GetAvatarActor() == Action.Avatar.Get() &&
		Action.Body.IsValid() && Action.Body->GetOwner() == Action.Avatar.Get() &&
		Action.Body->IsRagdollAvailable() && Action.Movement.IsValid() &&
		(!ExpectedSession || (ExpectedSession == Action.Session &&
			Action.Body->GetRagdollSession() == ExpectedSession &&
			Action.Movement->GetRagdollMovementSession() == ExpectedSession));
}

bool UIMGGameplayAbility_Ragdoll::IsDeathHandoff() const
{
	const UIMGHealthComponent* Health = Action.Health.Get();
	return (Health && (Health->GetHealth() <= 0.f || Health->IsDeadOrDying())) ||
		(Action.ASC.IsValid() && Action.ASC->HasMatchingGameplayTag(IMGGameplayTags::Status_Death)) ||
		(Action.Movement.IsValid() && Action.Movement->MovementMode == MOVE_None);
}

void UIMGGameplayAbility_Ragdoll::ActivateAbility(FGameplayAbilitySpecHandle Handle,
	const FGameplayAbilityActorInfo* ActorInfo, FGameplayAbilityActivationInfo ActivationInfo,
	const FGameplayEventData* TriggerEventData)
{
	TGuardValue<bool> Processing(bProcessingAction, true);
	Action.Reset();
	Action.Avatar = ActorInfo ? ActorInfo->AvatarActor.Get() : nullptr;
	Action.ASC = ActorInfo ? Cast<UIMGAbilitySystemComponent>(ActorInfo->AbilitySystemComponent.Get()) : nullptr;
	Action.Spec = Handle;
	Action.ActivationKey = ActivationInfo.GetActivationPredictionKey();
	Action.Body = UIMGRagdollComponent::FindRagdollComponent(Action.Avatar.Get());
	Action.Health = UIMGHealthComponent::FindHealthComponent(Action.Avatar.Get());
	const ACharacter* Character = Cast<ACharacter>(Action.Avatar.Get());
	Action.Movement = Character ? Cast<UIMGCharacterMovementComponent>(Character->GetCharacterMovement()) : nullptr;
	Action.ActivatedTime = GetWorld() ? GetWorld()->GetTimeSeconds() : 0.0;
	Action.LastActivityTime = Action.ActivatedTime;
	Action.PreviousCheckTime = Action.ActivatedTime;
	Super::ActivateAbility(Handle, ActorInfo, ActivationInfo, TriggerEventData);
	if (IsActionCurrent())
	{
		// Replaceable movement actions release their root motion/collision before body ownership begins.
		Action.ASC->CancelActivationGroupAbilities(EIMGAbilityActivationGroup::Exclusive_Replaceable, this, ActorInfo->IsNetAuthority());
	}
	if (!IsActionCurrent() || !Action.Body->BindRecoveryAbilitySystem(Action.ASC.Get()))
	{
		AbortAction(TEXT("Activation infrastructure unavailable"));
		return;
	}
	Action.Body->OnRagdollStarted.AddUniqueDynamic(this, &ThisClass::HandleBodySessionEvent);
	Action.Body->OnRecoveryStarted.AddUniqueDynamic(this, &ThisClass::HandleBodySessionEvent);
	Action.Body->OnRagdollEnded.AddUniqueDynamic(this, &ThisClass::HandleBodyEnded);
	Action.Body->OnRagdollBodyUnavailable.AddUniqueDynamic(this, &ThisClass::HandleBodyUnavailable);
	RecoveryApprovalHandle = Action.Body->OnRecoveryApprovalUpdated.AddUObject(this, &ThisClass::HandleRecoveryApprovalUpdated);
	ImpactHandle = Action.ASC->AddGameplayEventTagContainerDelegate(
		FGameplayTagContainer(IMGGameplayTags::GameplayEvent_Ragdoll_Impact),
		FGameplayEventTagMulticastDelegate::FDelegate::CreateUObject(this, &ThisClass::OnImpact));
	if (ActorInfo->IsNetAuthority())
	{
		if (!CommitAbility(Handle, ActorInfo, ActivationInfo) || !IsActionCurrent())
		{
			AbortAction(TEXT("Entry commit failed"));
			return;
		}
		Action.ASC->CancelAbilitiesByFunc(
			[this](const UIMGGameplayAbility* Other, FGameplayAbilitySpecHandle)
			{
				return Other != this && Other->GetActivationPolicy() != EIMGAbilityActivationPolicy::OnSpawn;
			}, true);
		if (!IsActionCurrent())
		{
			AbortAction(TEXT("Avatar changed while cancelling incompatible actions"));
			return;
		}
		const TWeakObjectPtr<UIMGRagdollComponent> StartingBody = Action.Body;
		const TWeakObjectPtr<UIMGCharacterMovementComponent> StartingMovement = Action.Movement;
		const uint16 PreviousSession = StartingBody->GetRagdollSession();
		const bool bStarted = StartingBody->StartRagdoll(AdditionalVelocity);
		if (!IsActive() || bIsAbilityEnding)
		{
			// Entry callbacks can cancel this activation before its new session is assigned to Action.
			if (StartingBody.IsValid() && StartingMovement.IsValid() &&
				StartingBody->GetRagdollSession() != PreviousSession &&
				StartingMovement->GetRagdollMovementPhase() != ERagdollPhase::Inactive &&
				!StartingMovement->GetRagdollMovementState().bExternalTransition)
			{
				const UIMGHealthComponent* Health = UIMGHealthComponent::FindHealthComponent(StartingBody->GetOwner());
				if ((Health && (Health->GetHealth() <= 0.f || Health->IsDeadOrDying())) ||
					StartingMovement->MovementMode == MOVE_None)
				{
					StartingBody->HandOffRagdollBody(StartingBody->GetRagdollSession());
					StartingMovement->SetMovementMode(MOVE_None);
				}
				StartingBody->AbortRagdoll(StartingBody->GetRagdollSession(), true);
			}
			return;
		}
		if (StartingBody.IsValid() && StartingBody->GetRagdollSession() != PreviousSession)
		{
			Action.Session = StartingBody->GetRagdollSession();
		}
		if (!bStarted || !IsActionCurrent(Action.Session) || !Action.Session || Action.bBodyFailedDuringEntry)
		{
			AbortAction(TEXT("Body entry failed"));
			return;
		}
		Action.Body->BeginRecoverySession(
			Action.Session, Action.ActivationKey.Current, Action.Body->GetRagdollServerTime() + MinimumRagdollTime);
		Action.Stage = EActionStage::Settling;
		UE_LOG(LogIMGAbilitySystem, Verbose, TEXT("[RagdollGA] Started Avatar=%s Session=%u Key=%d"),
			*GetNameSafe(Action.Avatar.Get()), Action.Session, Action.ActivationKey.Current);
		TargetDataHandle = Action.ASC->AbilityTargetDataSetDelegate(Handle, Action.ActivationKey)
			.AddUObject(this, &ThisClass::OnRecoveryTargetData);
		TargetCancelledHandle = Action.ASC->AbilityTargetDataCancelledDelegate(Handle, Action.ActivationKey)
			.AddUObject(this, &ThisClass::OnRecoveryTargetDataCancelled);
		Action.ASC->CallReplicatedTargetDataDelegatesIfSet(Handle, Action.ActivationKey);
	}
	if (!IsActionCurrent())
	{
		return;
	}
	if (UWorld* World = GetWorld())
	{
		World->GetTimerManager().SetTimer(CheckTimer, this, &ThisClass::CheckRagdoll, CheckInterval, true);
		if (!ActorInfo->IsNetAuthority())
		{
			// Pick up an already-replicated approval on the next tick instead of waiting a full CheckInterval.
			CompletionTimer = World->GetTimerManager().SetTimerForNextTick(this, &ThisClass::CheckRagdoll);
		}
	}
	PublishDebugSnapshot();
#if IMG_RAGDOLL_DEBUG_ENABLED
	if (IMGRagdollDebug::IsObserving(Action.Avatar.Get()))
	{
		IMGRagdollDebug::FScope Scope(Action.Avatar.Get(), IMGRagdollDebug::EPhase::Entry);
		IMGRagdollDebug::Event(Action.Avatar.Get(), TEXT("AbilityActivated"),
			FString::Printf(TEXT("Session=%u Authority=%d"), Action.Session, ActorInfo->IsNetAuthority() ? 1 : 0),
			false, IMGRagdollDebug::EStage::Ability, Action.Spec.ToString(), Action.ActivationKey.Current);
	}
#endif
}

void UIMGGameplayAbility_Ragdoll::TickAwaitingAuthorityEnd(double Now)
{
	if (Action.Body->GetRagdollSession() != Action.Session)
	{
		AbortAction(TEXT("Authority end changed movement session"));
	}
	else if (Action.Body->GetRagdollPhase() == ERagdollPhase::Inactive)
	{
		const ERagdollEndReason Reason = Action.Movement->GetRagdollMovementState().EndReason;
		Action.bCompleted = Reason == ERagdollEndReason::Recovered;
		Action.bTransferred = Reason == ERagdollEndReason::Transferred;
		EndAbility(CurrentSpecHandle, CurrentActorInfo, CurrentActivationInfo, false,
			!Action.bCompleted && !Action.bTransferred);
	}
	else if (Now > Action.AuthorityEndDeadline)
	{
		AbortAction(TEXT("Authority end movement state timed out"));
	}
}

void UIMGGameplayAbility_Ragdoll::TickEntering(const FRagdollRecoveryRepState& Approval, double Now)
{
	if (Approval.Session != 0 && Approval.ActivationKey == Action.ActivationKey.Current &&
		!Approval.bEnded && Approval.Session == Action.Body->GetRagdollSession())
	{
		Action.Session = Approval.Session;
		Action.ImpactRevision = Approval.ImpactRevision;
		Action.Stage = Approval.bApproved ? EActionStage::Recovering : EActionStage::Settling;
		if (Approval.bApproved)
		{
			CheckRecovery();
		}
	}
	else if (Now - Action.ActivatedTime > RecoveryStartTimeout)
	{
		AbortAction(TEXT("Authority session did not arrive"));
	}
}

void UIMGGameplayAbility_Ragdoll::HandleApprovalRetired(const FRagdollRecoveryRepState& Approval)
{
	if (!CurrentActorInfo->IsNetAuthority())
	{
		if (Action.Body->GetRagdollSession() == Action.Session &&
			Action.Body->GetRagdollPhase() != ERagdollPhase::Inactive)
		{
			if (Approval.Session == Action.Session && Approval.bEnded)
			{
				WaitForAuthorityEnd();
			}
			return;
		}
		Action.bCompleted = Action.Movement->GetRagdollMovementState().EndReason == ERagdollEndReason::Recovered;
		EndAbility(CurrentSpecHandle, CurrentActorInfo, CurrentActivationInfo, false, !Action.bCompleted);
		return;
	}
	AbortAction(TEXT("Recovery approval retired"));
}

void UIMGGameplayAbility_Ragdoll::CheckRagdoll()
{
	if (bProcessingAction)
	{
		return;
	}
	TGuardValue<bool> Processing(bProcessingAction, true);
	if (!IsActionCurrent() || IsDeathHandoff())
	{
		AbortAction(TEXT("Action invalidated or death took control"));
		return;
	}
	const double Now = GetWorld()->GetTimeSeconds();
	if (Action.bAwaitingAuthorityEnd)
	{
		TickAwaitingAuthorityEnd(Now);
		return;
	}
	if (Now - Action.PreviousCheckTime > static_cast<double>(CheckInterval) * 2.0)
	{
		Action.StableStartTime = -1.0;
		Action.UnstableGraceTicks = 0;
	}
	Action.PreviousCheckTime = Now;
	const FRagdollRecoveryRepState& Approval = Action.Body->GetRecoveryApproval();
	if (Action.Stage == EActionStage::Entering)
	{
		TickEntering(Approval, Now);
		return;
	}
	if (Approval.Session != Action.Session || Approval.bEnded)
	{
		HandleApprovalRetired(Approval);
		return;
	}
	if (Approval.ImpactRevision != Action.ImpactRevision)
	{
		Action.ImpactRevision = Approval.ImpactRevision;
		Action.LastActivityTime = Now;
		Action.StableStartTime = -1.0;
		Action.UnstableGraceTicks = 0;
		Action.NextSelectionTime = 0.0;
		if (Action.bPredictedRecovery && !Approval.bApproved)
		{
			RollbackPredictedRecovery(TEXT("Impact superseded predicted recovery"));
		}
	}
	if (Action.bPredictedRecovery)
	{
		ReconcilePredictedRecovery(Approval, Now);
		if (!IsActionCurrent(Action.Session) || Action.bPredictedRecovery)
		{
			return;
		}
	}
	if (Approval.bApproved)
	{
		Action.Stage = EActionStage::Recovering;
		CheckRecovery();
	}
	else if (const double TimeoutAllowance = CurrentActorInfo->IsNetAuthority() ? 0.0 : static_cast<double>(RecoveryStartTimeout);
		Now - Action.LastActivityTime > static_cast<double>(MaxRagdollTime) + TimeoutAllowance
		|| Now - Action.ActivatedTime > static_cast<double>(MaxRagdollTime) * IMGRagdollAbility::MaxTotalRagdollTimeMultiplier + TimeoutAllowance)
	{
		if (!CurrentActorInfo->IsNetAuthority() || !TryEmergencyFallbackRecovery())
		{
			AbortAction(TEXT("Ragdoll maximum wait exceeded"));
		}
	}
	else if (CurrentActorInfo->IsLocallyControlled() ||
		(CurrentActorInfo->IsNetAuthority() && Cast<ACharacter>(Action.Avatar.Get()) &&
			!Cast<ACharacter>(Action.Avatar.Get())->IsPlayerControlled()))
	{
		CheckSettling();
	}
	PublishDebugSnapshot();
}

void UIMGGameplayAbility_Ragdoll::OnImpact(FGameplayTag Tag, const FGameplayEventData*)
{
	if (Tag != IMGGameplayTags::GameplayEvent_Ragdoll_Impact || !IsActionCurrent() ||
		!CurrentActorInfo->IsNetAuthority() || Action.Stage == EActionStage::Recovering)
	{
		return;
	}
	Action.StableStartTime = -1.0;
	Action.UnstableGraceTicks = 0;
	if (const UWorld* World = GetWorld())
	{
		Action.LastActivityTime = World->GetTimeSeconds();
	}
	Action.Body->DelayRecoverySession(
		Action.Session, Action.Body->GetRagdollServerTime() + MinimumRagdollTime);
	Action.ImpactRevision = Action.Body->GetRecoveryApproval().ImpactRevision;
#if IMG_RAGDOLL_DEBUG_ENABLED
	if (IMGRagdollDebug::IsObserving(Action.Avatar.Get()))
	{
		IMGRagdollDebug::FScope Scope(Action.Avatar.Get(), IMGRagdollDebug::EPhase::Settling);
		IMGRagdollDebug::Event(Action.Avatar.Get(), TEXT("Impact"),
			FString::Printf(TEXT("Session=%u ImpactRevision=%u"), Action.Session, Action.ImpactRevision),
			false, IMGRagdollDebug::EStage::Ability, Action.Spec.ToString(), Action.ActivationKey.Current);
	}
#endif
}

void UIMGGameplayAbility_Ragdoll::HandleBodySessionEvent(int32 Session)
{
	if (!bProcessingAction && IsActionCurrent() && (!Action.Session || Session == Action.Session))
	{
		CheckRagdoll();
	}
}

void UIMGGameplayAbility_Ragdoll::HandleRecoveryApprovalUpdated()
{
	if (!bProcessingAction && IsActionCurrent())
	{
		CheckRagdoll();
	}
}

void UIMGGameplayAbility_Ragdoll::HandleBodyEnded(int32 Session, ERagdollEndReason Reason)
{
	if (!Action.Session || Session != Action.Session || bIsAbilityEnding)
	{
		return;
	}
	Action.bTransferred = Reason == ERagdollEndReason::Transferred;
	if (Action.bTransferred)
	{
		EndAbility(CurrentSpecHandle, CurrentActorInfo, CurrentActivationInfo, true, false);
	}
	else if (Reason == ERagdollEndReason::Recovered && CurrentActorInfo && !CurrentActorInfo->IsNetAuthority())
	{
		if (Action.bPredictedRecovery && Action.Body.IsValid())
		{
			Action.Body->DiscardRecoveryPrediction();
			Action.bPredictedRecovery = false;
		}
		Action.bCompleted = true;
		EndAbility(CurrentSpecHandle, CurrentActorInfo, CurrentActivationInfo, false, false);
	}
	else if (!Action.bCompleted)
	{
		AbortAction(TEXT("Body session ended"));
	}
}

void UIMGGameplayAbility_Ragdoll::HandleBodyUnavailable(int32 Session, ERagdollBodyIssue Issue)
{
	if (bIsAbilityEnding || IsWaitingRagdollBodyIssue(Issue) || Issue == ERagdollBodyIssue::None)
	{
		return;
	}
	if (Action.Stage == EActionStage::Entering && Action.Session == 0)
	{
		Action.bBodyFailedDuringEntry = true;
		return;
	}
	if (Session == Action.Session)
	{
		AbortAction(TEXT("Body execution resource unavailable"));
	}
}

void UIMGGameplayAbility_Ragdoll::PublishDebugSnapshot(
	float StableSeconds,
	float EffectiveMaxLinear,
	float EffectiveMaxAngular,
	float EffectiveRequiredStable) const
{
#if IMG_RAGDOLL_DEBUG_ENABLED
	const AActor* Avatar = Action.Avatar.Get();
	if (!IMGRagdollDebug::IsObserving(Avatar))
	{
		return;
	}
	IMGRagdollDebug::FAbilitySnapshot Snap;
	static const TCHAR* StageNames[] = {
		TEXT("Entering"), TEXT("Settling"), TEXT("SelectingRecovery"), TEXT("Recovering"), TEXT("Ending")
	};
	const int32 StageIndex = FMath::Clamp(static_cast<int32>(Action.Stage), 0, static_cast<int32>(UE_ARRAY_COUNT(StageNames) - 1));
	Snap.Stage = StageNames[StageIndex];
	Snap.AbilitySpec = Action.Spec.ToString();
	Snap.AbilityClassPath = GetClass()->GetPathName();
	Snap.RecoveryWaitReason = Action.RecoveryWaitReason.IsNone() ? FString() : Action.RecoveryWaitReason.ToString();
	Snap.PredictionKey = Action.ActivationKey.Current;
	Snap.Session = Action.Session;
	Snap.ImpactRevision = Action.ImpactRevision;
	Snap.Attempt = Action.PlayingAttempt ? Action.PlayingAttempt : Action.NextAttempt;
	Snap.StableSeconds = StableSeconds;
	Snap.RequiredStableTime = EffectiveRequiredStable > 0.f ? EffectiveRequiredStable : RequiredStableTime;
	Snap.EffectiveMaxLinearSpeed = EffectiveMaxLinear > 0.f ? EffectiveMaxLinear : MaxStableLinearSpeed;
	Snap.EffectiveMaxAngularSpeed = EffectiveMaxAngular > 0.f ? EffectiveMaxAngular : MaxStableAngularSpeedRadians;
	Snap.bActive = IsActive();
	Snap.bPredictedRecovery = Action.bPredictedRecovery;
	Snap.bAwaitingAuthorityEnd = Action.bAwaitingAuthorityEnd;
	IMGRagdollDebug::UpdateAbilitySnapshot(Avatar, Snap);
#else
	(void)StableSeconds;
	(void)EffectiveMaxLinear;
	(void)EffectiveMaxAngular;
	(void)EffectiveRequiredStable;
#endif
}

void UIMGGameplayAbility_Ragdoll::AbortAction(const TCHAR* Reason)
{
	UE_LOG(LogIMGAbilitySystem, Verbose, TEXT("[RagdollGA] Abort Avatar=%s Role=%d Session=%u Wait=%s Reason=%s"),
		*GetPathNameSafe(Action.Avatar.Get()), Action.Avatar.IsValid() ? static_cast<int32>(Action.Avatar->GetLocalRole()) : -1,
		Action.Session, *Action.RecoveryWaitReason.ToString(), Reason);
#if IMG_RAGDOLL_DEBUG_ENABLED
	if (IMGRagdollDebug::IsObserving(Action.Avatar.Get()))
	{
		IMGRagdollDebug::FScope Scope(Action.Avatar.Get(), IMGRagdollDebug::EPhase::Lifecycle);
		IMGRagdollDebug::Event(Action.Avatar.Get(), TEXT("AbilityAbort"),
			FString::Printf(TEXT("Wait=%s Reason=%s"), *Action.RecoveryWaitReason.ToString(), Reason),
			true, IMGRagdollDebug::EStage::Ability, Action.Spec.ToString(), Action.ActivationKey.Current);
	}
#endif
	if (IsActive() && !bIsAbilityEnding)
	{
		EndAbility(CurrentSpecHandle, CurrentActorInfo, CurrentActivationInfo,
			CurrentActorInfo && CurrentActorInfo->IsNetAuthority(), true);
	}
}

void UIMGGameplayAbility_Ragdoll::ClearMontageTaskBindings(bool bEndTask)
{
	if (IsValid(MontageTask))
	{
		MontageTask->OnBlendOut.RemoveAll(this);
		MontageTask->OnCompleted.RemoveAll(this);
		MontageTask->OnInterrupted.RemoveAll(this);
		MontageTask->OnCancelled.RemoveAll(this);
		if (bEndTask)
		{
			MontageTask->EndTask();
		}
	}
	MontageTask = nullptr;
}

void UIMGGameplayAbility_Ragdoll::StopActiveRecoveryMontage(bool bImmediate)
{
	const TWeakObjectPtr<UAnimMontage> ActiveMontage = Action.ActiveRecoveryMontage;
	Action.ActiveRecoveryMontage.Reset();
	Action.bMontageFinished = false;
	Action.bMontageStopPending = false;
	Action.CompletionFrame = MAX_uint64;
	ClearMontageTaskBindings(/*bEndTask=*/!bIsAbilityEnding);
	if (!ActiveMontage.IsValid())
	{
		return;
	}
	const float BlendOutOverride = bImmediate ? 0.f : -1.f;
	const ACharacter* OwnerCharacter = Cast<ACharacter>(Action.Avatar.Get());
	UAnimInstance* Anim = OwnerCharacter && OwnerCharacter->GetMesh() ? OwnerCharacter->GetMesh()->GetAnimInstance() : nullptr;
	if (Action.ASC.IsValid() && Action.ASC->GetCurrentMontage() == ActiveMontage.Get() && Anim &&
		Anim->GetActiveInstanceForMontage(ActiveMontage.Get()))
	{
		Action.ASC->CurrentMontageStop(BlendOutOverride);
	}
	else if (Anim)
	{
		if (FAnimMontageInstance* Instance = Anim->GetInstanceForMontage(ActiveMontage.Get());
			Instance && (bImmediate || !Instance->IsStopped()))
		{
			// Preserve a notify's existing blend settings; immediate prediction rollback must still remove its weight.
			Instance->Stop(FAlphaBlend(ActiveMontage->BlendOut, bImmediate ? 0.f : ActiveMontage->BlendOut.GetBlendTime()));
		}
	}
}

void UIMGGameplayAbility_Ragdoll::RemoveActionBindings()
{
	if (UWorld* World = GetWorld())
	{
		World->GetTimerManager().ClearTimer(CheckTimer);
		World->GetTimerManager().ClearTimer(CompletionTimer);
	}
	if (UIMGRagdollComponent* Body = Action.Body.Get())
	{
		Body->OnRagdollStarted.RemoveDynamic(this, &ThisClass::HandleBodySessionEvent);
		Body->OnRecoveryStarted.RemoveDynamic(this, &ThisClass::HandleBodySessionEvent);
		Body->OnRagdollEnded.RemoveDynamic(this, &ThisClass::HandleBodyEnded);
		Body->OnRagdollBodyUnavailable.RemoveDynamic(this, &ThisClass::HandleBodyUnavailable);
		Body->OnRecoveryApprovalUpdated.Remove(RecoveryApprovalHandle);
	}
	RecoveryApprovalHandle.Reset();
	if (UIMGAbilitySystemComponent* ASC = Action.ASC.Get())
	{
		ASC->RemoveGameplayEventTagContainerDelegate(
			FGameplayTagContainer(IMGGameplayTags::GameplayEvent_Ragdoll_Impact), ImpactHandle);
		ASC->AbilityTargetDataSetDelegate(Action.Spec, Action.ActivationKey).Remove(TargetDataHandle);
		ASC->AbilityTargetDataCancelledDelegate(Action.Spec, Action.ActivationKey).Remove(TargetCancelledHandle);
		ASC->ConsumeClientReplicatedTargetData(Action.Spec, Action.ActivationKey);
	}
	ImpactHandle.Reset();
	TargetDataHandle.Reset();
	TargetCancelledHandle.Reset();
	ClearMontageTaskBindings(/*bEndTask=*/false);
}

void UIMGGameplayAbility_Ragdoll::WaitForAuthorityEnd()
{
	const UWorld* World = GetWorld();
	if (Action.bAwaitingAuthorityEnd || !World)
	{
		return;
	}
	Action.bAwaitingAuthorityEnd = true;
	Action.AuthorityEndDeadline = World->GetTimeSeconds() + RecoveryStartTimeout;
	SetRecoveryWaitReason(TEXT("AuthorityEndMovement"));
}

void UIMGGameplayAbility_Ragdoll::EndAbility(FGameplayAbilitySpecHandle Handle,
	const FGameplayAbilityActorInfo* ActorInfo, FGameplayAbilityActivationInfo ActivationInfo,
	bool bReplicateEndAbility, bool bWasCancelled)
{
	if (Action.Spec.IsValid() && (Action.Spec != Handle ||
		Action.ActivationKey != ActivationInfo.GetActivationPredictionKey()))
	{
		return;
	}
	if (!IsEndAbilityValid(Handle, ActorInfo))
	{
		return;
	}
	if (ScopeLockCount > 0)
	{
		WaitingToExecute.Add(FPostLockDelegate::CreateUObject(
			this, &ThisClass::EndAbility, Handle, ActorInfo, ActivationInfo, bReplicateEndAbility, bWasCancelled));
		return;
	}
	if (!bWasCancelled && ActorInfo && !ActorInfo->IsNetAuthority() && RemoteInstanceEnded
		&& !Action.bCompleted && !Action.bTransferred && Action.Session != 0 && GetWorld()
		&& IsActionCurrent(Action.Session)
		&& Action.Body->GetRagdollPhase() != ERagdollPhase::Inactive)
	{
		// GAS end RPC and CMC properties have independent delivery order. Retire using the authoritative end reason.
		WaitForAuthorityEnd();
		return;
	}
	TGuardValue<bool> Processing(bProcessingAction, true);
	{
		TGuardValue<bool> Ending(bIsAbilityEnding, true);
		if (ActorInfo && ActorInfo->IsNetAuthority())
		{
			bWasCancelled |= !Action.bCompleted && !Action.bTransferred;
		}
		UE_LOG(LogIMGAbilitySystem, Verbose, TEXT("[RagdollGA] End Avatar=%s Role=%d Session=%u Completed=%d Cancelled=%d Transferred=%d RemoteEnd=%d"),
			*GetPathNameSafe(Action.Avatar.Get()), Action.Avatar.IsValid() ? static_cast<int32>(Action.Avatar->GetLocalRole()) : -1,
			Action.Session, Action.bCompleted, bWasCancelled, Action.bTransferred, RemoteInstanceEnded);
		if (bWasCancelled && !RemoteInstanceEnded && ActorInfo && !ActorInfo->IsNetAuthority() &&
			Action.Stage == EActionStage::Recovering && !Action.bPredictedRecovery && Action.ASC.IsValid() && Action.Body.IsValid() &&
			!Action.Body->GetRecoveryApproval().bEnded)
		{
			FScopedPredictionWindow Prediction(Action.ASC.Get(), true);
			Action.ASC->ServerSetReplicatedTargetDataCancelled(
				Action.Spec, Action.ActivationKey, Action.ASC->ScopedPredictionKey);
		}
		const bool bWasPredictedRecovery = Action.bPredictedRecovery;
		Action.bPredictedRecovery = false;
		Action.Stage = EActionStage::Ending;
		const bool bStopMontage = bWasCancelled || !Action.bCompleted;
		RemoveActionBindings();
		if (bStopMontage)
		{
			StopActiveRecoveryMontage(/*bImmediate=*/false);
		}
		else
		{
			Action.ActiveRecoveryMontage.Reset();
		}
		const bool bAuthority = Action.Avatar.IsValid() && Action.Avatar->HasAuthority();
		UIMGRagdollComponent* Body = Action.Body.Get();
		if (!bAuthority && bWasPredictedRecovery && Body)
		{
			Body->DiscardRecoveryPrediction();
		}
		if (bAuthority && Body && Action.Session != 0)
		{
			Body->EndRecoverySession(Action.Session);
		}
		if (bAuthority && !Action.bTransferred && Action.Session != 0)
		{
			// Death GA cancels other abilities before StartDeath disables movement.
			if (IsDeathHandoff())
			{
				if (Body)
				{
					Body->HandOffRagdollBody(Action.Session);
				}
				if (UIMGCharacterMovementComponent* Movement = Action.Movement.Get();
					Movement && Movement->GetRagdollMovementSession() == Action.Session)
				{
					Movement->SetMovementMode(MOVE_None);
				}
			}
			if (Body && Body->GetRagdollSession() == Action.Session)
			{
				if (Body->GetRagdollPhase() == ERagdollPhase::Recovering)
				{
					Body->CompleteRecovery(Action.Session, bWasCancelled || !Action.bCompleted);
				}
				else if (Body->GetRagdollPhase() == ERagdollPhase::Simulating)
				{
					Body->AbortRagdoll(Action.Session, true);
				}
			}
			else if (UIMGCharacterMovementComponent* Movement = Action.Movement.Get();
				Movement && Movement->GetRagdollMovementSession() == Action.Session)
			{
				Movement->StopRagdollMovement(ERagdollEndReason::Unavailable, Action.Session);
			}
		}
#if IMG_RAGDOLL_DEBUG_ENABLED
		if (const AActor* Avatar = Action.Avatar.Get())
		{
			if (IMGRagdollDebug::IsObserving(Avatar))
			{
				IMGRagdollDebug::FScope Scope(Avatar, IMGRagdollDebug::EPhase::Lifecycle);
				IMGRagdollDebug::Event(Avatar, TEXT("AbilityEnded"),
					FString::Printf(TEXT("Cancelled=%d Completed=%d Transferred=%d Session=%u"),
						bWasCancelled ? 1 : 0, Action.bCompleted ? 1 : 0, Action.bTransferred ? 1 : 0, Action.Session),
					bWasCancelled, IMGRagdollDebug::EStage::Ability, Action.Spec.ToString(), Action.ActivationKey.Current);
			}
			IMGRagdollDebug::ClearAbilitySnapshot(Avatar);
		}
#endif
		Action.Reset();
	}
	Super::EndAbility(Handle, ActorInfo, ActivationInfo, bReplicateEndAbility, bWasCancelled);
}

void UIMGGameplayAbility_Ragdoll::OnPawnAvatarSet()
{
	if (IsActive())
	{
		AbortAction(TEXT("Avatar changed"));
	}
	Super::OnPawnAvatarSet();
}

void UIMGGameplayAbility_Ragdoll::OnRemoveAbility(const FGameplayAbilityActorInfo* ActorInfo, const FGameplayAbilitySpec& Spec)
{
	if (IsActive())
	{
		AbortAction(TEXT("Ability removed"));
	}
	Super::OnRemoveAbility(ActorInfo, Spec);
}
