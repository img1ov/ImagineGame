#include "Weapons/IMGGameplayAbility_WeaponFire.h"

#include "AbilitySystemBlueprintLibrary.h"
#include "AbilitySystemComponent.h"
#include "AbilitySystem/IMGGameplayAbilityTargetData_SingleTargetHit.h"
#include "Abilities/GameplayAbilityTargetTypes.h"
#include "Abilities/Tasks/AbilityTask_PlayMontageAndWait.h"
#include "Engine/World.h"
#include "GameFramework/Controller.h"
#include "GameFramework/PlayerController.h"
#include "GameplayCueFunctionLibrary.h"
#include "Inventory/IMGInventoryItemInstance.h"
#include "Physics/IMGCollisionChannels.h"
#include "TimerManager.h"
#include "Weapons/IMGWeaponStateComponent.h"
#include "Weapons/IMGRangedWeaponInstance.h"
#include "Camera/IMGCameraComponent.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(IMGGameplayAbility_WeaponFire)

namespace
{
	constexpr float TargetDataTimeoutSeconds = 5.f;
}

UIMGGameplayAbility_WeaponFire::UIMGGameplayAbility_WeaponFire(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	bServerRespectsRemoteAbilityCancellation = false;
}

bool UIMGGameplayAbility_WeaponFire::CanActivateAbility(const FGameplayAbilitySpecHandle Handle, const FGameplayAbilityActorInfo* ActorInfo,
	const FGameplayTagContainer* SourceTags, const FGameplayTagContainer* TargetTags, FGameplayTagContainer* OptionalRelevantTags) const
{
	if (!Super::CanActivateAbility(Handle, ActorInfo, SourceTags, TargetTags, OptionalRelevantTags) ||
		!MagazineAmmoTag.IsValid() || !DamageEffect || !ActorInfo || !ActorInfo->AvatarActor.IsValid())
	{
		return false;
	}

	const UIMGInventoryItemInstance* Item = GetAssociatedItem();
	if (!Item || Item->GetStatTagStackCount(MagazineAmmoTag) < 1)
	{
		return false;
	}

	const UWorld* World = ActorInfo->AvatarActor->GetWorld();
	return World && FMath::IsFinite(FireIntervalSeconds) && FireIntervalSeconds > 0.f &&
		World->GetTimeSeconds() - LastShotTime >= FireIntervalSeconds;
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
		GetWorld()->GetTimerManager().SetTimer(FireTimerHandle, this, &ThisClass::FinishShot, TargetDataTimeoutSeconds);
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
		World->GetTimerManager().ClearTimer(FireTimerHandle);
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
	const bool bAuthority = CurrentActorInfo->IsNetAuthority();
	const bool bLocal = CurrentActorInfo->IsLocallyControlled();
	AController* Controller = GetControllerFromActorInfo();
	UIMGWeaponStateComponent* WeaponState = Controller ? Controller->FindComponentByClass<UIMGWeaponStateComponent>() : nullptr;
	FGameplayAbilityTargetDataHandle LocalTargetData(TargetData);
	ASC->ConsumeClientReplicatedTargetData(SpecHandle, PredictionKey);
	FScopedPredictionWindow PredictionWindow(ASC);
	TArray<uint8> ReplacedHits;
	const bool bValid = ValidateTargetData(LocalTargetData, ReplacedHits);
	const auto* FirstHit = LocalTargetData.Num() > 0 && LocalTargetData.Get(0) && LocalTargetData.Get(0)->GetScriptStruct() &&
		LocalTargetData.Get(0)->GetScriptStruct()->IsChildOf(FIMGGameplayAbilityTargetData_SingleTargetHit::StaticStruct())
		? static_cast<const FIMGGameplayAbilityTargetData_SingleTargetHit*>(LocalTargetData.Get(0)) : nullptr;
	const int32 BatchId = FirstHit ? FirstHit->CartridgeID : INDEX_NONE;
	if (bValid && bLocal && WeaponState)
	{
		TArray<FHitResult> Hits;
		Hits.Reserve(LocalTargetData.Num());
		for (int32 Index = 0; Index < LocalTargetData.Num(); ++Index)
		{
			Hits.Add(*LocalTargetData.Get(Index)->GetHitResult());
		}
		WeaponState->AddUnconfirmedServerSideHitMarkers(BatchId, Hits);
	}
	if (bValid && bLocal && !bAuthority)
	{
		ASC->CallServerSetReplicatedTargetData(SpecHandle, PredictionKey, LocalTargetData, ApplicationTag, ASC->ScopedPredictionKey);
	}
	const double PreviousShotTime = LastShotTime;
	if (bValid)
	{
		LastShotTime = GetWorld()->GetTimeSeconds();
	}
	const bool bCommitted = bValid && CommitAbility(SpecHandle, CurrentActorInfo, CurrentActivationInfo);
	if (!bCommitted && ShotGeneration == Generation)
	{
		LastShotTime = PreviousShotTime;
	}
	if (IsValid(WeaponState) && (bAuthority || !bCommitted))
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
		UAbilityTask_PlayMontageAndWait* MontageTask = UAbilityTask_PlayMontageAndWait::CreatePlayMontageAndWaitProxy(
			this, NAME_None, FireMontage, FireMontagePlayRate, NAME_None, false);
		MontageTask->ReadyForActivation();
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
	if (!Weapon || !Avatar || !GetWorld() || !CurrentActorInfo || !Item || Item->GetStatTagStackCount(MagazineAmmoTag) < 1 ||
		!FMath::IsFinite(MaxTraceOriginDistance) || MaxTraceOriginDistance < 0.f ||
		!FMath::IsFinite(TraceRangeTolerance) || TraceRangeTolerance < 0.f ||
		!FMath::IsFinite(Weapon->GetMaxDamageRange()) || Weapon->GetMaxDamageRange() <= 0.f ||
		!FMath::IsFinite(Weapon->GetBulletTraceSweepRadius()) || Weapon->GetBulletTraceSweepRadius() < 0.f ||
		Weapon->GetBulletsPerCartridge() <= 0 || MaxTargetDataPerBullet <= 0 || TargetData.Num() == 0 ||
		TargetData.Num() > FMath::Min<int64>(MAX_uint8, int64(Weapon->GetBulletsPerCartridge()) * MaxTargetDataPerBullet))
	{
		return false;
	}

	FCollisionQueryParams QueryParams(SCENE_QUERY_STAT(WeaponDamageValidation), true, Avatar);
	QueryParams.bReturnPhysicalMaterial = true;
	TArray<AActor*> AttachedActors;
	Avatar->GetAttachedActors(AttachedActors, true, true);
	QueryParams.AddIgnoredActors(AttachedActors);
	TArray<FHitResult> ServerHits;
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
			FVector::Dist(Hit->TraceStart, Hit->ImpactPoint) > double(Weapon->GetMaxDamageRange()) + TraceRangeTolerance ||
			FVector::Dist(Hit->TraceStart, Hit->TraceEnd) > double(Weapon->GetMaxDamageRange()) + TraceRangeTolerance)
		{
			return false;
		}

		if (!CurrentActorInfo->IsNetAuthority())
		{
			continue;
		}
		AActor* Target = Hit->GetActor();
		while (Target && !UAbilitySystemBlueprintLibrary::GetAbilitySystemComponent(Target))
		{
			Target = Target->GetAttachParentActor();
		}
		if (!Target)
		{
			continue;
		}

		ServerHits.Reset();
		const float SweepRadius = Weapon->GetBulletTraceSweepRadius();
		if (SweepRadius > 0.0f)
		{
			GetWorld()->SweepMultiByChannel(ServerHits, Hit->TraceStart, Hit->TraceEnd, FQuat::Identity,
				IMG_TraceChannel_Weapon, FCollisionShape::MakeSphere(SweepRadius), QueryParams);
		}
		else
		{
			GetWorld()->LineTraceMultiByChannel(ServerHits, Hit->TraceStart, Hit->TraceEnd, IMG_TraceChannel_Weapon, QueryParams);
		}
		bool bHitTarget = false;
		for (const FHitResult& ServerHit : ServerHits)
		{
			for (AActor* HitActor = ServerHit.GetActor(); HitActor; HitActor = HitActor->GetAttachParentActor())
			{
				if (HitActor == Target)
				{
					SingleHit->HitResult = ServerHit;
					bHitTarget = true;
					break;
				}
			}
			if (bHitTarget || ServerHit.bBlockingHit)
			{
				break;
			}
		}
		if (!bHitTarget)
		{
			// A valid shot still consumes ammo when one predicted pellet no longer hits its target.
			const FVector TraceStart = Hit->TraceStart;
			const FVector TraceEnd = Hit->TraceEnd;
			SingleHit->HitResult = FHitResult(TraceStart, TraceEnd);
			SingleHit->HitResult.Location = TraceEnd;
			SingleHit->HitResult.ImpactPoint = TraceEnd;
			SingleHit->bHitReplaced = true;
			ReplacedHits.Add(static_cast<uint8>(Index));
		}
	}
	return true;
}

void UIMGGameplayAbility_WeaponFire::HandleTargetData(const FGameplayAbilityTargetDataHandle& TargetData)
{
	const uint32 Generation = ShotGeneration;
	const auto IsCurrentShot = [this, Generation]() { return IsActive() && ShotGeneration == Generation; };
	if (CurrentActorInfo->IsNetAuthority())
	{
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
			for (AActor* Parent = HitActor->GetAttachParentActor(); Parent; Parent = Parent->GetAttachParentActor())
			{
				if (UAbilitySystemBlueprintLibrary::GetAbilitySystemComponent(Parent))
				{
					FGameplayAbilityTargetDataHandle ParentData;
					FGameplayAbilityTargetData_ActorArray* ActorData = new FGameplayAbilityTargetData_ActorArray();
					ActorData->TargetActorArray.Add(Parent);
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
					break;
				}
			}
		}
	}

	if (FireCueTag.IsValid())
	{
		FGameplayCueParameters CueParams;
		CueParams.Location = GetAvatarActorFromActorInfo()->GetActorLocation();
		CueParams.Instigator = GetAvatarActorFromActorInfo();
		CueParams.EffectCauser = GetAvatarActorFromActorInfo();
		CueParams.SourceObject = GetWeaponInstance();
		K2_ExecuteGameplayCueWithParams(FireCueTag, CueParams);
		if (!IsCurrentShot())
		{
			return;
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

	GetWorld()->GetTimerManager().SetTimer(FireTimerHandle, this, &ThisClass::FinishShot, FMath::Max(FireIntervalSeconds, 0.01f));
}

void UIMGGameplayAbility_WeaponFire::FinishShot()
{
	EndAbility(CurrentSpecHandle, CurrentActorInfo, CurrentActivationInfo, true, !bTargetDataHandled);
}
