#pragma once

#include "AbilitySystem/Abilities/IMGGameplayAbility.h"
#include "Character/Traversal/IMGTraversalTypes.h"
#include "TimerManager.h"

#include "IMGGameplayAbility_ObstacleTraversal.generated.h"

class AIMGCharacter;
class UIMGTraversalComponent;
class UIMGCharacterMovementComponent;
class UIMGAbilitySystemComponent;
class UPrimitiveComponent;
struct FCharacterMoveResponseDataContainer;
struct FIMGTraversalTargetData;

/**
 * Single-montage obstacle traversal (Mantle, Hurdle, Vault).
 * Blueprint selects the action/montage via SelectTraversalAnimation; native code owns geometry,
 * local read-only preflight gating, authority revalidation and execution lifetime.
 */
UCLASS(Abstract, Blueprintable)
class IMAGINEGAME_API UIMGGameplayAbility_ObstacleTraversal : public UIMGGameplayAbility
{
	GENERATED_BODY()

public:
	UIMGGameplayAbility_ObstacleTraversal(const FObjectInitializer& ObjectInitializer);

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

	/** Use CHT and PoseMatch here. None/empty montage rejects this attempt. */
	UFUNCTION(BlueprintImplementableEvent, Category = "IMG|Traversal")
	FIMGTraversalAnimationSelection SelectTraversalAnimation(const FIMGTraversalCandidate& Candidate) const;

	/** Local geometry is ready; use this hook to forward notifications before CHT/PoseMatch selection. */
	UFUNCTION(BlueprintImplementableEvent, Category = "IMG|Traversal")
	void PreSelectTraversalAnimation(const FIMGTraversalCandidate& Candidate);

	/**
	 * Optional remote-client security whitelist. An empty array accepts any montage that passes the native
	 * geometry, action, timing and Motion Warping contract checks; a non-empty array enforces exact pairs.
	 */
	UPROPERTY(EditDefaultsOnly, Category = "IMG|Traversal|Networking", meta = (TitleProperty = "{Action}: {Montage}"))
	TArray<FIMGTraversalAllowedMontage> AllowedMontages;

	/** Minimum delay between failed local preflight scans (notably under WhileInputActive). Zero disables throttling. */
	UPROPERTY(EditDefaultsOnly, Category = "IMG|Traversal|Activation", meta = (ClampMin = "0", ForceUnits = "s"))
	float PreflightScanInterval = 0.05f;

	/** Minimum delay from local end; authority termination releases its gate without restarting this interval. */
	UPROPERTY(EditDefaultsOnly, Category = "IMG|Traversal|Activation", meta = (ClampMin = "0.01", ForceUnits = "s"))
	float RetryInterval = 0.25f;

	/** Releases a remote authority instance whose target data has not arrived. */
	UPROPERTY(EditDefaultsOnly, Category = "IMG|Traversal|Networking", meta = (ClampMin = "0.1", ForceUnits = "s"))
	float TargetDataTimeout = 2.f;

	/**
	 * Selects player detection/initiation rules, independently of activation timing and retries.
	 * Manual allows standing by default; Automatic requires movement intent and a fixed distance limit,
	 * with falling allowed by default. Character speed scales search length, not initiation acceptance.
	 * Server-controlled AI uses AI rules; remote player requests must match this source on the authority GA.
	 */
	UPROPERTY(EditDefaultsOnly, Category = "IMG|Traversal|Detection")
	EIMGTraversalRequestSource RequestSource = EIMGTraversalRequestSource::Manual;

	/** Optional graph hook for extra transition effects; core cleanup must remain native. */
	UFUNCTION(BlueprintImplementableEvent, Category = "IMG|Traversal")
	void OnTraversalStarted(const FIMGTraversalCandidate& Candidate, EIMGTraversalAction Action);

	UFUNCTION(BlueprintImplementableEvent, Category = "IMG|Traversal")
	void OnTraversalEnded(bool bCompleted);

private:
	/** Preflight result reused by the activation that immediately follows it in the same frame. */
	struct FPreflightCache
	{
		uint64 Frame = MAX_uint64;
		TWeakObjectPtr<const AActor> Avatar;
		FVector Location = FVector::ZeroVector;
		FQuat Rotation = FQuat::Identity;
		FVector Direction = FVector::ZeroVector;
		FVector Intent = FVector::ZeroVector;
		EIMGTraversalRequestSource Source = EIMGTraversalRequestSource::Manual;
		FIMGTraversalCandidate Candidate;

		void Reset()
		{
			*this = FPreflightCache();
		}
	};

	struct FTrackedObstacle
	{
		TWeakObjectPtr<UPrimitiveComponent> Component;
		FTransform PreviousTransform = FTransform::Identity;
	};

	bool ShouldLogTraversalEvent(bool bWarning) const;
	void WriteTraversalEvent(const TCHAR* Event, const FString& Detail, bool bWarning) const;
	template<typename DetailBuilder>
	void LogTraversalEvent(const TCHAR* Event, DetailBuilder&& BuildDetail, bool bWarning = false) const
	{
		if (ShouldLogTraversalEvent(bWarning))
		{
			WriteTraversalEvent(Event, BuildDetail(), bWarning);
		}
	}

	bool ConsumePreflightCache(const AIMGCharacter& Character, EIMGTraversalRequestSource Source,
	    const FVector& SearchDirection, const FVector& Intent, FIMGTraversalCandidate& OutCandidate) const;
	void OnTargetDataReady(const FGameplayAbilityTargetDataHandle& Data, FGameplayTag ApplicationTag);
	bool ResolveTraversalRequest(const FIMGTraversalTargetData& Request, bool bRemoteRequest,
	    FIMGTraversalCandidate& OutCandidate, FIMGTraversalAnimationSelection& OutSelection) const;
	bool StartTraversalExecution(FIMGTraversalCandidate& Candidate, const FIMGTraversalAnimationSelection& Selection,
	    const FVector& MovementIntent, bool bRemoteRequest);
	bool IsTraversalExecutionValid() const;
	void TrackActiveTargets(const FIMGTraversalCandidate& Candidate, const TArray<FIMGTraversalWarpTarget>& WarpTargets);
	void OnTargetDataCancelled();
	void SendPendingTargetDataCancellation();
	void CancelPendingTargetData();
	bool IsSelectionValid(const AIMGCharacter& Character, const UIMGTraversalComponent& Traversal,
	    const FIMGTraversalAnimationSelection& Selection, const FIMGTraversalCandidate& Candidate,
	    const FVector& MovementIntent, bool bRemoteRequest) const;
	bool PrepareWarpTargets(AIMGCharacter& Character, const UIMGTraversalComponent& Traversal,
	    FIMGTraversalCandidate& Candidate, const FIMGTraversalAnimationSelection& Selection,
	    TArray<FIMGTraversalWarpTarget>& OutTargets, float& OutGroundHandoffTime) const;
	void CheckActiveTarget();
	/** Abnormal exits (death, lost support, carrier motion) end as cancelled, like the other failure paths. */
	void AbortTraversal(const TCHAR* Reason);

	void OnTargetDataTimedOut();
	void OnTraversalUnavailable();
	void OnGroundHandoffFailed();
	void OnGroundHandoffSucceeded();
	void OnGroundExitLeftGround();
	void FilterClientCorrection(const FCharacterMoveResponseDataContainer& Response, bool& bDiscardCorrection);
	void RegisterCorrectionFilter();
	void ClearCorrectionFilter();
	void OnNetworkTermination(FGameplayAbilitySpecHandle Handle, int16 PredictionKey, bool bRejected);
	void ClearNetworkTracking();
	void DelayLocalRetry();

	UFUNCTION()
	void OnMontageCompleted();

	UFUNCTION()
	void OnMontageInterrupted();

	UFUNCTION()
	void OnMontageCancelled();

	void HandleMontageStopped(const TCHAR* Event, const TCHAR* Reason);

	// Delegates & timers
	FDelegateHandle TargetDataDelegateHandle;
	FDelegateHandle TargetDataCancelledDelegateHandle;
	FDelegateHandle CorrectionFilterHandle;
	FDelegateHandle TraversalUnavailableHandle;
	FDelegateHandle GroundHandoffFailedHandle;
	FDelegateHandle GroundHandoffSucceededHandle;
	FDelegateHandle GroundExitLeftGroundHandle;
	FDelegateHandle NetworkTerminationHandle;
	FTimerHandle TargetCheckTimer;

	// Preflight cache & scan throttling (local only, cleared immediately on consume or exit)
	mutable FPreflightCache PreflightCache;
	mutable double NextPreflightScanTime = 0.0;

	// Autonomous prediction & authority termination tracking
	TWeakObjectPtr<UIMGCharacterMovementComponent> FilteredMovement;
	TWeakObjectPtr<UIMGAbilitySystemComponent> NetworkASC;
	TWeakObjectPtr<AActor> NetworkRequestAvatar;
	// Retained through local EndAbility until the matching authority termination arrives.
	FGameplayAbilitySpecHandle PendingAuthoritySpec;
	int16 PendingAuthorityPredictionKey = 0;
	double NextLocalRetryTime = 0.0;
	double CorrectionFilterStartTime = 0.0;
	TArray<float> PreTraversalMoveTimeStamps;

	// Active execution state
	FIMGTraversalCandidate LocalCandidate;
	TWeakObjectPtr<UIMGTraversalComponent> ActiveComponent;
	uint32 ActiveExecutionId = 0;
	TArray<FTrackedObstacle> TrackedObstacles;
	float PreviousTargetCheckTime = 0.f;
	uint32 TrackedTargetsRevision = 0;
	// Do not reuse this per-actor instance while a previous activation/request is still unwinding.
	bool bProcessingTraversalRequest = false;
	bool bLocalRequest = false;
	bool bTraversalStarted = false;
	bool bMontageCompleted = false;
	// These persist through EndAbility until the next activation because montage startup can end synchronously.
	bool bTargetDataSent = false;
	bool bTargetDataCancellationSent = false;
};
