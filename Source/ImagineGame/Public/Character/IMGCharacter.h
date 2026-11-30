
#pragma once

#include "ModularCharacter.h"
#include "Components/SkeletalMeshComponent.h"
#include "AbilitySystemInterface.h"
#include "GameplayCueInterface.h"
#include "GameplayTagAssetInterface.h"
#include "Teams/IMGTeamAgentInterface.h"
#include "Character/IMGStance.h"

#include "IMGCharacter.generated.h"

#define UE_API IMAGINEGAME_API

class UIMGCharacterMovementComponent;
class UIMGCameraComponent;
class AIMGPlayerState;
class AIMGPlayerController;
class UIMGPawnData;
class UIMGHealthComponent;
class UIMGPawnExtensionComponent;
class UIMGAbilitySystemComponent;
struct FFrame;
struct FGameplayTag;
struct FGameplayTagContainer;

/** Character-owned target frame; per-body simulation does not own this component's movement. */
UCLASS(MinimalAPI)
class UIMGCharacterMeshComponent : public USkeletalMeshComponent
{
	GENERATED_BODY()

public:
	/** Publish the existing pose in a new component frame without evaluating animation or moving bodies. */
	UE_API void RebaseFinalizedPose(const FTransform& PreviousComponentTransform, const FPoseSnapshot* Snapshot = nullptr);

protected:
	UE_API virtual bool MoveComponentImpl(const FVector& Delta, const FQuat& NewRotation, bool bSweep,
		FHitResult* OutHit, EMoveComponentFlags MoveFlags, ETeleportType Teleport) override;
};


/**
 * FIMGReplicatedAcceleration: Compressed representation of acceleration
 */
USTRUCT()
struct FIMGReplicatedAcceleration
{
	GENERATED_BODY()

	UPROPERTY()
	uint8 AccelXYRadians = 0;	// Direction of XY accel component, quantized to represent [0, 2*pi]

	UPROPERTY()
	uint8 AccelXYMagnitude = 0;	//Accel rate of XY component, quantized to represent [0, MaxAcceleration]

	UPROPERTY()
	int8 AccelZ = 0;	// Raw Z accel rate component, quantized to represent [-MaxAcceleration, MaxAcceleration]
};

/** The type we use to send FastShared movement updates. */
USTRUCT()
struct FSharedRepMovement
{
	GENERATED_BODY()

	FSharedRepMovement();

	bool FillForCharacter(ACharacter* Character);
	bool Equals(const FSharedRepMovement& Other, ACharacter* Character) const;

	bool NetSerialize(FArchive& Ar, class UPackageMap* Map, bool& bOutSuccess);

	UPROPERTY(Transient)
	FRepMovement RepMovement;

	UPROPERTY(Transient)
	float RepTimeStamp = 0.0f;

	UPROPERTY(Transient)
	uint8 RepMovementMode = 0;

	UPROPERTY(Transient)
	bool bProxyIsJumpForceApplied = false;

	UPROPERTY(Transient)
	EIMGStance Stance = EIMGStance::Stand;
};

template<>
struct TStructOpsTypeTraits<FSharedRepMovement> : public TStructOpsTypeTraitsBase2<FSharedRepMovement>
{
	enum
	{
		WithNetSerializer = true,
		WithNetSharedSerialization = true,
	};
};

/**
 * AIMGCharacter
 *
 *	The base character pawn class used by this project.
 *	Responsible for sending events to pawn components.
 *	New behavior should be added via pawn components when possible.
 */
UCLASS(MinimalAPI, Config = Game, Meta = (ShortTooltip = "The base character pawn class used by this project."))
class AIMGCharacter : public AModularCharacter, public IAbilitySystemInterface, public IGameplayCueInterface, public IGameplayTagAssetInterface, public IIMGTeamAgentInterface
{
	GENERATED_BODY()
	friend class UIMGCharacterMovementComponent;
	friend struct FStanceStateMachine;

public:

	UE_API AIMGCharacter(const FObjectInitializer& ObjectInitializer);

	UFUNCTION(BlueprintCallable, Category = "IMG|Character")
	UE_API AIMGPlayerController* GetIMGPlayerController() const;

	UFUNCTION(BlueprintCallable, Category = "IMG|Character")
	UE_API AIMGPlayerState* GetIMGPlayerState() const;

	UFUNCTION(BlueprintCallable, Category = "IMG|Character")
	UE_API UIMGCharacterMovementComponent* GetIMGMovementComponent() const;

	UE_API virtual UIMGAbilitySystemComponent* GetIMGAbilitySystemComponent() const;
	UE_API virtual UAbilitySystemComponent* GetAbilitySystemComponent() const override;

	UE_API virtual void GetOwnedGameplayTags(FGameplayTagContainer& TagContainer) const override;
	UE_API virtual bool HasMatchingGameplayTag(FGameplayTag TagToCheck) const override;
	UE_API virtual bool HasAllMatchingGameplayTags(const FGameplayTagContainer& TagContainer) const override;
	UE_API virtual bool HasAnyMatchingGameplayTags(const FGameplayTagContainer& TagContainer) const override;

	UFUNCTION(BlueprintCallable, Category = "IMG|Stance")
	UE_API void ToggleCrouch();
	UFUNCTION(BlueprintCallable, Category = "IMG|Stance")
	UE_API void ToggleCrawl();
	UFUNCTION(BlueprintCallable, Category = "IMG|Stance")
	UE_API bool ChangeStance(EIMGStance NewStance);
	UFUNCTION(BlueprintCallable, Category = "IMG|Stance")
	UE_API bool ToggleStance(EIMGStance RequestedStance);
	UFUNCTION(BlueprintPure, Category = "IMG|Stance")
	UE_API EIMGStance GetStance() const;
	UFUNCTION(BlueprintPure, Category = "IMG|Stance")
	bool IsCrawling() const { return GetStance() == EIMGStance::Crawl; }
	UFUNCTION(BlueprintPure, Category = "IMG|Stance")
	bool IsStanding() const { return GetStance() == EIMGStance::Stand; }
	UE_API virtual void Jump() override;
	UE_API virtual void Crouch(bool bClientSimulation = false) override;
	UE_API virtual void UnCrouch(bool bClientSimulation = false) override;
	UE_API void Crawl();
	UE_API void UnCrawl();

	//~AActor interface
	UE_API virtual void Reset() override;
	UE_API virtual void Restart() override;
	UE_API virtual void GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const override;
	UE_API virtual void PreReplication(IRepChangedPropertyTracker& ChangedPropertyTracker) override;
	UE_API virtual void OnRep_ReplicatedMovement() override;
	//~End of AActor interface

	//~APawn interface
	UE_API virtual void NotifyControllerChanged() override;
	UE_API virtual void RecalculateBaseEyeHeight() override;
	//~End of APawn interface

	//~IActTeamAgentInterface interface
	UE_API virtual void SetGenericTeamId(const FGenericTeamId& NewTeamID) override;
	UE_API virtual FGenericTeamId GetGenericTeamId() const override;
	UE_API virtual FOnIMGTeamIndexChangedDelegate* GetOnTeamIndexChangedDelegate() override;
	//~End of IActTeamAgentInterface interface

	UFUNCTION(NetMulticast, unreliable)
	UE_API void FastSharedReplication(const FSharedRepMovement& SharedRepMovement);

	FSharedRepMovement LastSharedReplication;
	UE_API virtual bool UpdateSharedReplication();

protected:

	UE_API virtual void OnAbilitySystemInitialized();
	UE_API virtual void OnAbilitySystemUninitialized();

	UE_API virtual void PossessedBy(AController* NewController) override;
	UE_API virtual void UnPossessed() override;

	UE_API virtual void OnRep_Controller() override;
	UE_API virtual void OnRep_PlayerState() override;

	UE_API virtual void SetupPlayerInputComponent(UInputComponent* PlayerInputComponent) override;

	UE_API void InitializeGameplayTags();

	UE_API virtual void FellOutOfWorld(const class UDamageType& dmgType) override;

	// Begins the death sequence for the character (disables collision, disables movement, etc...)
	UFUNCTION()
	UE_API virtual void OnDeathStarted(AActor* OwningActor);

	// Ends the death sequence for the character (detaches controller, destroys pawn, etc...)
	UFUNCTION()
	UE_API virtual void OnDeathFinished(AActor* OwningActor);

	// Called when the death sequence for the character has completed
	UFUNCTION(BlueprintImplementableEvent, meta=(DisplayName="OnDeathFinished"))
	UE_API void K2_OnDeathFinished();

	UE_API void DisableMovementAndCollision();
	UE_API void DestroyDueToDeath();
	UE_API void UninitAndDestroy();

	virtual void OnMovementModeChanged(EMovementMode PrevMovementMode, uint8 PreviousCustomMode = 0) override;
	UE_API void SetMovementModeTag(EMovementMode MovementMode, uint8 CustomMovementMode, bool bTagEnabled);

	UE_API virtual void OnStartCrouch(float HalfHeightAdjust, float ScaledHalfHeightAdjust) override;
	UE_API virtual void OnEndCrouch(float HalfHeightAdjust, float ScaledHalfHeightAdjust) override;
	UE_API virtual void OnStartCrawl(float HalfHeightAdjust, float ScaledHalfHeightAdjust);
	UE_API virtual void OnEndCrawl(float HalfHeightAdjust, float ScaledHalfHeightAdjust);

	UE_API virtual bool CanJumpInternal_Implementation() const override;

private:
	UE_API void SetReplicatedStance(EIMGStance NewStance);

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "IMG|Character", Meta = (AllowPrivateAccess = "true"))
	TObjectPtr<UIMGPawnExtensionComponent> PawnExtComponent;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "IMG|Character", Meta = (AllowPrivateAccess = "true"))
	TObjectPtr<UIMGHealthComponent> HealthComponent;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "IMG|Character", Meta = (AllowPrivateAccess = "true"))
	TObjectPtr<UIMGCameraComponent> CameraComponent;

	UPROPERTY(Transient, ReplicatedUsing = OnRep_ReplicatedAcceleration)
	FIMGReplicatedAcceleration ReplicatedAcceleration;

	UPROPERTY(ReplicatedUsing = OnRep_MyTeamID)
	FGenericTeamId MyTeamID;

	/** Replicated snapshot; live gameplay queries are served by the movement component's state machine. */
	UPROPERTY(ReplicatedUsing = OnRep_ReplicatedStance)
	EIMGStance ReplicatedStance = EIMGStance::Stand;

	/** Default eye height while crawling. */
	UPROPERTY(EditDefaultsOnly, Category = "Camera", meta = (ClampMin = "0", UIMin = "0", ForceUnits = "cm"))
	float CrawledEyeHeight = 30.0f;

	UPROPERTY()
	FOnIMGTeamIndexChangedDelegate OnTeamChangedDelegate;

protected:

	// Called to determine what happens to the team ID when possession ends
	virtual FGenericTeamId DetermineNewTeamAfterPossessionEnds(FGenericTeamId OldTeamID) const
	{
		// This could be changed to return, e.g., OldTeamID if you want to keep it assigned afterwards, or return an ID for some neutral faction, or etc...
		return FGenericTeamId::NoTeam;
	}

private:

	UFUNCTION()
	UE_API void OnControllerChangedTeam(UObject* TeamAgent, int32 OldTeam, int32 NewTeam);

	UFUNCTION()
	UE_API void OnRep_ReplicatedAcceleration();

	UFUNCTION()
	UE_API void OnRep_MyTeamID(FGenericTeamId OldTeamID);

	UFUNCTION()
	UE_API void OnRep_ReplicatedStance();

	UFUNCTION(Client, Reliable)
	UE_API void ClientCorrectStance(EIMGStance AuthoritativeStance);

};

#undef UE_API
