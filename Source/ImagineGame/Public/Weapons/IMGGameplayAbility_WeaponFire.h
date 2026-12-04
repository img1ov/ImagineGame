#pragma once

#include "Weapons/IMGGameplayAbility_RangedWeapon.h"
#include "TimerManager.h"
#include "IMGGameplayAbility_WeaponFire.generated.h"

class UGameplayEffect;
class UAnimMontage;
class UIMGInventoryItemInstance;

UCLASS()
class IMAGINEGAME_API UIMGGameplayAbility_WeaponFire : public UIMGGameplayAbility_RangedWeapon
{
	GENERATED_BODY()

public:
	UIMGGameplayAbility_WeaponFire(const FObjectInitializer& ObjectInitializer = FObjectInitializer::Get());

protected:
	virtual bool CanActivateAbility(const FGameplayAbilitySpecHandle Handle, const FGameplayAbilityActorInfo* ActorInfo,
		const FGameplayTagContainer* SourceTags = nullptr, const FGameplayTagContainer* TargetTags = nullptr,
		FGameplayTagContainer* OptionalRelevantTags = nullptr) const override;
	virtual void ActivateAbility(const FGameplayAbilitySpecHandle Handle, const FGameplayAbilityActorInfo* ActorInfo,
		const FGameplayAbilityActivationInfo ActivationInfo, const FGameplayEventData* TriggerEventData) override;
	virtual void EndAbility(const FGameplayAbilitySpecHandle Handle, const FGameplayAbilityActorInfo* ActorInfo,
		const FGameplayAbilityActivationInfo ActivationInfo, bool bReplicateEndAbility, bool bWasCancelled) override;
	virtual void OnRemoveAbility(const FGameplayAbilityActorInfo* ActorInfo, const FGameplayAbilitySpec& Spec) override;
	virtual void OnPawnAvatarSet() override;
	virtual void ApplyCost(const FGameplayAbilitySpecHandle Handle, const FGameplayAbilityActorInfo* ActorInfo,
		const FGameplayAbilityActivationInfo ActivationInfo) const override;

	bool ValidateTargetData(FGameplayAbilityTargetDataHandle& TargetData, TArray<uint8>& ReplacedHits) const;
	void HandleTargetData(const FGameplayAbilityTargetDataHandle& TargetData);
	void OnTargetDataReady(const FGameplayAbilityTargetDataHandle& TargetData, FGameplayTag ApplicationTag);
	void StartTargeting();

	UPROPERTY(EditDefaultsOnly, Category = "Weapon|Ammo")
	FGameplayTag MagazineAmmoTag;

	UPROPERTY(EditDefaultsOnly, Category = "Weapon|Damage")
	TSubclassOf<UGameplayEffect> DamageEffect;

	UPROPERTY(EditDefaultsOnly, Category = "Weapon|Timing", meta = (ClampMin = "0.01"))
	float FireIntervalSeconds = 0.1f;

	// Server-side GCRA burst jitter window (seconds); clamped at runtime to [0, FireIntervalSeconds * 0.8].
	UPROPERTY(EditDefaultsOnly, Category = "Weapon|Validation", meta = (ClampMin = "0.0"))
	float ServerFireJitterTolerance = 0.06f;

	UPROPERTY(EditDefaultsOnly, Category = "Weapon|Validation", meta = (ClampMin = "0.0"))
	float MaxTraceOriginDistance = 350.0f;

	UPROPERTY(EditDefaultsOnly, Category = "Weapon|Validation", meta = (ClampMin = "0.0"))
	float TraceRangeTolerance = 350.0f;

	UPROPERTY(EditDefaultsOnly, Category = "Weapon|Validation", meta = (ClampMin = "1"))
	int32 MaxTargetDataPerBullet = 8;

	UPROPERTY(EditDefaultsOnly, Category = "Weapon|Animation")
	TObjectPtr<UAnimMontage> FireMontage;

	UPROPERTY(EditDefaultsOnly, Category = "Weapon|Animation", meta = (ClampMin = "0.01"))
	float FireMontagePlayRate = 1.0f;

	UPROPERTY(EditDefaultsOnly, Category = "Weapon|Effects")
	FGameplayTag FireCueTag;

	UPROPERTY(EditDefaultsOnly, Category = "Weapon|Effects")
	FGameplayTag ImpactCueTag;

private:
	struct FLocalAmmoPredictionState
	{
		TWeakObjectPtr<const UIMGInventoryItemInstance> ObservedItem;
		int32 ObservedServerAmmo = INDEX_NONE;
		TArray<double, TInlineAllocator<8>> PendingDeductionExpireTimes;

		void Reset();
		void SyncWithServerAmmo(const UIMGInventoryItemInstance* Item, int32 ServerAmmo, double Now);
		void RecordShot(const UIMGInventoryItemInstance* Item, int32 ServerAmmo, double Now);
		int32 ComputeEffectiveAmmo(const UIMGInventoryItemInstance* Item, int32 ServerAmmo, double Now) const;
	};

	void HandleTargetDataTimeout();
	void ResetRuntimeTimingState();
	float GetEffectiveServerJitterTolerance() const;

	// Remote-authority fallback timeout when non-batched target data is delayed or lost.
	FTimerHandle TargetDataTimeoutHandle;
	FDelegateHandle TargetDataDelegateHandle;

	// Fire-rate pacing & client-side ammo prediction.
	double NextLocalFireTime = -1.0e10;
	double ServerNextAllowedFireTime = -1.0e10;
	FLocalAmmoPredictionState LocalAmmoPrediction;

	// Activation generation & re-entrancy guards.
	uint32 ShotGeneration = 0;
	bool bTargetDataHandled = false;
};
