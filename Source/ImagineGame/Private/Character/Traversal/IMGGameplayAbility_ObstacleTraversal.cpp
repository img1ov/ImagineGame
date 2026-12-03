#include "Character/Traversal/IMGGameplayAbility_ObstacleTraversal.h"

#include "AbilitySystem/IMGAbilitySystemComponent.h"
#include "AbilitySystemComponent.h"
#include "Abilities/Tasks/AbilityTask_PlayMontageAndWait.h"
#include "Animation/AnimInstance.h"
#include "Animation/AnimMontage.h"
#include "Character/IMGCharacter.h"
#include "Character/IMGCharacterMovementComponent.h"
#include "Character/IMGHealthComponent.h"
#include "Character/Traversal/IMGTraversalComponent.h"
#include "Character/Traversal/IMGTraversalDetector.h"
#include "Character/Traversal/IMGTraversalTargetData.h"
#include "Character/Traversal/Execution/IMGTraversalPlacement.h"
#include "Character/Traversal/Execution/IMGTraversalWarpWindows.h"
#include "Components/CapsuleComponent.h"
#include "Components/PrimitiveComponent.h"
#include "Components/SkeletalMeshComponent.h"
#include "Engine/World.h"
#include "MotionWarpingComponent.h"

#include "Character/Traversal/IMGTraversalDebug.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(IMGGameplayAbility_ObstacleTraversal)

namespace
{
bool CanUseTrackedSurface(const UPrimitiveComponent* Surface, const FIMGTraversalCandidate& Candidate,
    const FIMGTraversalDetectorSettings& Settings)
{
	return Candidate.FloorOnlyComponents.Contains(Surface)
	    ? FIMGTraversalDetector::CanUseFloor(Surface, Settings)
	    : FIMGTraversalDetector::CanUseSurface(Surface, Settings, Candidate.RequestSource);
}
} // namespace

UIMGGameplayAbility_ObstacleTraversal::UIMGGameplayAbility_ObstacleTraversal(const FObjectInitializer& ObjectInitializer)
    : Super(ObjectInitializer)
{
	InstancingPolicy = EGameplayAbilityInstancingPolicy::InstancedPerActor;
	NetExecutionPolicy = EGameplayAbilityNetExecutionPolicy::LocalPredicted;
	ActivationGroup = EIMGAbilityActivationGroup::Exclusive_Replaceable;
	bServerRespectsRemoteAbilityCancellation = false;
}

bool UIMGGameplayAbility_ObstacleTraversal::ShouldLogTraversalEvent(bool bWarning) const
{
	bool bObserve = false;
#if IMG_TRAVERSAL_DEBUG_ENABLED
	bObserve = IMGTraversalDebug::IsObserving(GetAvatarActorFromActorInfo());
#endif
	return bObserve || (bWarning ? UE_LOG_ACTIVE(LogIMGTraversal, Warning) : UE_LOG_ACTIVE(LogIMGTraversal, Verbose));
}

void UIMGGameplayAbility_ObstacleTraversal::WriteTraversalEvent(
    const TCHAR* Event, const FString& Detail, bool bWarning) const
{
	bool bObserve = false;
#if IMG_TRAVERSAL_DEBUG_ENABLED
	bObserve = IMGTraversalDebug::IsObserving(GetAvatarActorFromActorInfo());
#endif
	if (!bWarning && !UE_LOG_ACTIVE(LogIMGTraversal, Verbose) && !bObserve)
	{
		return;
	}
	const AActor* Avatar = CurrentActorInfo ? CurrentActorInfo->AvatarActor.Get() : nullptr;
#if IMG_TRAVERSAL_DEBUG_ENABLED
	if (bObserve)
	{
		IMGTraversalDebug::Event(Avatar, Event, Detail, bWarning, IMGTraversalDebug::EStage::Lifecycle,
		    CurrentSpecHandle.ToString(), CurrentActivationInfo.GetActivationPredictionKey().Current);
	}
#endif
	if (!(bWarning ? UE_LOG_ACTIVE(LogIMGTraversal, Warning) : UE_LOG_ACTIVE(LogIMGTraversal, Verbose)))
	{
		return;
	}
	const AIMGCharacter* Character = Cast<AIMGCharacter>(Avatar);
	const UIMGCharacterMovementComponent* Movement = Character ? Character->GetIMGMovementComponent() : nullptr;
	const FString Context = FString::Printf(
	    TEXT("[Traversal] %s Ability=%s Avatar=%s Role=%d NetMode=%d Local=%d Auth=%d Spec=%s PredKey=%d ActivationMode=%d Started=%d Sent=%d Loc=%s Velocity=%s MoveMode=%u/%u | %s"),
	    Event, *GetNameSafe(this), *GetNameSafe(Avatar), Avatar ? static_cast<int32>(Avatar->GetLocalRole()) : -1,
	    Avatar ? static_cast<int32>(Avatar->GetNetMode()) : -1,
	    CurrentActorInfo ? CurrentActorInfo->IsLocallyControlled() : false,
	    CurrentActorInfo ? CurrentActorInfo->IsNetAuthority() : false, *CurrentSpecHandle.ToString(),
	    CurrentActivationInfo.GetActivationPredictionKey().Current, static_cast<int32>(CurrentActivationInfo.ActivationMode),
	    bTraversalStarted, bTargetDataSent, Avatar ? *Avatar->GetActorLocation().ToCompactString() : TEXT("None"),
	    Avatar ? *Avatar->GetVelocity().ToCompactString() : TEXT("None"),
	    Movement ? static_cast<uint8>(Movement->MovementMode) : static_cast<uint8>(MOVE_None),
	    Movement ? Movement->CustomMovementMode : 0, *Detail);
	if (bWarning)
	{
		UE_LOG(LogIMGTraversal, Warning, TEXT("%s"), *Context);
	}
	else
	{
		UE_LOG(LogIMGTraversal, Verbose, TEXT("%s"), *Context);
	}
}

bool UIMGGameplayAbility_ObstacleTraversal::ConsumePreflightCache(const AIMGCharacter& Character,
    EIMGTraversalRequestSource Source, const FVector& SearchDirection, const FVector& Intent,
    FIMGTraversalCandidate& OutCandidate) const
{
	const FPreflightCache& Cache = PreflightCache;
	if (Cache.Frame != GFrameCounter || Cache.Avatar.Get() != &Character || Cache.Source != Source ||
	    !Cache.Direction.Equals(SearchDirection) || !Cache.Intent.Equals(Intent) ||
	    !Cache.Location.Equals(Character.GetActorLocation()) || !Cache.Rotation.Equals(Character.GetActorQuat()))
	{
		PreflightCache.Reset();
		return false;
	}
	OutCandidate = MoveTemp(PreflightCache.Candidate);
	PreflightCache.Reset();
	return true;
}

bool UIMGGameplayAbility_ObstacleTraversal::CanActivateAbility(const FGameplayAbilitySpecHandle Handle,
    const FGameplayAbilityActorInfo* ActorInfo, const FGameplayTagContainer* SourceTags,
    const FGameplayTagContainer* TargetTags, FGameplayTagContainer* OptionalRelevantTags) const
{
#if IMG_TRAVERSAL_DEBUG_ENABLED
	IMGTraversalDebug::FScope DebugScope(
	    ActorInfo ? ActorInfo->AvatarActor.Get() : nullptr, IMGTraversalDebug::EPhase::Preflight);
#endif
	if (bProcessingTraversalRequest || !ActorInfo || !ActorInfo->AvatarActor.IsValid())
	{
		return false;
	}
	AIMGCharacter* Character = Cast<AIMGCharacter>(ActorInfo->AvatarActor.Get());
	if (!Character)
	{
		return false;
	}
	const UWorld* World = Character->GetWorld();
	if (ActorInfo->IsLocallyControlled())
	{
		if (!World)
		{
			return false;
		}
		const double Now = World->GetTimeSeconds();
		if (Now < NextPreflightScanTime)
		{
			return false;
		}
		if (NetworkRequestAvatar == Character &&
		    (PendingAuthorityPredictionKey != 0 || Now < NextLocalRetryTime))
		{
#if IMG_TRAVERSAL_DEBUG_ENABLED
			if (IMGTraversalDebug::IsObserving(Character))
			{
				IMGTraversalDebug::Event(Character, TEXT("PreflightGate"),
				    FString::Printf(TEXT("Waiting: PendingPredKey=%d RetryAt=%.3f"),
				        PendingAuthorityPredictionKey, NextLocalRetryTime),
				    false, IMGTraversalDebug::EStage::Validate);
			}
#endif
			return false;
		}
	}
	if (!Super::CanActivateAbility(Handle, ActorInfo, SourceTags, TargetTags, OptionalRelevantTags))
	{
#if IMG_TRAVERSAL_DEBUG_ENABLED
		IMGTraversalDebug::Event(Character, TEXT("PreflightGate"), TEXT("Native GAS admission rejected"), false,
		    IMGTraversalDebug::EStage::Validate);
#endif
		return false;
	}
	const UIMGTraversalComponent* Component = UIMGTraversalComponent::Get(Character);
	const UIMGHealthComponent* Health = UIMGHealthComponent::FindHealthComponent(Character);
	const UIMGCharacterMovementComponent* Movement = Character->GetIMGMovementComponent();
	if (!Component || !Component->IsTraversalReady() || Component->IsTraversalActive() ||
	    Character->GetStance() != EIMGStance::Stand || !Movement ||
	    !(Movement->IsMovingOnGround() || Movement->IsFalling()) || (Health && Health->IsDeadOrDying()))
	{
#if IMG_TRAVERSAL_DEBUG_ENABLED
		IMGTraversalDebug::Event(Character, TEXT("PreflightGate"),
		    TEXT("Traversal/warping/movement unavailable, already active, stance disallowed or dying"), false,
		    IMGTraversalDebug::EStage::Validate);
#endif
		return false;
	}
	if (ActorInfo->IsLocallyControlled())
	{
		// Reject empty attempts before GAS sends its activation RPC; animation selection remains in ActivateAbility.
		FIMGTraversalCandidate Candidate;
		EIMGTraversalFailure Failure = EIMGTraversalFailure::None;
		const bool bAI = ActorInfo->IsNetAuthority() && Character->GetController() && !Character->IsPlayerControlled();
		const EIMGTraversalRequestSource Source = bAI ? EIMGTraversalRequestSource::AI : RequestSource;
		const FVector Intent = Component->GetMovementIntent(Source);
		const FVector SearchDirection = Source == EIMGTraversalRequestSource::AI ? Intent : FVector::ZeroVector;
		if (!Component->Detect(Candidate, Failure, SearchDirection, Source) ||
		    !Component->CanInitiate(Candidate, Intent))
		{
			PreflightCache.Reset();
			if (World && FMath::IsFinite(PreflightScanInterval) && PreflightScanInterval > 0.f)
			{
				NextPreflightScanTime = World->GetTimeSeconds() + PreflightScanInterval;
			}
			return false;
		}
		PreflightCache.Frame = GFrameCounter;
		PreflightCache.Avatar = Character;
		PreflightCache.Location = Character->GetActorLocation();
		PreflightCache.Rotation = Character->GetActorQuat();
		PreflightCache.Direction = SearchDirection;
		PreflightCache.Intent = Intent;
		PreflightCache.Source = Source;
		PreflightCache.Candidate = MoveTemp(Candidate);
	}
	return true;
}

void UIMGGameplayAbility_ObstacleTraversal::ActivateAbility(const FGameplayAbilitySpecHandle Handle,
    const FGameplayAbilityActorInfo* ActorInfo, const FGameplayAbilityActivationInfo ActivationInfo,
    const FGameplayEventData* TriggerEventData)
{
#if IMG_TRAVERSAL_DEBUG_ENABLED
	IMGTraversalDebug::FScope DebugScope(
	    ActorInfo ? ActorInfo->AvatarActor.Get() : nullptr, IMGTraversalDebug::EPhase::Activation);
#endif
	TGuardValue<bool> ProcessingRequest(bProcessingTraversalRequest, true);
	NextPreflightScanTime = 0.0;
	ActiveExecutionId = 0;
	bLocalRequest = false;
	bTraversalStarted = false;
	bMontageCompleted = false;
	bTargetDataSent = false;
	bTargetDataCancellationSent = false;
	TrackedObstacles.Reset();
	LocalCandidate = FIMGTraversalCandidate();
	ClearNetworkTracking();
	NetworkRequestAvatar = ActorInfo ? ActorInfo->AvatarActor.Get() : nullptr;
	if (ActorInfo && ActorInfo->IsLocallyControlled() && !ActorInfo->IsNetAuthority())
	{
		if (UIMGAbilitySystemComponent* IMGASC = Cast<UIMGAbilitySystemComponent>(ActorInfo->AbilitySystemComponent.Get()))
		{
			NetworkASC = IMGASC;
			PendingAuthoritySpec = Handle;
			PendingAuthorityPredictionKey = ActivationInfo.GetActivationPredictionKey().Current;
			NetworkTerminationHandle = IMGASC->AbilityNetworkTermination.AddUObject(this, &ThisClass::OnNetworkTermination);
		}
	}
	Super::ActivateAbility(Handle, ActorInfo, ActivationInfo, TriggerEventData);
	LogTraversalEvent(TEXT("Activate"), [&]() { return TEXT("LocalPredicted obstacle traversal activation"); });
	if (!IsActive() || bIsAbilityEnding)
	{
		LogTraversalEvent(TEXT("ActivationAborted"), [&]() { return TEXT("Ability ended during base activation"); });
		CancelPendingTargetData();
		return;
	}
	UAbilitySystemComponent* ASC = ActorInfo ? ActorInfo->AbilitySystemComponent.Get() : nullptr;
	UIMGTraversalComponent* Component = UIMGTraversalComponent::Get(GetAvatarActorFromActorInfo());
	if (!ASC || !Component || !Component->IsTraversalReady())
	{
		LogTraversalEvent(TEXT("ActivationAborted"), [&]() { return TEXT("ASC or traversal infrastructure is unavailable"); }, true);
		CancelPendingTargetData();
		return;
	}
	ActiveComponent = Component;
	TraversalUnavailableHandle = Component->OnTraversalUnavailable.AddUObject(this, &ThisClass::OnTraversalUnavailable);
	if (ActorInfo->IsNetAuthority())
	{
		TargetDataDelegateHandle =
		    ASC->AbilityTargetDataSetDelegate(Handle, ActivationInfo.GetActivationPredictionKey())
		        .AddUObject(this, &ThisClass::OnTargetDataReady);
		TargetDataCancelledDelegateHandle =
		    ASC->AbilityTargetDataCancelledDelegate(Handle, ActivationInfo.GetActivationPredictionKey())
		        .AddUObject(this, &ThisClass::OnTargetDataCancelled);
		ASC->CallReplicatedTargetDataDelegatesIfSet(Handle, ActivationInfo.GetActivationPredictionKey());
		if (!IsActive() || bIsAbilityEnding || bTraversalStarted)
		{
			return;
		}
	}
	AIMGCharacter* Character = GetIMGCharacterFromActorInfo();
	const bool bServerControlledAI =
	    ActorInfo->IsNetAuthority() && Character && Character->GetController() && !Character->IsPlayerControlled();
	const bool bShouldBuildLocalRequest = ActorInfo->IsLocallyControlled() || bServerControlledAI;
	if (!bShouldBuildLocalRequest)
	{
		LogTraversalEvent(TEXT("AwaitTargetData"), [&]() { return TEXT("Authority is waiting for the remote selection"); });
		GetWorld()->GetTimerManager().SetTimer(TargetCheckTimer, this, &ThisClass::OnTargetDataTimedOut,
		    FMath::IsFinite(TargetDataTimeout) ? FMath::Max(TargetDataTimeout, 0.1f) : 2.f, false);
		return;
	}
	if (!Character)
	{
		CancelPendingTargetData();
		return;
	}
	bLocalRequest = true;
	EIMGTraversalFailure Failure = EIMGTraversalFailure::None;
	const EIMGTraversalRequestSource Source = bServerControlledAI ? EIMGTraversalRequestSource::AI : RequestSource;
	const FVector Intent = Component->GetMovementIntent(Source);
	const FVector SearchDirection = Source == EIMGTraversalRequestSource::AI ? Intent : FVector::ZeroVector;
	// CanActivateAbility already ran this exact query this frame; reuse it instead of repeating the sweeps.
	if (!ConsumePreflightCache(*Character, Source, SearchDirection, Intent, LocalCandidate))
	{
		if (!Component->Detect(LocalCandidate, Failure, SearchDirection, Source))
		{
			LogTraversalEvent(TEXT("LocalDetectionRejected"), [&]() { return UEnum::GetValueAsString(Failure); });
			CancelPendingTargetData();
			return;
		}
	}
	if (!Component->CanInitiate(LocalCandidate, Intent))
	{
		LogTraversalEvent(TEXT("LocalInitiationRejected"), [&]() { return FString::Printf(TEXT("Source=%d DistanceXY=%.2f"),
		    static_cast<int32>(Source), LocalCandidate.PlanarDistanceToLedge); });
		CancelPendingTargetData();
		return;
	}
	PreSelectTraversalAnimation(LocalCandidate);
	auto IsRequestContextValid = [this, ASC, Component, Character]()
	{
		return IsActive() && !bIsAbilityEnding && CurrentActorInfo && IsValid(ASC) &&
		    CurrentActorInfo->AbilitySystemComponent.Get() == ASC && ASC->GetAvatarActor() == Character &&
		    GetAvatarActorFromActorInfo() == Character && IsValid(Character) && IsValid(Component) &&
		    Component->GetOwner() == Character;
	};
	if (!IsRequestContextValid())
	{
		LogTraversalEvent(TEXT("PreSelectionAborted"), [&]() { return TEXT("Ability ended during PreSelectTraversalAnimation"); });
		CancelPendingTargetData();
		return;
	}
	const FIMGTraversalAnimationSelection Selection = SelectTraversalAnimation(LocalCandidate);
	if (!IsRequestContextValid() || !IsSelectionValid(*Character, *Component, Selection, LocalCandidate, Intent, false))
	{
		LogTraversalEvent(TEXT("LocalSelectionRejected"), [&]() { return FString::Printf(
		    TEXT("Action=%d Montage=%s Start=%.3f Rate=%.3f"), static_cast<int32>(Selection.Action),
		    *GetNameSafe(Selection.Montage.Get()), Selection.StartTime, Selection.PlayRate); });
		CancelPendingTargetData();
		return;
	}
	auto* Request = new FIMGTraversalTargetData();
	Request->Direction = LocalCandidate.ApproachDirection;
	Request->MovementIntent = Intent;
	Request->Source = LocalCandidate.RequestSource;
	Request->Action = Selection.Action;
	Request->Montage = Selection.Montage;
	Request->StartTime = Selection.StartTime;
	Request->PlayRate = Selection.PlayRate;
	Request->bHasHintFrontLedge = LocalCandidate.bHasFrontLedge;
	Request->HintFrontLedge = LocalCandidate.bHasFrontLedge ? LocalCandidate.FrontLedge.GetLocation() : FVector::ZeroVector;
	if (UE_LOG_ACTIVE(LogIMGTraversal, Verbose))
	{
		LogTraversalEvent(TEXT("LocalRequestPrepared"), [&]() { return FString::Printf(
		    TEXT("Source=%d Action=%d Montage=%s Start=%.3f Rate=%.3f Front=%s Direction=%s Intent=%s"),
		    static_cast<int32>(Source), static_cast<int32>(Selection.Action), *GetNameSafe(Selection.Montage.Get()),
		    Selection.StartTime, Selection.PlayRate, *LocalCandidate.FrontLedge.GetLocation().ToCompactString(),
		    *LocalCandidate.ApproachDirection.ToCompactString(), *Intent.ToCompactString()); });
	}
	FGameplayAbilityTargetDataHandle Data;
	Data.Add(Request);
	OnTargetDataReady(Data, FGameplayTag());
}

void UIMGGameplayAbility_ObstacleTraversal::SendPendingTargetDataCancellation()
{
	if (!bTargetDataSent && !bTargetDataCancellationSent && CurrentActorInfo &&
	    CurrentActorInfo->IsLocallyControlled() && !CurrentActorInfo->IsNetAuthority())
	{
		if (UAbilitySystemComponent* ASC = CurrentActorInfo->AbilitySystemComponent.Get())
		{
			FScopedPredictionWindow PredictionWindow(ASC, true);
			ASC->ServerSetReplicatedTargetDataCancelled(
			    CurrentSpecHandle, CurrentActivationInfo.GetActivationPredictionKey(), ASC->ScopedPredictionKey);
			bTargetDataCancellationSent = true;
			LogTraversalEvent(TEXT("TargetDataCancellationSent"), [&]() { return TEXT("Predicted attempt ended before request submission"); });
		}
	}
}

void UIMGGameplayAbility_ObstacleTraversal::CancelPendingTargetData()
{
	SendPendingTargetDataCancellation();
	if (IsActive())
	{
		EndAbility(CurrentSpecHandle, CurrentActorInfo, CurrentActivationInfo, true, true);
	}
}

void UIMGGameplayAbility_ObstacleTraversal::OnTargetDataCancelled()
{
#if IMG_TRAVERSAL_DEBUG_ENABLED
	IMGTraversalDebug::FScope DebugScope(GetAvatarActorFromActorInfo(), IMGTraversalDebug::EPhase::Lifecycle);
#endif
	if (!CurrentActorInfo || !CurrentActorInfo->AbilitySystemComponent.IsValid())
	{
		LogTraversalEvent(TEXT("TargetDataCancellationIgnored"), [&]() { return TEXT("ActorInfo or ASC is unavailable"); });
		return;
	}
	UAbilitySystemComponent* ASC = CurrentActorInfo->AbilitySystemComponent.Get();
	ASC->ConsumeClientReplicatedTargetData(CurrentSpecHandle, CurrentActivationInfo.GetActivationPredictionKey());
	LogTraversalEvent(TEXT("TargetDataCancellationReceived"), [&]() { return bTraversalStarted ? TEXT("Active authority traversal retained") : TEXT("Release authority waiting for target data"); });
	// Only release the server instance while it is waiting; active traversal remains authority-owned.
	if (IsActive() && !bTraversalStarted)
	{
		EndAbility(CurrentSpecHandle, CurrentActorInfo, CurrentActivationInfo, true, true);
	}
}

void UIMGGameplayAbility_ObstacleTraversal::OnTargetDataReady(
    const FGameplayAbilityTargetDataHandle& Data, FGameplayTag ApplicationTag)
{
#if IMG_TRAVERSAL_DEBUG_ENABLED
	IMGTraversalDebug::FScope DebugScope(GetAvatarActorFromActorInfo(), IMGTraversalDebug::EPhase::ServerValidation);
#endif
	if (!IsActive() || bIsAbilityEnding || bTraversalStarted || !CurrentActorInfo ||
	    !CurrentActorInfo->AbilitySystemComponent.IsValid())
	{
		LogTraversalEvent(TEXT("TargetDataIgnored"), [&]() { return TEXT("Ability inactive/ending/already started, or ActorInfo/ASC unavailable"); });
		return;
	}
	TGuardValue<bool> ProcessingRequest(bProcessingTraversalRequest, true);
	UAbilitySystemComponent* ASC = CurrentActorInfo->AbilitySystemComponent.Get();
	FScopedPredictionWindow PredictionWindow(ASC);
	// Keep the request alive if a synchronous callback consumes GAS's replicated-data cache.
	const FGameplayAbilityTargetDataHandle RequestData = Data;
	const FIMGTraversalTargetData* Request =
	    RequestData.Num() == 1 && RequestData.Get(0) && RequestData.Get(0)->GetScriptStruct() == FIMGTraversalTargetData::StaticStruct()
	    ? static_cast<const FIMGTraversalTargetData*>(RequestData.Get(0))
	    : nullptr;
	if (!Request)
	{
		LogTraversalEvent(TEXT("TargetDataRejected"), [&]() { return TEXT("Expected one traversal request"); }, true);
		CancelPendingTargetData();
		return;
	}
	FIMGTraversalCandidate Candidate;
	FIMGTraversalAnimationSelection Selection;
	const bool bRemoteRequest = CurrentActorInfo->IsNetAuthority() && !bLocalRequest;
	if (!ResolveTraversalRequest(*Request, bRemoteRequest, Candidate, Selection) ||
	    !StartTraversalExecution(Candidate, Selection, Request->MovementIntent, bRemoteRequest))
	{
		CancelPendingTargetData();
		return;
	}
	if (CurrentActorInfo->IsLocallyControlled() && !CurrentActorInfo->IsNetAuthority())
	{
		bTargetDataSent = true;
		ASC->CallServerSetReplicatedTargetData(CurrentSpecHandle, CurrentActivationInfo.GetActivationPredictionKey(),
		    RequestData, ApplicationTag, ASC->ScopedPredictionKey);
		LogTraversalEvent(TEXT("TargetDataSent"), [&]() { return TEXT("Predicted montage started; authority must revalidate the request"); });
	}
	ASC->ConsumeClientReplicatedTargetData(CurrentSpecHandle, CurrentActivationInfo.GetActivationPredictionKey());
}

bool UIMGGameplayAbility_ObstacleTraversal::ResolveTraversalRequest(const FIMGTraversalTargetData& Request,
    bool bRemoteRequest, FIMGTraversalCandidate& OutCandidate, FIMGTraversalAnimationSelection& OutSelection) const
{
#if IMG_TRAVERSAL_DEBUG_ENABLED
	IMGTraversalDebug::FScope DebugScope(GetAvatarActorFromActorInfo(), IMGTraversalDebug::EPhase::ServerValidation);
#endif
	const UIMGTraversalComponent* Component = UIMGTraversalComponent::Get(GetAvatarActorFromActorInfo());
	const AIMGCharacter* Character = GetIMGCharacterFromActorInfo();
	if (!Component || !Character)
	{
		LogTraversalEvent(TEXT("TargetDataRejected"), [&]() { return TEXT("Missing traversal character/component"); }, true);
		return false;
	}
	LogTraversalEvent(TEXT("TargetDataReady"), [&]() { return FString::Printf(
	    TEXT("Remote=%d Source=%d Action=%d Montage=%s Start=%.3f Rate=%.3f Direction=%s Intent=%s"), bRemoteRequest,
	    static_cast<int32>(Request.Source), static_cast<int32>(Request.Action), *GetNameSafe(Request.Montage.Get()),
	    Request.StartTime, Request.PlayRate, *Request.Direction.ToCompactString(), *Request.MovementIntent.ToCompactString()); });
	if (bRemoteRequest)
	{
		EIMGTraversalFailure Failure = EIMGTraversalFailure::None;
		if (Request.Source != RequestSource)
		{
			LogTraversalEvent(TEXT("ServerRequestRejected"), [&]() { return FString::Printf(TEXT("Source=%d ExpectedSource=%d"),
			    static_cast<int32>(Request.Source), static_cast<int32>(RequestSource)); }, true);
			return false;
		}
		if (Request.Direction.ContainsNaN() || Request.MovementIntent.ContainsNaN() ||
		    !Request.Direction.IsNormalized() || !FMath::IsNearlyZero(Request.Direction.Z, KINDA_SMALL_NUMBER) ||
		    (!Request.MovementIntent.IsZero() &&
		        (!Request.MovementIntent.IsNormalized() || !FMath::IsNearlyZero(Request.MovementIntent.Z, KINDA_SMALL_NUMBER))))
		{
			LogTraversalEvent(TEXT("ServerRequestRejected"), [&]() { return TEXT("Invalid planar request direction or movement intent"); }, true);
			return false;
		}
		if (!Component->DetectForRemoteRequest(OutCandidate, Failure, Request.Direction.GetSafeNormal2D(), RequestSource,
		        Request.bHasHintFrontLedge ? &Request.HintFrontLedge : nullptr))
		{
			LogTraversalEvent(TEXT("ServerDetectionRejected"), [&]() { return FString::Printf(TEXT("%s Direction=%s Intent=%s"),
			    *UEnum::GetValueAsString(Failure), *Request.Direction.ToCompactString(), *Request.MovementIntent.ToCompactString()); }, true);
			return false;
		}
	}
	else
	{
		OutCandidate = LocalCandidate;
	}
	OutSelection.Action = Request.Action;
	OutSelection.Montage = Request.Montage;
	OutSelection.StartTime = Request.StartTime;
	OutSelection.PlayRate = Request.PlayRate;
	if (!IsSelectionValid(*Character, *Component, OutSelection, OutCandidate, Request.MovementIntent, bRemoteRequest))
	{
		return false;
	}
	return true;
}

bool UIMGGameplayAbility_ObstacleTraversal::StartTraversalExecution(FIMGTraversalCandidate& Candidate,
    const FIMGTraversalAnimationSelection& Selection, const FVector& MovementIntent, bool bRemoteRequest)
{
#if IMG_TRAVERSAL_DEBUG_ENABLED
	IMGTraversalDebug::FScope DebugScope(GetAvatarActorFromActorInfo(), IMGTraversalDebug::EPhase::Execution);
#endif
	UIMGTraversalComponent* Component = UIMGTraversalComponent::Get(GetAvatarActorFromActorInfo());
	AIMGCharacter* Character = GetIMGCharacterFromActorInfo();
	UAbilitySystemComponent* ASC = CurrentActorInfo ? CurrentActorInfo->AbilitySystemComponent.Get() : nullptr;
	if (!Component || ActiveComponent.Get() != Component || !Character || !ASC)
	{
		return false;
	}
	TArray<FIMGTraversalWarpTarget> WarpTargets;
	float GroundHandoffTime = -1.f;
	if (!PrepareWarpTargets(*Character, *Component, Candidate, Selection, WarpTargets, GroundHandoffTime))
	{
		return false;
	}
	const FTransform PreparedActorTransform = Character->GetActorTransform();
	const UCapsuleComponent* PreparedCapsule = Character->GetCapsuleComponent();
	const float PreparedHalfHeight = PreparedCapsule ? PreparedCapsule->GetScaledCapsuleHalfHeight() : 0.f;
	const float PreparedRadius = PreparedCapsule ? PreparedCapsule->GetScaledCapsuleRadius() : 0.f;
	const USkeletalMeshComponent* PreparedMesh = Character->GetMesh();
	const FTransform PreparedMeshTransform = PreparedMesh ? PreparedMesh->GetRelativeTransform() : FTransform::Identity;
	const USkeletalMesh* PreparedMeshAsset = PreparedMesh ? PreparedMesh->GetSkeletalMeshAsset() : nullptr;
	const UAnimInstance* PreparedAnimInstance = PreparedMesh ? PreparedMesh->GetAnimInstance() : nullptr;
	const FVector PreparedBaseTranslation = Character->GetBaseTranslationOffset();
	const FQuat PreparedBaseRotation = Character->GetBaseRotationOffset();
	TrackActiveTargets(Candidate, WarpTargets);
	if (!CommitAbility(CurrentSpecHandle, CurrentActorInfo, CurrentActivationInfo))
	{
		LogTraversalEvent(TEXT("CommitRejected"), [&]() { return TEXT("CommitAbility failed after geometry and animation validation"); }, true);
		return false;
	}
	if (!IsActive() || bIsAbilityEnding || !CurrentActorInfo || CurrentActorInfo->AbilitySystemComponent.Get() != ASC ||
	    !IsValid(ASC) || ASC->GetAvatarActor() != Character || GetAvatarActorFromActorInfo() != Character ||
	    !IsValid(Component) || !IsSelectionValid(*Character, *Component, Selection, Candidate, MovementIntent, bRemoteRequest))
	{
		LogTraversalEvent(TEXT("PostCommitRejected"), [&]() { return TEXT("Ability, avatar, component or selection changed during commit"); }, true);
		return false;
	}
	const UCapsuleComponent* CapsuleAfterCommit = Character->GetCapsuleComponent();
	const USkeletalMeshComponent* MeshAfterCommit = Character->GetMesh();
	if (!Character->GetActorTransform().Equals(PreparedActorTransform) || CapsuleAfterCommit != PreparedCapsule ||
	    !IsValid(CapsuleAfterCommit) || CapsuleAfterCommit->GetScaledCapsuleHalfHeight() != PreparedHalfHeight ||
	    CapsuleAfterCommit->GetScaledCapsuleRadius() != PreparedRadius || MeshAfterCommit != PreparedMesh ||
	    (MeshAfterCommit && (!IsValid(MeshAfterCommit) ||
	        !MeshAfterCommit->GetRelativeTransform().Equals(PreparedMeshTransform) ||
	        MeshAfterCommit->GetSkeletalMeshAsset() != PreparedMeshAsset ||
	        MeshAfterCommit->GetAnimInstance() != PreparedAnimInstance)) ||
	    !Character->GetBaseTranslationOffset().Equals(PreparedBaseTranslation) ||
	    !Character->GetBaseRotationOffset().Equals(PreparedBaseRotation))
	{
		LogTraversalEvent(TEXT("PostCommitPlacementChanged"), [&]() { return TEXT("Commit changed the placement entry pose or capsule/mesh"); }, true);
		return false;
	}
	for (const FTrackedObstacle& Tracked : TrackedObstacles)
	{
		const UPrimitiveComponent* Surface = Tracked.Component.Get();
		if (!CanUseTrackedSurface(Surface, Candidate, Component->GetDetectorSettings()))
		{
			LogTraversalEvent(TEXT("PostCommitSurfaceRejected"), [&]() { return GetNameSafe(Surface); }, true);
			return false;
		}
		if (!Surface->GetComponentTransform().Equals(Tracked.PreviousTransform))
		{
			LogTraversalEvent(TEXT("PostCommitPlacementChanged"), [&]() { return TEXT("Commit moved a placement surface"); }, true);
			return false;
		}
	}
	GroundHandoffFailedHandle = Component->OnGroundHandoffFailed.AddUObject(this, &ThisClass::OnGroundHandoffFailed);
	GroundHandoffSucceededHandle = Component->OnGroundHandoffSucceeded.AddUObject(this, &ThisClass::OnGroundHandoffSucceeded);
	GroundExitLeftGroundHandle = Component->OnGroundExitLeftGround.AddUObject(this, &ThisClass::OnGroundExitLeftGround);
	LocalCandidate = Candidate;
	bTraversalStarted = true;
	RegisterCorrectionFilter();
	if (!Component->BeginTraversal(Candidate, Selection, WarpTargets, CurrentSpecHandle,
	        CurrentActivationInfo.GetActivationPredictionKey().Current, ActiveExecutionId, GroundHandoffTime) ||
	    !IsTraversalExecutionValid() || CurrentActorInfo->AbilitySystemComponent.Get() != ASC)
	{
		LogTraversalEvent(TEXT("TraversalStartAborted"), [&]() { return TEXT("Ability/component invalidated or Flying was not retained"); }, true);
		return false;
	}
	TrackedTargetsRevision = Component->GetTraversalTargetsRevision();
	GetWorld()->GetTimerManager().SetTimer(TargetCheckTimer, this, &ThisClass::CheckActiveTarget,
	    FMath::Max(Component->GetTargetValidationInterval(), 0.01f), true);
	UAbilityTask_PlayMontageAndWait* MontageTask = UAbilityTask_PlayMontageAndWait::CreatePlayMontageAndWaitProxy(
	    this, NAME_None, Selection.Montage, Selection.PlayRate, NAME_None, true, 1.f, Selection.StartTime, true);
	MontageTask->OnCompleted.AddDynamic(this, &ThisClass::OnMontageCompleted);
	MontageTask->OnInterrupted.AddDynamic(this, &ThisClass::OnMontageInterrupted);
	MontageTask->OnCancelled.AddDynamic(this, &ThisClass::OnMontageCancelled);
	MontageTask->ReadyForActivation();
	if (!IsTraversalExecutionValid() || CurrentActorInfo->AbilitySystemComponent.Get() != ASC)
	{
		LogTraversalEvent(TEXT("MontageStartAborted"), [&]() { return TEXT("Montage task ended synchronously or traversal was invalidated"); });
		return false;
	}
	if (CurrentActorInfo->IsNetAuthority())
	{
		uint8 MontagePlayInstanceId = 0;
		UIMGAbilitySystemComponent* IMGASC = Cast<UIMGAbilitySystemComponent>(ASC);
		if (!IMGASC || !IMGASC->GetActiveReplicatedMontagePlayInstanceId(Selection.Montage, MontagePlayInstanceId) ||
		    !Component->PublishTraversalState(ActiveExecutionId, MontagePlayInstanceId))
		{
			LogTraversalEvent(TEXT("SnapshotPublishFailed"), [&]() { return TEXT("No active replicated montage instance or snapshot publication failed"); }, true);
			return false;
		}
	}
	LogTraversalEvent(TEXT("TraversalStarted"), [&]() { return FString::Printf(TEXT("Action=%d Montage=%s Start=%.3f Rate=%.3f Targets=%d"),
	    static_cast<int32>(Selection.Action), *GetNameSafe(Selection.Montage.Get()), Selection.StartTime, Selection.PlayRate,
	    WarpTargets.Num()); });
#if IMG_TRAVERSAL_DEBUG_ENABLED
	IMGTraversalDebug::ExecutionStarted(Character, Candidate, Selection);
#endif
	OnTraversalStarted(Candidate, Selection.Action);
	if (!IsTraversalExecutionValid() || CurrentActorInfo->AbilitySystemComponent.Get() != ASC)
	{
		LogTraversalEvent(TEXT("StartedHookAborted"), [&]() { return TEXT("Traversal invalidated during OnTraversalStarted"); });
		return false;
	}
	return true;
}

bool UIMGGameplayAbility_ObstacleTraversal::IsTraversalExecutionValid() const
{
	const UIMGTraversalComponent* Component = ActiveComponent.Get();
	const AIMGCharacter* Character = GetIMGCharacterFromActorInfo();
	const UAbilitySystemComponent* ASC = CurrentActorInfo ? CurrentActorInfo->AbilitySystemComponent.Get() : nullptr;
	const UIMGCharacterMovementComponent* Movement = Character ? Character->GetIMGMovementComponent() : nullptr;
	const UIMGHealthComponent* Health = UIMGHealthComponent::FindHealthComponent(Character);
	return IsActive() && !bIsAbilityEnding && bTraversalStarted && Component && Component->IsTraversalReady() &&
	    Component->OwnsExecution(ActiveExecutionId) && IsValid(Character) && !Character->IsActorBeingDestroyed() &&
	    Component->GetOwner() == Character && IsValid(ASC) && ASC->GetAvatarActor() == Character &&
	    Movement && Component->IsMovementExecutionValid() &&
	    (!Health || !Health->IsDeadOrDying());
}

void UIMGGameplayAbility_ObstacleTraversal::TrackActiveTargets(
    const FIMGTraversalCandidate& Candidate, const TArray<FIMGTraversalWarpTarget>& WarpTargets)
{
	TrackedObstacles.Reset();
	auto Track = [this](UPrimitiveComponent* SurfaceComponent)
	{
		if (!TrackedObstacles.ContainsByPredicate(
		        [SurfaceComponent](const FTrackedObstacle& Entry) { return Entry.Component == SurfaceComponent; }))
		{
			TrackedObstacles.Add(
			    {SurfaceComponent, IsValid(SurfaceComponent) ? SurfaceComponent->GetComponentTransform() : FTransform::Identity});
		}
	};
	for (UPrimitiveComponent* ObstacleComponent : Candidate.ObstacleComponents)
	{
		Track(ObstacleComponent);
	}
	if (TrackedObstacles.IsEmpty() && IsValid(Candidate.HitComponent))
	{
		Track(Candidate.HitComponent);
	}
	for (const FIMGTraversalWarpTarget& Target : WarpTargets)
	{
		Track(Target.Component.Get());
	}
	PreviousTargetCheckTime = GetWorld()->GetTimeSeconds();
}

void UIMGGameplayAbility_ObstacleTraversal::RegisterCorrectionFilter()
{
	ClearCorrectionFilter();
	if (CurrentActorInfo && CurrentActorInfo->IsLocallyControlled() && !CurrentActorInfo->IsNetAuthority())
	{
		if (AIMGCharacter* Character = GetIMGCharacterFromActorInfo())
		{
			if (UIMGCharacterMovementComponent* Movement = Character->GetIMGMovementComponent())
			{
				if (const FNetworkPredictionData_Client_Character* ClientData = Movement->GetPredictionData_Client_Character())
				{
					for (const FSavedMovePtr& Move : ClientData->SavedMoves)
					{
						PreTraversalMoveTimeStamps.Add(Move->TimeStamp);
					}
				}
				FilteredMovement = Movement;
				CorrectionFilterStartTime = GetWorld()->GetTimeSeconds();
				CorrectionFilterHandle = Movement->ClientCorrectionFilter.AddUObject(this, &ThisClass::FilterClientCorrection);
			}
		}
	}
}

bool UIMGGameplayAbility_ObstacleTraversal::IsSelectionValid(const AIMGCharacter& Character,
    const UIMGTraversalComponent& Traversal, const FIMGTraversalAnimationSelection& Selection,
    const FIMGTraversalCandidate& Candidate, const FVector& MovementIntent, bool bRemoteRequest) const
{
	const UIMGCharacterMovementComponent* Movement = Character.GetIMGMovementComponent();
	const UIMGHealthComponent* Health = UIMGHealthComponent::FindHealthComponent(&Character);
	auto Reject = [this, bRemoteRequest, &Selection](const FString& Reason)
	{
		LogTraversalEvent(TEXT("SelectionRejected"), [&]() { return FString::Printf(
		    TEXT("Remote=%d Action=%d Montage=%s Start=%.3f Rate=%.3f | %s"), bRemoteRequest,
		    static_cast<int32>(Selection.Action), *GetNameSafe(Selection.Montage.Get()),
		    Selection.StartTime, Selection.PlayRate, *Reason); }, bRemoteRequest);
		return false;
	};
	if (!Traversal.IsTraversalReady() || Traversal.IsTraversalActive() ||
	    Character.GetStance() != EIMGStance::Stand || !Movement ||
	    !(Movement->IsMovingOnGround() || Movement->IsFalling()) || (Health && Health->IsDeadOrDying()))
	{
		return Reject(TEXT("Traversal/warping not ready, traversal already active, stance/movement disallowed or character dying"));
	}
	for (const UPrimitiveComponent* Obstacle : Candidate.ObstacleComponents)
	{
		if (!CanUseTrackedSurface(Obstacle, Candidate, Traversal.GetDetectorSettings()))
		{
			return Reject(FString::Printf(TEXT("Obstacle surface is no longer usable: %s"), *GetNameSafe(Obstacle)));
		}
	}
	const UWorld* World = Character.GetWorld();
	const double CandidateAge = World ? World->GetTimeSeconds() - Candidate.DetectionTime : BIG_NUMBER;
	const bool bCandidateFresh =
	    World && CandidateAge >= 0.0 && CandidateAge <= Traversal.GetDetectorSettings().MaxCandidateAge;
	const bool bMatchesRemoteWhitelist =
	    AllowedMontages.ContainsByPredicate([&Selection](const FIMGTraversalAllowedMontage& Allowed)
	        { return Allowed.Action == Selection.Action && Allowed.Montage == Selection.Montage; });
	const bool bAllowedRemoteSelection = !bRemoteRequest || AllowedMontages.IsEmpty() || bMatchesRemoteWhitelist;
	const FIMGTraversalExecutionSettings* Settings =
	    Traversal.FindExecutionSettings(Selection.Action, Selection.Montage);
	if (!Settings)
	{
		return Reject(TEXT("No execution settings for the selected action/montage"));
	}
	if (!Traversal.CanInitiate(Candidate, MovementIntent, bRemoteRequest))
	{
		return Reject(FString::Printf(TEXT("Initiation constraints failed: Source=%d DistanceXY=%.2f Grounded=%d Direction=%s Intent=%s"),
		    static_cast<int32>(Candidate.RequestSource), Candidate.PlanarDistanceToLedge, Movement->IsMovingOnGround(),
		    *Candidate.ApproachDirection.ToCompactString(), *MovementIntent.ToCompactString()));
	}
	if (!FMath::IsFinite(Traversal.GetTargetValidationInterval()) || Traversal.GetTargetValidationInterval() < 0.01f ||
	    !FMath::IsFinite(Settings->MinPlayRate) || !FMath::IsFinite(Settings->MaxPlayRate) || Settings->MinPlayRate <= 0.f ||
	    Settings->MaxPlayRate < Settings->MinPlayRate || !FMath::IsFinite(Settings->MinVerticalClearance) ||
	    Settings->MinVerticalClearance < 0.f || !FMath::IsFinite(Settings->MinHorizontalClearance) ||
	    Settings->MinHorizontalClearance < 0.f)
	{
		return Reject(TEXT("Invalid validation interval, play-rate range or clearance configuration"));
	}
	if (!(Candidate.VerticalClearance >= Settings->MinVerticalClearance) ||
	    !(Candidate.HorizontalClearance >= Settings->MinHorizontalClearance))
	{
		return Reject(FString::Printf(TEXT("Clearance failed: Vertical=%.2f Min=%.2f Horizontal=%.2f Min=%.2f"),
		    Candidate.VerticalClearance, Settings->MinVerticalClearance, Candidate.HorizontalClearance, Settings->MinHorizontalClearance));
	}
	if (!bCandidateFresh)
	{
		return Reject(FString::Printf(TEXT("Candidate age=%.3f Max=%.3f"), CandidateAge, Traversal.GetDetectorSettings().MaxCandidateAge));
	}
	if (!Candidate.bHasFrontLedge || !IsValid(Candidate.HitComponent) || !Candidate.Supports(Selection.Action))
	{
		return Reject(FString::Printf(
		    TEXT("Action geometry mismatch or invalid hit component: Front=%d Back=%d BackFloor=%d "
		         "CanMantle=%d CanHurdle=%d CanVault=%d"),
		    Candidate.bHasFrontLedge, Candidate.bHasBackLedge, Candidate.bHasBackFloor,
		    Candidate.bCanMantle, Candidate.bCanHurdle, Candidate.bCanVault));
	}
	if (!IsValid(Selection.Montage) || !FMath::IsFinite(Selection.StartTime) || Selection.StartTime < 0.f ||
	    !(Selection.StartTime < Selection.Montage->GetPlayLength()) || !FMath::IsFinite(Selection.PlayRate) ||
	    Selection.PlayRate < Settings->MinPlayRate || Selection.PlayRate > Settings->MaxPlayRate ||
	    !FMath::IsFinite(Selection.Montage->RateScale) || Selection.Montage->RateScale <= 0.f ||
	    !Selection.Montage->HasRootMotion())
	{
		return Reject(FString::Printf(TEXT("Invalid montage/timing: PlayRateMin=%.3f Max=%.3f"), Settings->MinPlayRate, Settings->MaxPlayRate));
	}
	if (!bAllowedRemoteSelection)
	{
		return Reject(TEXT("Remote action/montage pair is not in AllowedMontages"));
	}
	return true;
}

bool UIMGGameplayAbility_ObstacleTraversal::PrepareWarpTargets(AIMGCharacter& Character,
    const UIMGTraversalComponent& Traversal, FIMGTraversalCandidate& Candidate,
    const FIMGTraversalAnimationSelection& Selection, TArray<FIMGTraversalWarpTarget>& OutTargets,
    float& OutGroundHandoffTime) const
{
	OutTargets.Reset();
	OutGroundHandoffTime = -1.f;
	const FIMGTraversalExecutionSettings* Settings =
	    Traversal.FindExecutionSettings(Selection.Action, Selection.Montage);
	if (!Character.GetWorld() || !Character.GetCapsuleComponent() ||
	    !Character.GetIMGMovementComponent() || !Settings)
	{
		LogTraversalEvent(TEXT("WarpTargetsRejected"), [&]() { return TEXT("Missing character, world, capsule or execution settings"); }, true);
		return false;
	}
	TArray<FIMGTraversalWarpWindow> Windows;
	const UMotionWarpingComponent* Warping = Traversal.GetMotionWarpingComponent();
	IMGTraversalWarpWindows::Collect(Selection.Montage, Warping && Warping->bSearchForWindowsInAnimsWithinMontages, Windows);
	return IMGTraversalPlacement::PrepareTargets(Character, *Settings, Traversal.GetDetectorSettings(), Windows,
	    Candidate, Selection, OutTargets, OutGroundHandoffTime,
	    UE_LOG_ACTIVE(LogIMGTraversal, Verbose)
#if IMG_TRAVERSAL_DEBUG_ENABLED
	        || IMGTraversalDebug::IsObserving(&Character)
#endif
	        ,
	    [this](const TCHAR* Event, const FString& Detail, bool bWarning) { LogTraversalEvent(Event, [&]() { return Detail; }, bWarning); });
}

void UIMGGameplayAbility_ObstacleTraversal::OnGroundHandoffSucceeded()
{
	if (bMontageCompleted && IsActive() && !bIsAbilityEnding)
	{
		K2_EndAbility();
	}
}

void UIMGGameplayAbility_ObstacleTraversal::OnGroundExitLeftGround()
{
	if (IsActive() && !bIsAbilityEnding && CurrentActorInfo)
	{
		LogTraversalEvent(TEXT("GroundExitLeftGround"),
		    [&]() { return TEXT("Character left ground support during GroundExit tail; ending traversal cleanly"); });
		bMontageCompleted = true;
		K2_EndAbility();
	}
}

void UIMGGameplayAbility_ObstacleTraversal::OnGroundHandoffFailed()
{
	if (IsActive() && !bIsAbilityEnding && CurrentActorInfo)
	{
		LogTraversalEvent(TEXT("GroundHandoffFailed"), [&]()
		{
			const UIMGTraversalComponent* Component = ActiveComponent.Get();
			const FString& Reason = Component ? Component->GetLastGroundHandoffFailure() : FString();
			return Reason.IsEmpty() ? FString(TEXT("Ground support lost or capsule recovery failed")) : Reason;
		}, true);
		EndAbility(CurrentSpecHandle, CurrentActorInfo, CurrentActivationInfo, true, true);
	}
}

void UIMGGameplayAbility_ObstacleTraversal::OnTraversalUnavailable()
{
	if (IsActive() && !bIsAbilityEnding && CurrentActorInfo)
	{
		LogTraversalEvent(TEXT("TraversalUnavailable"), [&]() { return TEXT("Traversal infrastructure detached"); });
		EndAbility(CurrentSpecHandle, CurrentActorInfo, CurrentActivationInfo, true, true);
	}
}

void UIMGGameplayAbility_ObstacleTraversal::OnTargetDataTimedOut()
{
#if IMG_TRAVERSAL_DEBUG_ENABLED
	IMGTraversalDebug::FScope DebugScope(GetAvatarActorFromActorInfo(), IMGTraversalDebug::EPhase::Lifecycle);
#endif
	if (IsActive() && !bIsAbilityEnding && !bTraversalStarted)
	{
		LogTraversalEvent(TEXT("TargetDataTimedOut"), [&]() { return TEXT("Authority released an attempt still waiting for target data"); }, true);
		EndAbility(CurrentSpecHandle, CurrentActorInfo, CurrentActivationInfo, true, true);
	}
}

void UIMGGameplayAbility_ObstacleTraversal::FilterClientCorrection(
    const FCharacterMoveResponseDataContainer& Response, bool& bDiscardCorrection)
{
#if IMG_TRAVERSAL_DEBUG_ENABLED
	IMGTraversalDebug::FScope DebugScope(GetAvatarActorFromActorInfo(), IMGTraversalDebug::EPhase::Replication);
#endif
	const UIMGCharacterMovementComponent* Movement = FilteredMovement.Get();
	const UWorld* World = GetWorld();
	if (!IsTraversalExecutionValid() || !CurrentActorInfo->IsLocallyControlled() || CurrentActorInfo->IsNetAuthority() ||
	    !Movement || Movement != GetIMGCharacterFromActorInfo()->GetIMGMovementComponent() || !World)
	{
		return;
	}
	// A recorded timestamp cannot identify a move after another timestamp-reset cycle. Fail open then.
	const double Age = World->GetTimeSeconds() - CorrectionFilterStartTime;
	if (!FMath::IsFinite(Movement->MinTimeBetweenTimeStampResets) || Age < 0.0 ||
	    Age >= Movement->MinTimeBetweenTimeStampResets * 0.5)
	{
		return;
	}
	if (PreTraversalMoveTimeStamps.Contains(Response.ClientAdjustment.TimeStamp))
	{
		bDiscardCorrection = true;
		LogTraversalEvent(TEXT("PreTraversalCorrectionDiscarded"), [&]() { return FString::Printf(
		    TEXT("Move=%.6f ServerMode=%u; native ACK retained, current traversal execution retained"),
		    Response.ClientAdjustment.TimeStamp, Response.ClientAdjustment.MovementMode); });
		return;
	}
	// Early predicted moves can reach the server before TargetData enters Flying; authority rejection ends via GAS.
	const UIMGTraversalComponent* Component = ActiveComponent.Get();
	const double PreAuthorityWindow = FMath::Clamp(
	    FMath::IsFinite(TargetDataTimeout) ? static_cast<double>(TargetDataTimeout) : 2.0, 0.2, 1.5);
	if (Component && Component->OwnsExecution(ActiveExecutionId) && !Component->IsAuthorityExecutionConfirmed() &&
	    Component->GetActiveTraversalState().MovementPhase == EIMGTraversalMovementPhase::Warping &&
	    Age < PreAuthorityWindow && !Response.bRootMotionMontageCorrection && !Response.bRootMotionSourceCorrection)
	{
		TEnumAsByte<EMovementMode> ServerMode(MOVE_None), ServerGroundMode(MOVE_None);
		uint8 ServerCustomMode = 0;
		Movement->UnpackNetworkMovementMode(
		    Response.ClientAdjustment.MovementMode, ServerMode, ServerCustomMode, ServerGroundMode);
		if (ServerMode == MOVE_Walking || ServerMode == MOVE_NavWalking || ServerMode == MOVE_Falling)
		{
			bDiscardCorrection = true;
			LogTraversalEvent(TEXT("PreAuthorityTraversalCorrectionDiscarded"), [&]() { return FString::Printf(
			    TEXT("Move=%.6f Age=%.3f ServerMode=%u; awaiting authority traversal confirmation"),
			    Response.ClientAdjustment.TimeStamp, Age, static_cast<uint8>(ServerMode)); });
		}
	}
}

void UIMGGameplayAbility_ObstacleTraversal::ClearCorrectionFilter()
{
	if (UIMGCharacterMovementComponent* Movement = FilteredMovement.Get())
	{
		Movement->ClientCorrectionFilter.Remove(CorrectionFilterHandle);
	}
	CorrectionFilterHandle.Reset();
	FilteredMovement.Reset();
	PreTraversalMoveTimeStamps.Reset();
}

void UIMGGameplayAbility_ObstacleTraversal::DelayLocalRetry()
{
	if (CurrentActorInfo && CurrentActorInfo->IsLocallyControlled())
	{
		if (const UWorld* World = GetWorld())
		{
			const float Delay = FMath::IsFinite(RetryInterval) ? FMath::Max(RetryInterval, 0.01f) : 0.25f;
			NextLocalRetryTime = World->GetTimeSeconds() + Delay;
		}
	}
}

void UIMGGameplayAbility_ObstacleTraversal::OnNetworkTermination(
    FGameplayAbilitySpecHandle Handle, int16 PredictionKey, bool bRejected)
{
#if IMG_TRAVERSAL_DEBUG_ENABLED
	IMGTraversalDebug::FScope DebugScope(GetAvatarActorFromActorInfo(), IMGTraversalDebug::EPhase::Replication);
#endif
	if (!NetworkASC.IsValid() || NetworkASC->GetAvatarActor() != NetworkRequestAvatar.Get() ||
	    Handle != PendingAuthoritySpec || PredictionKey != PendingAuthorityPredictionKey || PredictionKey == 0)
	{
		return;
	}
	if (UIMGTraversalComponent* Component = UIMGTraversalComponent::Get(NetworkRequestAvatar.Get()))
	{
		Component->RetirePredictedReplay(Handle, PredictionKey);
	}
	PendingAuthorityPredictionKey = 0;
	PendingAuthoritySpec = FGameplayAbilitySpecHandle();
	NetworkASC->AbilityNetworkTermination.Remove(NetworkTerminationHandle);
	NetworkTerminationHandle.Reset();
	NetworkASC.Reset();
	// Local EndAbility starts the retry interval; a late authority result only releases its gate.
	LogTraversalEvent(TEXT("AuthorityAttemptReleased"), [&]() { return bRejected ? TEXT("Activation rejected") : TEXT("Authority instance ended"); });
}

void UIMGGameplayAbility_ObstacleTraversal::ClearNetworkTracking()
{
	if (PendingAuthorityPredictionKey != 0)
	{
		if (UIMGTraversalComponent* Component = UIMGTraversalComponent::Get(NetworkRequestAvatar.Get()))
		{
			Component->RetirePredictedReplay(PendingAuthoritySpec, PendingAuthorityPredictionKey);
		}
	}
	ClearCorrectionFilter();
	if (UIMGAbilitySystemComponent* ASC = NetworkASC.Get())
	{
		ASC->AbilityNetworkTermination.Remove(NetworkTerminationHandle);
	}
	NetworkTerminationHandle.Reset();
	NetworkASC.Reset();
	NetworkRequestAvatar.Reset();
	PendingAuthoritySpec = FGameplayAbilitySpecHandle();
	PendingAuthorityPredictionKey = 0;
	NextLocalRetryTime = 0.0;
}

void UIMGGameplayAbility_ObstacleTraversal::OnRemoveAbility(
    const FGameplayAbilityActorInfo* ActorInfo, const FGameplayAbilitySpec& Spec)
{
	PreflightCache.Reset();
	NextPreflightScanTime = 0.0;
	if (IsActive())
	{
		EndAbility(CurrentSpecHandle, ActorInfo, CurrentActivationInfo, true, true);
	}
	ClearNetworkTracking();
	Super::OnRemoveAbility(ActorInfo, Spec);
}

void UIMGGameplayAbility_ObstacleTraversal::OnPawnAvatarSet()
{
	PreflightCache.Reset();
	NextPreflightScanTime = 0.0;
	const bool bOwnsPreviousExecution = ActiveComponent.IsValid() && ActiveComponent->OwnsExecution(ActiveExecutionId);
	const AIMGCharacter* PreviousCharacter = bOwnsPreviousExecution
	    ? Cast<AIMGCharacter>(ActiveComponent->GetOwner())
	    : nullptr;
	const TWeakObjectPtr<UAnimMontage> PreviousMontage = bOwnsPreviousExecution
	    ? ActiveComponent->GetActiveTraversalState().Montage.Get()
	    : nullptr;
	const TWeakObjectPtr<UAnimInstance> PreviousAnim = PreviousCharacter && PreviousCharacter->GetMesh()
	    ? PreviousCharacter->GetMesh()->GetAnimInstance()
	    : nullptr;
	const FAnimMontageInstance* PreviousInstance = PreviousAnim.IsValid()
	    ? PreviousAnim->GetActiveInstanceForMontage(PreviousMontage.Get())
	    : nullptr;
	const int32 PreviousInstanceId = PreviousInstance ? PreviousInstance->GetInstanceID() : INDEX_NONE;
	if (IsActive() && CurrentActorInfo)
	{
		EndAbility(CurrentSpecHandle, CurrentActorInfo, CurrentActivationInfo, true, true);
	}
	// ActorInfo already points at the new avatar, so the ability task may no longer find the old mesh.
	if (PreviousCharacter != GetAvatarActorFromActorInfo() && PreviousAnim.IsValid() && PreviousMontage.IsValid())
	{
		const FAnimMontageInstance* Instance = PreviousAnim->GetActiveInstanceForMontage(PreviousMontage.Get());
		if (Instance && Instance->GetInstanceID() == PreviousInstanceId)
		{
			PreviousAnim->Montage_Stop(0.f, PreviousMontage.Get());
		}
	}
	ClearNetworkTracking();
	Super::OnPawnAvatarSet();
}

void UIMGGameplayAbility_ObstacleTraversal::AbortTraversal(const TCHAR* Reason)
{
	if (!IsActive() || bIsAbilityEnding || !CurrentActorInfo)
	{
		return;
	}
	LogTraversalEvent(TEXT("TraversalAborted"), [&]() { return Reason; }, true);
	EndAbility(CurrentSpecHandle, CurrentActorInfo, CurrentActivationInfo, true, true);
}

void UIMGGameplayAbility_ObstacleTraversal::CheckActiveTarget()
{
#if IMG_TRAVERSAL_DEBUG_ENABLED
	IMGTraversalDebug::FScope DebugScope(GetAvatarActorFromActorInfo(), IMGTraversalDebug::EPhase::Execution);
#endif
	UIMGTraversalComponent* Component = ActiveComponent.Get();
	const UWorld* World = GetWorld();
	const AIMGCharacter* Character = GetIMGCharacterFromActorInfo();
	const UIMGHealthComponent* Health = UIMGHealthComponent::FindHealthComponent(Character);
	if (Health && Health->IsDeadOrDying())
	{
		AbortTraversal(TEXT("Character died"));
		return;
	}
	if (Component && Component->OwnsExecution(ActiveExecutionId) &&
	    Component->GetActiveTraversalState().MovementPhase == EIMGTraversalMovementPhase::Falling)
	{
		OnGroundHandoffFailed();
		return;
	}
	if (IsTraversalExecutionValid() && Component &&
	    Component->GetActiveTraversalState().MovementPhase == EIMGTraversalMovementPhase::GroundExit)
	{
		return;
	}
	if (IsTraversalExecutionValid() && Component &&
	    TrackedTargetsRevision != Component->GetTraversalTargetsRevision())
	{
		const FIMGTraversalRepState& State = Component->GetActiveTraversalState();
		LocalCandidate.ObstacleComponents = State.ObstacleComponents;
		LocalCandidate.FloorOnlyComponents = State.FloorOnlyComponents;
		TrackActiveTargets(LocalCandidate, State.WarpTargets);
		TrackedTargetsRevision = Component->GetTraversalTargetsRevision();
	}
	if (!IsTraversalExecutionValid() || !World || TrackedObstacles.IsEmpty())
	{
		const UIMGCharacterMovementComponent* Movement = Character ? Character->GetIMGMovementComponent() : nullptr;
		AbortTraversal(*FString::Printf(
		    TEXT("Execution binding, Flying or obstacle set lost: Mode=%u Custom=%u"),
		    Movement ? static_cast<uint8>(Movement->MovementMode) : static_cast<uint8>(MOVE_None),
		    Movement ? Movement->CustomMovementMode : 0));
		return;
	}
	const FIMGTraversalDetectorSettings& Settings = Component->GetDetectorSettings();
	const float DeltaTime = FMath::Max(World->GetTimeSeconds() - PreviousTargetCheckTime, KINDA_SMALL_NUMBER);
	auto IsMovingTooFast = [&Settings, DeltaTime](const UPrimitiveComponent& Surface,
	                           const FTransform& CurrentTransform, const FTransform& PreviousTransform,
	                           float& OutSpeed, float& OutAngularSpeed)
	{
		OutSpeed = FVector::Dist(CurrentTransform.GetLocation(), PreviousTransform.GetLocation()) / DeltaTime;
		OutAngularSpeed =
		    FMath::RadiansToDegrees(CurrentTransform.GetRotation().AngularDistance(PreviousTransform.GetRotation())) /
		    DeltaTime;
		return CurrentTransform.ContainsNaN() || !FMath::IsFinite(OutSpeed) || !FMath::IsFinite(OutAngularSpeed) ||
		    (Surface.IsSimulatingPhysics() && !Settings.bAllowSimulatingPhysics) ||
		    OutSpeed > Settings.MaxMovingSpeed || OutAngularSpeed > Settings.MaxAngularSpeedDegrees;
	};
	for (FTrackedObstacle& Tracked : TrackedObstacles)
	{
		UPrimitiveComponent* Target = Tracked.Component.Get();
		if (!CanUseTrackedSurface(Target, LocalCandidate, Settings))
		{
			AbortTraversal(*FString::Printf(TEXT("Obstacle lost or surface policy changed: %s"), *GetNameSafe(Target)));
			return;
		}
		const FTransform Current = Target->GetComponentTransform();
		float Speed = 0.f;
		float AngularSpeed = 0.f;
		if (IsMovingTooFast(*Target, Current, Tracked.PreviousTransform, Speed, AngularSpeed))
		{
			LogTraversalEvent(TEXT("TraversalAborted"), [&]() { return FString::Printf(
			    TEXT("Obstacle=%s invalid transform, forbidden physics or excessive motion: Speed=%.2f Max=%.2f AngularSpeed=%.2f Max=%.2f SimPhysics=%d AllowPhysics=%d"),
			    *GetNameSafe(Target), Speed, Settings.MaxMovingSpeed, AngularSpeed, Settings.MaxAngularSpeedDegrees,
			    Target->IsSimulatingPhysics(), Settings.bAllowSimulatingPhysics); }, true);
			// Reported through the same cancel path as every other abnormal exit.
#if IMG_TRAVERSAL_DEBUG_ENABLED
			if (IMGTraversalDebug::IsEnabled())
			{
				IMGTraversalDebug::MessageAt(Target->GetComponentLocation() + FVector::UpVector * 18.f,
				    FString::Printf(TEXT("Abort %s: V %.0f/%.0f  W %.0f/%.0f"), *Target->GetName(), Speed,
				        Settings.MaxMovingSpeed, AngularSpeed, Settings.MaxAngularSpeedDegrees),
				    IMGTraversalDebug::EStage::Execution);
			}
#endif
			EndAbility(CurrentSpecHandle, CurrentActorInfo, CurrentActivationInfo, true, true);
			return;
		}
		Tracked.PreviousTransform = Current;
	}
	PreviousTargetCheckTime = World->GetTimeSeconds();
}

void UIMGGameplayAbility_ObstacleTraversal::OnMontageCompleted()
{
#if IMG_TRAVERSAL_DEBUG_ENABLED
	IMGTraversalDebug::FScope DebugScope(GetAvatarActorFromActorInfo(), IMGTraversalDebug::EPhase::Lifecycle);
#endif
	bMontageCompleted = true;
	if (UIMGTraversalComponent* Component = ActiveComponent.Get())
	{
		// Montage callbacks can run while CMC is still extracting this update's last root delta.
		if (Component->DeferMontageCompletion(ActiveExecutionId))
		{
			return;
		}
	}
	K2_EndAbility();
}

void UIMGGameplayAbility_ObstacleTraversal::OnMontageInterrupted()
{
	HandleMontageStopped(TEXT("MontageInterrupted"), TEXT("Montage interrupted or gameplay ability cancelled"));
}

void UIMGGameplayAbility_ObstacleTraversal::OnMontageCancelled()
{
	HandleMontageStopped(TEXT("MontageTaskCancelled"), TEXT("Task externally cancelled or montage startup failed"));
}

void UIMGGameplayAbility_ObstacleTraversal::HandleMontageStopped(const TCHAR* Event, const TCHAR* Reason)
{
#if IMG_TRAVERSAL_DEBUG_ENABLED
	IMGTraversalDebug::FScope DebugScope(GetAvatarActorFromActorInfo(), IMGTraversalDebug::EPhase::Lifecycle);
#endif
	const UIMGTraversalComponent* Component = ActiveComponent.Get();
	const UAnimMontage* Montage = Component ? Component->GetActiveTraversalState().Montage.Get() : nullptr;
	const UAnimInstance* Anim = CurrentActorInfo ? CurrentActorInfo->GetAnimInstance() : nullptr;
	const FAnimMontageInstance* Instance = Anim && Montage ? Anim->GetActiveInstanceForMontage(Montage) : nullptr;
	if (!Instance && Anim && Montage)
	{
		// A stopped montage may still have a blending instance after leaving the active map.
		Instance = Anim->GetInstanceForMontage(Montage);
	}
	LogTraversalEvent(Event, [&]() { return FString::Printf(
	    TEXT("%s | Montage=%s Position=%.6f ObservedInstance=%d ActiveMontage=%s AnimInstance=%s Ending=%d RemoteEnded=%d"),
	    Reason, *GetNameSafe(Montage), Instance ? Instance->GetPosition() : -1.f,
	    Instance ? Instance->GetInstanceID() : INDEX_NONE,
	    *GetNameSafe(Anim ? Anim->GetCurrentActiveMontage() : nullptr), *GetNameSafe(Anim),
	    bIsAbilityEnding, RemoteInstanceEnded); });
	if (!bTargetDataSent)
	{
		CancelPendingTargetData();
	}
	else
	{
		EndAbility(CurrentSpecHandle, CurrentActorInfo, CurrentActivationInfo, true, true);
	}
}

void UIMGGameplayAbility_ObstacleTraversal::EndAbility(const FGameplayAbilitySpecHandle Handle,
    const FGameplayAbilityActorInfo* ActorInfo, const FGameplayAbilityActivationInfo ActivationInfo,
    bool bReplicateEndAbility, bool bWasCancelled)
{
#if IMG_TRAVERSAL_DEBUG_ENABLED
	IMGTraversalDebug::FScope DebugScope(GetAvatarActorFromActorInfo(), IMGTraversalDebug::EPhase::Lifecycle);
#endif
	if (!IsEndAbilityValid(Handle, ActorInfo))
	{
		return;
	}
	if (ScopeLockCount > 0)
	{
		WaitingToExecute.Add(FPostLockDelegate::CreateUObject(this, &ThisClass::EndAbility,
		    Handle, ActorInfo, ActivationInfo, bReplicateEndAbility, bWasCancelled));
		return;
	}
	// The owner may already have ended locally and still needs this terminal result to release its next attempt.
	bReplicateEndAbility |= ActorInfo && ActorInfo->IsNetAuthority() && !ActorInfo->IsLocallyControlled() &&
	    ActivationInfo.GetActivationPredictionKey().IsValidKey();
	LogTraversalEvent(TEXT("End"), [&]() { return FString::Printf(TEXT("Completed=%d Cancelled=%d RemoteEnded=%d ReplicateEnd=%d"),
	    bMontageCompleted && !bWasCancelled, bWasCancelled, RemoteInstanceEnded, bReplicateEndAbility); });
	if (ActorInfo && !ActorInfo->IsNetAuthority() && bTargetDataSent && RemoteInstanceEnded && !bMontageCompleted)
	{
		LogTraversalEvent(TEXT("AuthorityEndedPredictedTraversal"), [&]() { return TEXT("Remote instance ended before local completion; correlate authority logs by Spec and PredKey"); }, true);
	}
	// Cleanup and Blueprint notifications can synchronously request another end.
	{
		TGuardValue<bool> EndingGuard(bIsAbilityEnding, true);
		PreflightCache.Reset();
		if (UIMGTraversalComponent* Component = ActiveComponent.Get())
		{
			Component->OnTraversalUnavailable.Remove(TraversalUnavailableHandle);
			Component->OnGroundHandoffFailed.Remove(GroundHandoffFailedHandle);
			Component->OnGroundHandoffSucceeded.Remove(GroundHandoffSucceededHandle);
			Component->OnGroundExitLeftGround.Remove(GroundExitLeftGroundHandle);
		}
		TraversalUnavailableHandle.Reset();
		GroundHandoffFailedHandle.Reset();
		GroundHandoffSucceededHandle.Reset();
		GroundExitLeftGroundHandle.Reset();
		ClearCorrectionFilter();
		DelayLocalRetry();
		SendPendingTargetDataCancellation();
		if (UWorld* World = GetWorld())
		{
			World->GetTimerManager().ClearTimer(TargetCheckTimer);
		}
		if (ActorInfo && ActorInfo->AbilitySystemComponent.IsValid())
		{
			UAbilitySystemComponent* ASC = ActorInfo->AbilitySystemComponent.Get();
			if (TargetDataDelegateHandle.IsValid())
			{
				ASC->AbilityTargetDataSetDelegate(Handle, ActivationInfo.GetActivationPredictionKey())
				    .Remove(TargetDataDelegateHandle);
			}
			if (TargetDataCancelledDelegateHandle.IsValid())
			{
				ASC->AbilityTargetDataCancelledDelegate(Handle, ActivationInfo.GetActivationPredictionKey())
				    .Remove(TargetDataCancelledDelegateHandle);
			}
			ASC->ConsumeClientReplicatedTargetData(Handle, ActivationInfo.GetActivationPredictionKey());
		}
		TargetDataDelegateHandle.Reset();
		TargetDataCancelledDelegateHandle.Reset();
		const bool bNotifyTraversalEnded = bTraversalStarted;
		const bool bNotifyEndedHook = bNotifyTraversalEnded && ActiveComponent.IsValid() &&
		    ActiveComponent->GetOwner() == GetAvatarActorFromActorInfo();
		const bool bCompleted = bMontageCompleted && !bWasCancelled;
		bTraversalStarted = false;
		if (bNotifyTraversalEnded)
		{
			if (UIMGTraversalComponent* Component = ActiveComponent.Get())
			{
				Component->EndTraversal(ActiveExecutionId);
			}
		}
		ActiveExecutionId = 0;
		ActiveComponent.Reset();
		TrackedObstacles.Reset();
		LocalCandidate = FIMGTraversalCandidate();
		TrackedTargetsRevision = 0;
		bMontageCompleted = false;
		if (bNotifyEndedHook)
		{
			OnTraversalEnded(bCompleted);
		}
	}
	Super::EndAbility(Handle, ActorInfo, ActivationInfo, bReplicateEndAbility, bWasCancelled);
}
