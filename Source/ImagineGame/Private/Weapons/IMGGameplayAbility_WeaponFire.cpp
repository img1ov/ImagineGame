#include "Weapons/IMGGameplayAbility_WeaponFire.h"

#include "AbilitySystemBlueprintLibrary.h"
#include "AbilitySystemComponent.h"
#include "AbilitySystem/IMGGameplayAbilityTargetData_SingleTargetHit.h"
#include "Abilities/GameplayAbilityTargetTypes.h"
#include "Camera/IMGCameraComponent.h"
#include "Engine/World.h"
#include "GameFramework/Controller.h"
#include "GameFramework/Pawn.h"
#include "GameFramework/PlayerController.h"
#include "GameplayCueFunctionLibrary.h"
#include "Inventory/IMGInventoryItemInstance.h"
#include "Physics/IMGCollisionChannels.h"
#include "TimerManager.h"
#include "Weapons/IMGRangedWeaponInstance.h"
#include "Weapons/IMGWeaponStateComponent.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(IMGGameplayAbility_WeaponFire)

namespace
{
	constexpr float TargetDataTimeoutSeconds = 1.5f;
	constexpr float MaxServerJitterRatio = 0.8f;
	constexpr double PredictedAmmoExpireSeconds = 0.5;

	AActor* ResolveAbilitySystemTarget(AActor* StartActor)
	{
		AActor* Candidate = StartActor;
		while (Candidate && !UAbilitySystemBlueprintLibrary::GetAbilitySystemComponent(Candidate))
		{
			Candidate = Candidate->GetAttachParentActor();
		}
		return Candidate;
	}

	bool ActorMatchesTargetHierarchy(AActor* HitActor, const AActor* Target)
	{
		for (AActor* Current = HitActor; Current; Current = Current->GetAttachParentActor())
		{
			if (Current == Target)
			{
				return true;
			}
		}
		return false;
	}

	void MarkHitReplaced(FIMGGameplayAbilityTargetData_SingleTargetHit& SingleHit, int32 Index, TArray<uint8>& ReplacedHits)
	{
		const FVector TraceStart = SingleHit.HitResult.TraceStart;
		const FVector TraceEnd = SingleHit.HitResult.TraceEnd;
		SingleHit.HitResult = FHitResult(TraceStart, TraceEnd);
		SingleHit.HitResult.Location = TraceEnd;
		SingleHit.HitResult.ImpactPoint = TraceEnd;
		SingleHit.bHitReplaced = true;
		ReplacedHits.Add(static_cast<uint8>(Index));
	}

	bool IsTraceOriginBlockedByEnvironment(const UWorld& World, const AActor& Avatar, const FVector& TraceStart,
		const AActor* ExpectedTarget, const FCollisionQueryParams& QueryParams)
	{
		const APawn* AvatarPawn = Cast<APawn>(&Avatar);
		const FVector OriginRef = AvatarPawn ? AvatarPawn->GetPawnViewLocation() : Avatar.GetActorLocation();
		if (FVector::DistSquared(OriginRef, TraceStart) <= FMath::Square(KINDA_SMALL_NUMBER))
		{
			return false;
		}

		FHitResult BlockingHit;
		if (!World.LineTraceSingleByChannel(BlockingHit, OriginRef, TraceStart, IMG_TraceChannel_Weapon, QueryParams))
		{
			return false;
		}

		if (ExpectedTarget && ActorMatchesTargetHierarchy(BlockingHit.GetActor(), ExpectedTarget))
		{
			return false;
		}

		return BlockingHit.bBlockingHit;
	}

	bool TryFindTargetHitInTrace(const TArray<FHitResult>& Hits, const AActor* Target, FHitResult& OutMatchedHit)
	{
		for (const FHitResult& Hit : Hits)
		{
			if (ActorMatchesTargetHierarchy(Hit.GetActor(), Target))
			{
				OutMatchedHit = Hit;
				return true;
			}
			if (Hit.bBlockingHit)
			{
				break;
			}
		}
		return false;
	}

	bool RevalidateTargetHitOnServer(const UWorld& World, const FVector& TraceStart, const FVector& TraceEnd,
		float SweepRadius, const AActor* Target, const FCollisionQueryParams& QueryParams,
		TArray<FHitResult>& LineHitsBuffer, TArray<FHitResult>& SweepHitsBuffer, FHitResult& OutServerHit)
	{
		LineHitsBuffer.Reset();
		World.LineTraceMultiByChannel(LineHitsBuffer, TraceStart, TraceEnd, IMG_TraceChannel_Weapon, QueryParams);
		if (TryFindTargetHitInTrace(LineHitsBuffer, Target, OutServerHit))
		{
			return true;
		}

		if (SweepRadius <= 0.0f)
		{
			return false;
		}

		// Mirror client DoSingleBulletTrace: only fall back to sweep when line trace missed, and reject if a line-blocking hit preceded the target.
		SweepHitsBuffer.Reset();
		World.SweepMultiByChannel(SweepHitsBuffer, TraceStart, TraceEnd, FQuat::Identity,
			IMG_TraceChannel_Weapon, FCollisionShape::MakeSphere(SweepRadius), QueryParams);

		for (int32 SweepIdx = 0; SweepIdx < SweepHitsBuffer.Num(); ++SweepIdx)
		{
			const FHitResult& SweepHit = SweepHitsBuffer[SweepIdx];
			if (ActorMatchesTargetHierarchy(SweepHit.GetActor(), Target))
			{
				for (int32 PrevIdx = 0; PrevIdx < SweepIdx; ++PrevIdx)
				{
					const FHitResult& PrevHit = SweepHitsBuffer[PrevIdx];
					if (PrevHit.bBlockingHit && LineHitsBuffer.ContainsByPredicate([&PrevHit](const FHitResult& LineHit)
					{
						return LineHit.bBlockingHit && LineHit.HitObjectHandle == PrevHit.HitObjectHandle;
					}))
					{
						return false;
					}
				}
				OutServerHit = SweepHit;
				return true;
			}
			if (SweepHit.bBlockingHit)
			{
				break;
			}
		}

		return false;
	}
}

void UIMGGameplayAbility_WeaponFire::FLocalAmmoPredictionState::Reset()
{
	ObservedItem.Reset();
	ObservedServerAmmo = INDEX_NONE;
	PendingDeductionExpireTimes.Reset();
}

void UIMGGameplayAbility_WeaponFire::FLocalAmmoPredictionState::SyncWithServerAmmo(
	const UIMGInventoryItemInstance* Item, int32 ServerAmmo, double Now)
{
	if (!Item || ObservedItem.Get() != Item || ObservedServerAmmo == INDEX_NONE || ServerAmmo > ObservedServerAmmo)
	{
		ObservedItem = Item;
		ObservedServerAmmo = ServerAmmo;
		PendingDeductionExpireTimes.Reset();
		return;
	}

	const int32 ConfirmedDrops = FMath::Max(ObservedServerAmmo - ServerAmmo, 0);
	ObservedServerAmmo = ServerAmmo;

	if (ConfirmedDrops > 0)
	{
		const int32 ToRemove = FMath::Min(ConfirmedDrops, PendingDeductionExpireTimes.Num());
		PendingDeductionExpireTimes.RemoveAt(0, ToRemove, EAllowShrinking::No);
	}

	PendingDeductionExpireTimes.RemoveAll([Now](double ExpireTime)
	{
		return ExpireTime <= Now;
	});
}

void UIMGGameplayAbility_WeaponFire::FLocalAmmoPredictionState::RecordShot(
	const UIMGInventoryItemInstance* Item, int32 ServerAmmo, double Now)
{
	SyncWithServerAmmo(Item, ServerAmmo, Now);
	PendingDeductionExpireTimes.Add(Now + PredictedAmmoExpireSeconds);
}

int32 UIMGGameplayAbility_WeaponFire::FLocalAmmoPredictionState::ComputeEffectiveAmmo(
	const UIMGInventoryItemInstance* Item, int32 ServerAmmo, double Now) const
{
	if (!Item || ObservedItem.Get() != Item || ObservedServerAmmo == INDEX_NONE || ServerAmmo > ObservedServerAmmo)
	{
		return ServerAmmo;
	}

	int32 ActivePending = 0;
	for (double ExpireTime : PendingDeductionExpireTimes)
	{
		if (ExpireTime > Now)
		{
			++ActivePending;
		}
	}

	const int32 ConfirmedDrops = FMath::Max(ObservedServerAmmo - ServerAmmo, 0);
	const int32 RemainingPending = FMath::Max(ActivePending - ConfirmedDrops, 0);
	return FMath::Max(ServerAmmo - RemainingPending, 0);
}

UIMGGameplayAbility_WeaponFire::UIMGGameplayAbility_WeaponFire(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	bUseServerAbilityRPCBatch = true;
}

float UIMGGameplayAbility_WeaponFire::GetEffectiveServerJitterTolerance() const
{
	if (!FMath::IsFinite(ServerFireJitterTolerance) || ServerFireJitterTolerance <= 0.f ||
		!FMath::IsFinite(FireIntervalSeconds) || FireIntervalSeconds <= 0.f)
	{
		return 0.f;
	}
	return FMath::Clamp(ServerFireJitterTolerance, 0.f, FireIntervalSeconds * MaxServerJitterRatio);
}

void UIMGGameplayAbility_WeaponFire::ResetRuntimeTimingState()
{
	NextLocalFireTime = -1.0e10;
	ServerNextAllowedFireTime = -1.0e10;
	LocalAmmoPrediction.Reset();
}

bool UIMGGameplayAbility_WeaponFire::CanActivateAbility(const FGameplayAbilitySpecHandle Handle, const FGameplayAbilityActorInfo* ActorInfo,
	const FGameplayTagContainer* SourceTags, const FGameplayTagContainer* TargetTags, FGameplayTagContainer* OptionalRelevantTags) const
{
	if (!Super::CanActivateAbility(Handle, ActorInfo, SourceTags, TargetTags, OptionalRelevantTags) ||
		!MagazineAmmoTag.IsValid() || !DamageEffect || !ActorInfo || !ActorInfo->AvatarActor.IsValid())
	{
		return false;
	}

	const UWorld* World = ActorInfo->AvatarActor->GetWorld();
	if (!World || !FMath::IsFinite(FireIntervalSeconds) || FireIntervalSeconds <= 0.f)
	{
		return false;
	}

	const double Now = World->GetTimeSeconds();
	const UIMGInventoryItemInstance* Item = GetAssociatedItem();
	if (!Item)
	{
		return false;
	}

	const int32 ServerAmmo = Item->GetStatTagStackCount(MagazineAmmoTag);
	const bool bAuthority = ActorInfo->IsNetAuthority();
	const bool bLocal = ActorInfo->IsLocallyControlled();

	if (!bAuthority && bLocal)
	{
		if (LocalAmmoPrediction.ComputeEffectiveAmmo(Item, ServerAmmo, Now) < 1)
		{
			return false;
		}
		return Now >= NextLocalFireTime;
	}

	if (ServerAmmo < 1)
	{
		return false;
	}

	if (bLocal)
	{
		return Now >= NextLocalFireTime;
	}

	return Now + GetEffectiveServerJitterTolerance() >= ServerNextAllowedFireTime;
}

void UIMGGameplayAbility_WeaponFire::ActivateAbility(const FGameplayAbilitySpecHandle Handle, const FGameplayAbilityActorInfo* ActorInfo,
	const FGameplayAbilityActivationInfo ActivationInfo, const FGameplayEventData* TriggerEventData)
{
	const uint32 Generation = ++ShotGeneration;
	bTargetDataHandled = false;
	Super::ActivateAbility(Handle, ActorInfo, ActivationInfo, TriggerEventData);
	if (!IsActive() || ShotGeneration != Generation)
	{
		return;
	}

	UAbilitySystemComponent* ASC = ActorInfo ? ActorInfo->AbilitySystemComponent.Get() : nullptr;
	if (!ASC || !GetWeaponInstance() || !GetWorld())
	{
		EndAbility(Handle, ActorInfo, ActivationInfo, true, true);
		return;
	}

	TargetDataDelegateHandle = ASC->AbilityTargetDataSetDelegate(Handle, ActivationInfo.GetActivationPredictionKey()).AddUObject(this, &ThisClass::OnTargetDataReady);
	if (ActorInfo->IsLocallyControlled())
	{
		StartTargeting();
	}
	else
	{
		GetWorld()->GetTimerManager().SetTimer(TargetDataTimeoutHandle, this, &ThisClass::HandleTargetDataTimeout, TargetDataTimeoutSeconds);
		ASC->CallReplicatedTargetDataDelegatesIfSet(Handle, ActivationInfo.GetActivationPredictionKey());
	}
}

void UIMGGameplayAbility_WeaponFire::EndAbility(const FGameplayAbilitySpecHandle Handle, const FGameplayAbilityActorInfo* ActorInfo,
	const FGameplayAbilityActivationInfo ActivationInfo, bool bReplicateEndAbility, bool bWasCancelled)
{
	if (!IsEndAbilityValid(Handle, ActorInfo))
	{
		return;
	}
	if (ScopeLockCount > 0)
	{
		WaitingToExecute.Add(FPostLockDelegate::CreateUObject(this, &ThisClass::EndAbility, Handle, ActorInfo,
			ActivationInfo, bReplicateEndAbility, bWasCancelled));
		return;
	}

	++ShotGeneration;
	if (UWorld* World = GetWorld())
	{
		World->GetTimerManager().ClearTimer(TargetDataTimeoutHandle);
	}
	if (ActorInfo && ActorInfo->AbilitySystemComponent.IsValid())
	{
		UAbilitySystemComponent* ASC = ActorInfo->AbilitySystemComponent.Get();
		ASC->AbilityTargetDataSetDelegate(Handle, ActivationInfo.GetActivationPredictionKey()).Remove(TargetDataDelegateHandle);
		ASC->ConsumeClientReplicatedTargetData(Handle, ActivationInfo.GetActivationPredictionKey());
	}
	TargetDataDelegateHandle.Reset();
	if (bWasCancelled && GetCurrentMontage() == FireMontage)
	{
		MontageStop();
	}
	Super::EndAbility(Handle, ActorInfo, ActivationInfo, bReplicateEndAbility, bWasCancelled);
}

void UIMGGameplayAbility_WeaponFire::OnRemoveAbility(const FGameplayAbilityActorInfo* ActorInfo, const FGameplayAbilitySpec& Spec)
{
	ResetRuntimeTimingState();
	Super::OnRemoveAbility(ActorInfo, Spec);
}

void UIMGGameplayAbility_WeaponFire::OnPawnAvatarSet()
{
	ResetRuntimeTimingState();
	Super::OnPawnAvatarSet();
}

void UIMGGameplayAbility_WeaponFire::ApplyCost(const FGameplayAbilitySpecHandle Handle, const FGameplayAbilityActorInfo* ActorInfo,
	const FGameplayAbilityActivationInfo ActivationInfo) const
{
	Super::ApplyCost(Handle, ActorInfo, ActivationInfo);
	if (ActorInfo && ActorInfo->IsNetAuthority())
	{
		if (UIMGInventoryItemInstance* Item = GetAssociatedItem())
		{
			Item->RemoveStatTagStack(MagazineAmmoTag, 1);
		}
	}
}

void UIMGGameplayAbility_WeaponFire::StartTargeting()
{
	TArray<FHitResult> FoundHits;
	PerformLocalTargeting(FoundHits);

	FGameplayAbilityTargetDataHandle TargetData;
	int32 CartridgeID = FMath::Rand();
	if (const AController* Controller = GetControllerFromActorInfo())
	{
		if (UIMGWeaponStateComponent* WeaponState = Controller->FindComponentByClass<UIMGWeaponStateComponent>())
		{
			CartridgeID = WeaponState->AllocateHitMarkerBatchId();
		}
	}
	for (const FHitResult& Hit : FoundHits)
	{
		FIMGGameplayAbilityTargetData_SingleTargetHit* Data = new FIMGGameplayAbilityTargetData_SingleTargetHit();
		Data->HitResult = Hit;
		Data->CartridgeID = CartridgeID;
		TargetData.Add(Data);
	}
	OnTargetDataReady(TargetData, FGameplayTag());
}

void UIMGGameplayAbility_WeaponFire::OnTargetDataReady(const FGameplayAbilityTargetDataHandle& TargetData, FGameplayTag ApplicationTag)
{
	if (!IsActive() || bTargetDataHandled || !CurrentActorInfo || !CurrentActorInfo->AbilitySystemComponent.IsValid())
	{
		return;
	}

	bTargetDataHandled = true;
	const uint32 Generation = ShotGeneration;
	const FGameplayAbilitySpecHandle SpecHandle = CurrentSpecHandle;
	const FPredictionKey PredictionKey = CurrentActivationInfo.GetActivationPredictionKey();
	UAbilitySystemComponent* ASC = CurrentActorInfo->AbilitySystemComponent.Get();
	UWorld* World = GetWorld();
	if (!World)
	{
		EndAbility(SpecHandle, CurrentActorInfo, CurrentActivationInfo, true, true);
		return;
	}

	World->GetTimerManager().ClearTimer(TargetDataTimeoutHandle);

	const bool bAuthority = CurrentActorInfo->IsNetAuthority();
	const bool bLocal = CurrentActorInfo->IsLocallyControlled();
	AController* Controller = GetControllerFromActorInfo();
	UIMGWeaponStateComponent* WeaponState = Controller ? Controller->FindComponentByClass<UIMGWeaponStateComponent>() : nullptr;
	FGameplayAbilityTargetDataHandle LocalTargetData(TargetData);
	ASC->ConsumeClientReplicatedTargetData(SpecHandle, PredictionKey);

	// Reuse the active RPC batcher prediction key when present so client/server cue keys match.
	const bool bCanGenerateNewKey = !bAuthority && !ASC->ScopedPredictionKey.IsValidKey();
	FScopedPredictionWindow PredictionWindow(ASC, bCanGenerateNewKey);

	TArray<uint8> ReplacedHits;
	const bool bValid = ValidateTargetData(LocalTargetData, ReplacedHits);
	const auto* FirstHit = LocalTargetData.Num() > 0 && LocalTargetData.Get(0) && LocalTargetData.Get(0)->GetScriptStruct() &&
		LocalTargetData.Get(0)->GetScriptStruct()->IsChildOf(FIMGGameplayAbilityTargetData_SingleTargetHit::StaticStruct())
		? static_cast<const FIMGGameplayAbilityTargetData_SingleTargetHit*>(LocalTargetData.Get(0)) : nullptr;
	const int32 BatchId = FirstHit ? FirstHit->CartridgeID : INDEX_NONE;

	const double Now = World->GetTimeSeconds();
	const double PreviousLocalFireTime = NextLocalFireTime;
	const double PreviousServerFireTime = ServerNextAllowedFireTime;

	bool bRateAllowed = bValid;
	if (bValid)
	{
		if (bLocal)
		{
			// Accumulating cadence prevents frame-rate quantization from slowing automatic fire.
			NextLocalFireTime = (Now - NextLocalFireTime > FireIntervalSeconds)
				? (Now + FireIntervalSeconds)
				: (NextLocalFireTime + FireIntervalSeconds);
		}
		else if (bAuthority)
		{
			bRateAllowed = (Now + GetEffectiveServerJitterTolerance() >= ServerNextAllowedFireTime);
			if (bRateAllowed)
			{
				ServerNextAllowedFireTime = FMath::Max(ServerNextAllowedFireTime, Now) + FireIntervalSeconds;
			}
		}
	}

	const UIMGInventoryItemInstance* ItemBeforeCommit = GetAssociatedItem();
	const int32 ServerAmmoBeforeCommit = ItemBeforeCommit ? ItemBeforeCommit->GetStatTagStackCount(MagazineAmmoTag) : 0;

	const bool bCommitted = bValid && bRateAllowed && CommitAbility(SpecHandle, CurrentActorInfo, CurrentActivationInfo);
	if (!bCommitted && ShotGeneration == Generation)
	{
		NextLocalFireTime = PreviousLocalFireTime;
		ServerNextAllowedFireTime = PreviousServerFireTime;
	}

	if (bCommitted && bLocal)
	{
		if (!bAuthority)
		{
			LocalAmmoPrediction.RecordShot(ItemBeforeCommit, ServerAmmoBeforeCommit, Now);
		}
		if (IsValid(WeaponState))
		{
			TArray<FHitResult> Hits;
			Hits.Reserve(LocalTargetData.Num());
			for (int32 Index = 0; Index < LocalTargetData.Num(); ++Index)
			{
				Hits.Add(*LocalTargetData.Get(Index)->GetHitResult());
			}
			WeaponState->AddUnconfirmedServerSideHitMarkers(BatchId, Hits);
		}
		if (!bAuthority)
		{
			ASC->CallServerSetReplicatedTargetData(SpecHandle, PredictionKey, LocalTargetData, ApplicationTag, ASC->ScopedPredictionKey);
		}
	}

	if (bAuthority && IsValid(WeaponState))
	{
		WeaponState->ClientConfirmTargetData(BatchId, bCommitted, ReplacedHits);
	}

	if (!IsActive() || Generation != ShotGeneration)
	{
		return;
	}

	UIMGRangedWeaponInstance* Weapon = GetWeaponInstance();
	if (!bCommitted || !IsValid(Weapon))
	{
		EndAbility(CurrentSpecHandle, CurrentActorInfo, CurrentActivationInfo, true, true);
		return;
	}

	Weapon->UpdateFiringTime();
	Weapon->AddSpread();

	if (FireMontage && FMath::IsFinite(FireMontagePlayRate) && FireMontagePlayRate > 0.f)
	{
		ASC->PlayMontage(this, CurrentActivationInfo, FireMontage, FireMontagePlayRate);
	}
	if (!IsActive() || Generation != ShotGeneration)
	{
		return;
	}

	Weapon = GetWeaponInstance();
	if (!IsValid(Weapon))
	{
		EndAbility(CurrentSpecHandle, CurrentActorInfo, CurrentActivationInfo, true, true);
		return;
	}

	const APlayerController* LocalPC = Cast<APlayerController>(GetControllerFromActorInfo());
	if (LocalPC && LocalPC->IsLocalController())
	{
		if (UIMGCameraComponent* Camera = UIMGCameraComponent::FindCameraComponent(GetAvatarActorFromActorInfo()))
		{
			Camera->PlayCameraShake(Weapon->GetFireCameraShake(), Weapon->GetFireCameraShakeScale(), Weapon->GetFireCameraShakeFrequencyScale());
		}
	}

	if (IsActive() && Generation == ShotGeneration)
	{
		HandleTargetData(LocalTargetData);
	}
}

bool UIMGGameplayAbility_WeaponFire::ValidateTargetData(FGameplayAbilityTargetDataHandle& TargetData, TArray<uint8>& ReplacedHits) const
{
	const UIMGRangedWeaponInstance* Weapon = GetWeaponInstance();
	const AActor* Avatar = GetAvatarActorFromActorInfo();
	const UIMGInventoryItemInstance* Item = GetAssociatedItem();
	const UWorld* World = GetWorld();
	if (!Weapon || !Avatar || !World || !CurrentActorInfo || !Item ||
		!FMath::IsFinite(MaxTraceOriginDistance) || MaxTraceOriginDistance < 0.f ||
		!FMath::IsFinite(TraceRangeTolerance) || TraceRangeTolerance < 0.f ||
		!FMath::IsFinite(Weapon->GetMaxDamageRange()) || Weapon->GetMaxDamageRange() <= 0.f ||
		!FMath::IsFinite(Weapon->GetBulletTraceSweepRadius()) || Weapon->GetBulletTraceSweepRadius() < 0.f ||
		Weapon->GetBulletsPerCartridge() <= 0 || MaxTargetDataPerBullet <= 0 || TargetData.Num() == 0 ||
		TargetData.Num() > FMath::Min<int64>(MAX_uint8, int64(Weapon->GetBulletsPerCartridge()) * MaxTargetDataPerBullet))
	{
		return false;
	}

	const int32 ServerAmmo = Item->GetStatTagStackCount(MagazineAmmoTag);
	if (CurrentActorInfo->IsNetAuthority())
	{
		if (ServerAmmo < 1)
		{
			return false;
		}
	}
	else if (CurrentActorInfo->IsLocallyControlled())
	{
		if (LocalAmmoPrediction.ComputeEffectiveAmmo(Item, ServerAmmo, World->GetTimeSeconds()) < 1)
		{
			return false;
		}
	}

	FCollisionQueryParams QueryParams(SCENE_QUERY_STAT(WeaponDamageValidation), true, Avatar);
	QueryParams.bReturnPhysicalMaterial = true;
	TArray<AActor*> AttachedActors;
	Avatar->GetAttachedActors(AttachedActors, true, true);
	QueryParams.AddIgnoredActors(AttachedActors);

	TArray<FHitResult> LineHitsBuffer;
	TArray<FHitResult> SweepHitsBuffer;
	TMap<const AActor*, int32, TInlineSetAllocator<8>> TargetHitCounts;
	const int32 MaxHitsPerTarget = Weapon->GetBulletsPerCartridge();
	const float SweepRadius = Weapon->GetBulletTraceSweepRadius();
	const double MaxAllowedRange = double(Weapon->GetMaxDamageRange()) + TraceRangeTolerance;

	int32 BatchId = INDEX_NONE;
	for (int32 Index = 0; Index < TargetData.Num(); ++Index)
	{
		FGameplayAbilityTargetData* Data = TargetData.Get(Index);
		if (!Data || !Data->GetScriptStruct() || !Data->GetScriptStruct()->IsChildOf(FIMGGameplayAbilityTargetData_SingleTargetHit::StaticStruct()))
		{
			return false;
		}
		auto* SingleHit = static_cast<FIMGGameplayAbilityTargetData_SingleTargetHit*>(Data);
		SingleHit->bHitReplaced = false;
		if (Index == 0)
		{
			BatchId = SingleHit->CartridgeID;
		}
		if (SingleHit->CartridgeID != BatchId || BatchId < 0)
		{
			return false;
		}

		const FHitResult* Hit = SingleHit->GetHitResult();
		if (!Hit || Hit->TraceStart.ContainsNaN() || Hit->TraceEnd.ContainsNaN() || Hit->ImpactPoint.ContainsNaN() ||
			Hit->Location.ContainsNaN() || Hit->Normal.ContainsNaN() || Hit->ImpactNormal.ContainsNaN() ||
			!FMath::IsFinite(Hit->Time) || Hit->Time < 0.f || Hit->Time > 1.f ||
			FVector::Dist(Hit->TraceStart, Avatar->GetActorLocation()) > MaxTraceOriginDistance ||
			FVector::Dist(Hit->TraceStart, Hit->ImpactPoint) > MaxAllowedRange ||
			FVector::Dist(Hit->TraceStart, Hit->TraceEnd) > MaxAllowedRange)
		{
			return false;
		}

		if (!CurrentActorInfo->IsNetAuthority())
		{
			continue;
		}

		AActor* Target = ResolveAbilitySystemTarget(Hit->GetActor());
		if (!Target)
		{
			continue;
		}

		int32& CountForTarget = TargetHitCounts.FindOrAdd(Target);
		if (CountForTarget >= MaxHitsPerTarget ||
			IsTraceOriginBlockedByEnvironment(*World, *Avatar, Hit->TraceStart, Target, QueryParams))
		{
			MarkHitReplaced(*SingleHit, Index, ReplacedHits);
			continue;
		}

		FHitResult ServerHit;
		if (RevalidateTargetHitOnServer(*World, Hit->TraceStart, Hit->TraceEnd, SweepRadius, Target, QueryParams,
			LineHitsBuffer, SweepHitsBuffer, ServerHit))
		{
			SingleHit->HitResult = ServerHit;
			++CountForTarget;
		}
		else
		{
			// A valid shot still consumes ammo when one predicted pellet no longer hits its target.
			MarkHitReplaced(*SingleHit, Index, ReplacedHits);
		}
	}
	return true;
}

void UIMGGameplayAbility_WeaponFire::HandleTargetData(const FGameplayAbilityTargetDataHandle& TargetData)
{
	const uint32 Generation = ShotGeneration;
	const auto IsCurrentShot = [this, Generation]() { return IsActive() && ShotGeneration == Generation; };
	const UIMGRangedWeaponInstance* Weapon = GetWeaponInstance();
	const int32 MaxHitsPerTarget = Weapon ? FMath::Max(Weapon->GetBulletsPerCartridge(), 1) : 1;

	if (CurrentActorInfo->IsNetAuthority())
	{
		TMap<const AActor*, int32, TInlineSetAllocator<8>> DamagedTargetCounts;
		for (int32 Index = 0; Index < TargetData.Num(); ++Index)
		{
			const FGameplayAbilityTargetData* Data = TargetData.Get(Index);
			const FHitResult* Hit = Data ? Data->GetHitResult() : nullptr;
			AActor* HitActor = Hit ? Hit->GetActor() : nullptr;
			if (HitActor && UAbilitySystemBlueprintLibrary::GetAbilitySystemComponent(HitActor))
			{
				++DamagedTargetCounts.FindOrAdd(HitActor);
			}
		}

		ApplyGameplayEffectToTarget(CurrentSpecHandle, CurrentActorInfo, CurrentActivationInfo, TargetData, DamageEffect,
			GetAbilityLevel(CurrentSpecHandle, CurrentActorInfo));
		if (!IsCurrentShot())
		{
			return;
		}

		for (int32 Index = 0; Index < TargetData.Num(); ++Index)
		{
			const FGameplayAbilityTargetData* Data = TargetData.Get(Index);
			const FHitResult* Hit = Data ? Data->GetHitResult() : nullptr;
			AActor* HitActor = Hit ? Hit->GetActor() : nullptr;
			if (!HitActor || UAbilitySystemBlueprintLibrary::GetAbilitySystemComponent(HitActor))
			{
				continue;
			}

			AActor* ParentTarget = ResolveAbilitySystemTarget(HitActor->GetAttachParentActor());
			if (!ParentTarget)
			{
				continue;
			}

			int32& CountForParent = DamagedTargetCounts.FindOrAdd(ParentTarget);
			if (CountForParent >= MaxHitsPerTarget)
			{
				continue;
			}
			++CountForParent;

			FGameplayAbilityTargetDataHandle ParentData;
			FGameplayAbilityTargetData_ActorArray* ActorData = new FGameplayAbilityTargetData_ActorArray();
			ActorData->TargetActorArray.Add(ParentTarget);
			ParentData.Add(ActorData);

			FGameplayEffectSpecHandle DamageSpec = MakeOutgoingGameplayEffectSpec(DamageEffect,
				GetAbilityLevel(CurrentSpecHandle, CurrentActorInfo));
			if (DamageSpec.IsValid())
			{
				FGameplayEffectContextHandle Context = DamageSpec.Data->GetContext();
				Context.AddHitResult(*Hit, true);
				Context.AddOrigin(Hit->TraceStart);
				ApplyGameplayEffectSpecToTarget(CurrentSpecHandle, CurrentActorInfo, CurrentActivationInfo, DamageSpec, ParentData);
			}
			if (!IsCurrentShot())
			{
				return;
			}
		}
	}

	if (FireCueTag.IsValid())
	{
		if (AActor* Avatar = GetAvatarActorFromActorInfo())
		{
			FGameplayCueParameters CueParams;
			CueParams.Location = Avatar->GetActorLocation();
			CueParams.Instigator = Avatar;
			CueParams.EffectCauser = Avatar;
			CueParams.SourceObject = GetWeaponInstance();
			K2_ExecuteGameplayCueWithParams(FireCueTag, CueParams);
			if (!IsCurrentShot())
			{
				return;
			}
		}
	}

	if (ImpactCueTag.IsValid())
	{
		for (int32 Index = 0; Index < TargetData.Num(); ++Index)
		{
			const FGameplayAbilityTargetData* Data = TargetData.Get(Index);
			if (const FHitResult* Hit = Data ? Data->GetHitResult() : nullptr)
			{
				if (Hit->bBlockingHit)
				{
					K2_ExecuteGameplayCueWithParams(ImpactCueTag, UGameplayCueFunctionLibrary::MakeGameplayCueParametersFromHitResult(*Hit));
					if (!IsCurrentShot())
					{
						return;
					}
				}
			}
		}
	}

	// Instant atomic termination: on autonomous proxy this folds into FScopedServerAbilityRPCBatcher;
	// on authority it releases IsActive() immediately without holding a rate-limit timer.
	const bool bReplicateEnd = !CurrentActorInfo->IsNetAuthority() && CurrentActorInfo->IsLocallyControlled();
	EndAbility(CurrentSpecHandle, CurrentActorInfo, CurrentActivationInfo, bReplicateEnd, false);
}

void UIMGGameplayAbility_WeaponFire::HandleTargetDataTimeout()
{
	EndAbility(CurrentSpecHandle, CurrentActorInfo, CurrentActivationInfo, true, true);
}
