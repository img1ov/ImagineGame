#pragma once

#include "AbilitySystem/Abilities/IMGGameplayAbility.h"
#include "Abilities/GameplayAbilityTargetTypes.h"
#include "Character/Ragdoll/IMGRagdollTypes.h"
#include "Engine/TimerHandle.h"
#include "IMGGameplayAbility_Ragdoll.generated.h"

class UIMGRagdollComponent;
class UIMGCharacterMovementComponent;
class UIMGHealthComponent;
class UAbilityTask_PlayMontageAndWait;
class UAnimInstance;
class USkeletalMesh;
class UPhysicsAsset;

/** A client suggestion tied to the current GAS activation, impact and accepted movement sample. */
USTRUCT()
struct FRagdollRecoveryTargetData : public FGameplayAbilityTargetData
{
	GENERATED_BODY()

	UPROPERTY()
	uint16 Session = 0;
	UPROPERTY()
	uint32 Attempt = 0;
	UPROPERTY()
	uint32 ImpactRevision = 0;
	UPROPERTY()
	uint32 BodyReferenceSequence = 0;
	UPROPERTY()
	double SampleServerTime = 0.0;
	UPROPERTY()
	float StableSeconds = 0.f;
	UPROPERTY()
	FVector_NetQuantize10 LinearVelocity = FVector::ZeroVector;
	UPROPERTY()
	FVector_NetQuantize10 AngularVelocityRadians = FVector::ZeroVector;
	UPROPERTY()
	FRagdollRecoverySelection Selection;

	bool NetSerialize(FArchive& Ar, UPackageMap* Map, bool& bOutSuccess);
	virtual UScriptStruct* GetScriptStruct() const override { return StaticStruct(); }
};

template<> struct TStructOpsTypeTraits<FRagdollRecoveryTargetData> : TStructOpsTypeTraitsBase2<FRagdollRecoveryTargetData>
{
	enum { WithNetSerializer = true };
};

/** Server-initiated ragdoll action. Body mechanics, pose handoff and CMC movement remain in their existing owners. */
UCLASS(Blueprintable)
class IMAGINEGAME_API UIMGGameplayAbility_Ragdoll : public UIMGGameplayAbility
{
	GENERATED_BODY()

public:
	UIMGGameplayAbility_Ragdoll(const FObjectInitializer& ObjectInitializer);

protected:
	virtual bool ShouldAbilityRespondToEvent(const FGameplayAbilityActorInfo* ActorInfo, const FGameplayEventData* Payload) const override;
	virtual bool CanActivateAbility(FGameplayAbilitySpecHandle Handle, const FGameplayAbilityActorInfo* ActorInfo,
		const FGameplayTagContainer* SourceTags = nullptr, const FGameplayTagContainer* TargetTags = nullptr,
		FGameplayTagContainer* OptionalRelevantTags = nullptr) const override;
	virtual void ActivateAbility(FGameplayAbilitySpecHandle Handle, const FGameplayAbilityActorInfo* ActorInfo,
		FGameplayAbilityActivationInfo ActivationInfo, const FGameplayEventData* TriggerEventData) override;
	virtual void EndAbility(FGameplayAbilitySpecHandle Handle, const FGameplayAbilityActorInfo* ActorInfo,
		FGameplayAbilityActivationInfo ActivationInfo, bool bReplicateEndAbility, bool bWasCancelled) override;
	virtual void OnPawnAvatarSet() override;
	virtual void OnRemoveAbility(const FGameplayAbilityActorInfo* ActorInfo, const FGameplayAbilitySpec& Spec) override;

	UFUNCTION(BlueprintImplementableEvent, Category = "IMG|Ragdoll")
	void PreSelectRecoveryAnimation(const FRagdollRecoveryContext& Context);
	/** Single selection source, including CHT/PoseMatch. Empty native output uses the configured no-montage fallback. */
	UFUNCTION(BlueprintNativeEvent, Category = "IMG|Ragdoll")
	FRagdollRecoverySelection SelectRecoveryAnimation(const FRagdollRecoveryContext& Context) const;
	virtual FRagdollRecoverySelection SelectRecoveryAnimation_Implementation(const FRagdollRecoveryContext& Context) const;

	UPROPERTY(EditDefaultsOnly, Category = "IMG|Ragdoll|Recovery", meta = (ClampMin = "0", ForceUnits = "s"))
	float MinimumRagdollTime = 0.5f;
	UPROPERTY(EditDefaultsOnly, Category = "IMG|Ragdoll|Recovery", meta = (ClampMin = "0.01", ForceUnits = "s"))
	float RequiredStableTime = 0.25f;
	UPROPERTY(EditDefaultsOnly, Category = "IMG|Ragdoll|Recovery", meta = (ClampMin = "0", ForceUnits = "cm/s"))
	float MaxStableLinearSpeed = 40.f;
	UPROPERTY(EditDefaultsOnly, Category = "IMG|Ragdoll|Recovery", meta = (ClampMin = "0"))
	float MaxStableAngularSpeedRadians = 1.f;
	UPROPERTY(EditDefaultsOnly, Category = "IMG|Ragdoll|Recovery", meta = (ClampMin = "0.01", ForceUnits = "s"))
	float CheckInterval = 0.05f;
	UPROPERTY(EditDefaultsOnly, Category = "IMG|Ragdoll|Recovery", meta = (ClampMin = "0.01", ForceUnits = "s"))
	float SelectionRetryInterval = 0.25f;
	UPROPERTY(EditDefaultsOnly, Category = "IMG|Ragdoll|Recovery", meta = (ClampMin = "0.1", ForceUnits = "s"))
	float MaxRagdollTime = 15.f;
	/** Delay after MinimumRagdollTime before relaxing settling thresholds so jittering bodies still stand up gracefully. Zero disables relaxation. */
	UPROPERTY(EditDefaultsOnly, Category = "IMG|Ragdoll|Recovery", meta = (ClampMin = "0", ForceUnits = "s"))
	float SoftRecoveryDelay = 3.5f;
	/** Maximum linear/angular settling threshold multiplier reached near MaxRagdollTime. */
	UPROPERTY(EditDefaultsOnly, Category = "IMG|Ragdoll|Recovery", meta = (ClampMin = "1.0"))
	float SoftRecoverySpeedMultiplier = 2.5f;
	/** Minimum continuous stable duration required at peak soft-recovery relaxation. */
	UPROPERTY(EditDefaultsOnly, Category = "IMG|Ragdoll|Recovery", meta = (ClampMin = "0.01", ForceUnits = "s"))
	float MinSoftStableTime = 0.1f;
	UPROPERTY(EditDefaultsOnly, Category = "IMG|Ragdoll|Recovery", meta = (ClampMin = "0.1", ForceUnits = "s"))
	float RecoveryStartTimeout = 2.f;
	/** Return movement control as the get-up montage enters BlendOut instead of holding input through the full tail. */
	UPROPERTY(EditDefaultsOnly, Category = "IMG|Ragdoll|Recovery")
	bool bCompleteOnMontageBlendOut = true;
	/** Test fallback still uses authority placement and normal lifecycle completion. */
	UPROPERTY(EditDefaultsOnly, Category = "IMG|Ragdoll|Recovery")
	bool bAllowRecoveryWithoutMontage = true;
	UPROPERTY(EditDefaultsOnly, Category = "IMG|Ragdoll|Entry")
	FVector AdditionalVelocity = FVector::ZeroVector;

private:
	enum class EActionStage : uint8 { Entering, Settling, SelectingRecovery, Recovering, Ending };
	struct FActionState
	{
		TWeakObjectPtr<UIMGRagdollComponent> Body;
		TWeakObjectPtr<UIMGCharacterMovementComponent> Movement;
		TWeakObjectPtr<UIMGHealthComponent> Health;
		TWeakObjectPtr<UIMGAbilitySystemComponent> ASC;
		TWeakObjectPtr<AActor> Avatar;
		TWeakObjectPtr<UAnimMontage> ActiveRecoveryMontage;
		FGameplayAbilitySpecHandle Spec;
		FPredictionKey ActivationKey;
		EActionStage Stage = EActionStage::Entering;
		uint16 Session = 0;
		uint32 ImpactRevision = 0;
		uint32 NextAttempt = 0;
		uint32 LastRemoteAttempt = 0;
		uint32 PlayingAttempt = 0;
		uint64 CompletionFrame = MAX_uint64;
		double ActivatedTime = 0.0;
		double LastActivityTime = 0.0;
		double PreviousCheckTime = 0.0;
		double NextSelectionTime = 0.0;
		double PredictionDeadline = 0.0;
		double RecoveryDeadline = 0.0;
		double AuthorityEndDeadline = 0.0;
		double StableStartTime = -1.0;
		FName RecoveryWaitReason = NAME_None;
		uint8 UnstableGraceTicks = 0;
		bool bPredictedRecovery = false;
		bool bMontageStopPending = false;
		bool bTransferred = false;
		bool bCompleted = false;
		bool bMontageFinished = false;
		bool bBodyFailedDuringEntry = false;
		bool bAwaitingAuthorityEnd = false;

		void Reset() { *this = FActionState(); }
	};
	bool IsActionCurrent(uint16 ExpectedSession = 0) const;
	bool IsDeathHandoff() const;
	bool AreSettingsValid() const;
	void GetEffectiveStableLimits(double ServerNow, double EarliestServerTime,
		float& OutMaxLinearSpeed, float& OutMaxAngularSpeedRadians, float& OutRequiredStableTime) const;
	bool TryEmergencyFallbackRecovery();
	void CheckRagdoll();
	void TickAwaitingAuthorityEnd(double Now);
	void TickEntering(const FRagdollRecoveryRepState& Approval, double Now);
	void HandleApprovalRetired(const FRagdollRecoveryRepState& Approval);
	void CheckSettling();
	bool UpdateSettlingStability(double Now, const FVector& Linear, const FVector& Angular,
		float EffectiveMaxLinear, float EffectiveMaxAngular, float EffectiveRequiredStable, float& OutStableSeconds);
	void SubmitPredictedRecovery(const FRagdollRecoveryTargetData& Request);
	void CheckRecovery();
	void ReconcilePredictedRecovery(const FRagdollRecoveryRepState& Approval, double Now);
	void RollbackPredictedRecovery(const TCHAR* Reason);
	bool BuildRecoveryRequest(FRagdollRecoveryTargetData& OutRequest, float StableSeconds);
	bool ValidateRecoveryRequest(const FRagdollRecoveryTargetData& Request, bool bRemote,
		bool& bOutSkipMontage, FVector& OutBodyLocalOffset);
	bool ResolveRecoveryRequest(const FRagdollRecoveryTargetData& Request, bool bRemote);
	void StartRecoveryMontage();
	bool LaunchRecoveryMontage(uint16 Session, uint32 Attempt, const FRagdollRecoverySelection& Selection,
		float StartPosition, float Remaining, double Elapsed, bool bAuthority, bool bPredicted);
	void ClearMontageTaskBindings(bool bEndTask);
	void StopActiveRecoveryMontage(bool bImmediate = false);
	void SetRecoveryWaitReason(FName Reason);
	void WaitForAuthorityEnd();
	void AbortAction(const TCHAR* Reason);
	void PublishDebugSnapshot(
		float StableSeconds = 0.f,
		float EffectiveMaxLinear = 0.f,
		float EffectiveMaxAngular = 0.f,
		float EffectiveRequiredStable = 0.f) const;
	void OnRecoveryTargetData(const FGameplayAbilityTargetDataHandle& Data, FGameplayTag ApplicationTag);
	void OnRecoveryTargetDataCancelled();
	void OnImpact(FGameplayTag Tag, const FGameplayEventData* Payload);
	void HandleRecoveryApprovalUpdated();
	void RemoveActionBindings();
	UFUNCTION()
	void HandleBodySessionEvent(int32 Session);
	UFUNCTION()
	void HandleBodyEnded(int32 Session, ERagdollEndReason Reason);
	UFUNCTION()
	void HandleBodyUnavailable(int32 Session, ERagdollBodyIssue Issue);
	UFUNCTION()
	void OnRecoveryCompleted();
	UFUNCTION()
	void OnRecoveryInterrupted();
	UFUNCTION()
	void OnRecoveryCancelled();

	FActionState Action;
	FTimerHandle CheckTimer;
	FTimerHandle CompletionTimer;
	FDelegateHandle TargetDataHandle;
	FDelegateHandle TargetCancelledHandle;
	FDelegateHandle ImpactHandle;
	FDelegateHandle RecoveryApprovalHandle;
	UPROPERTY(Transient)
	TObjectPtr<UAbilityTask_PlayMontageAndWait> MontageTask = nullptr;
	bool bProcessingAction = false;
};
