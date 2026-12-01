

#include "Character/IMGCharacter.h"

#include "Animation/PoseSnapshot.h"
#include "Engine/SkeletalMesh.h"

#include "IMGGameplayTags.h"
#include "IMGLogChannels.h"
#include "AbilitySystem/IMGAbilitySystemComponent.h"
#include "Camera/IMGCameraComponent.h"
#include "Character/IMGCharacterMovementComponent.h"
#include "Character/IMGHealthComponent.h"
#include "Character/IMGPawnExtensionComponent.h"
#include "Components/CapsuleComponent.h"
#include "Net/UnrealNetwork.h"
#include "PhysicsEngine/BodyInstance.h"
#include "Player/IMGPlayerController.h"
#include "Player/IMGPlayerState.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(IMGCharacter)

static FName NAME_IMGCharacterCollisionProfile_Capsule(TEXT("IMGPawnCapsule"));
static FName NAME_IMGCharacterCollisionProfile_Mesh(TEXT("IMGPawnMesh"));

FSharedRepMovement::FSharedRepMovement()
{
	RepMovement.LocationQuantizationLevel = EVectorQuantization::RoundTwoDecimals;
}

bool FSharedRepMovement::FillForCharacter(ACharacter* Character)
{
	if (USceneComponent* PawnRootComponent = Character->GetRootComponent())
	{
		UCharacterMovementComponent* CharacterMovement = Character->GetCharacterMovement();

		RepMovement.Location = FRepMovement::RebaseOntoZeroOrigin(PawnRootComponent->GetComponentLocation(), Character);
		RepMovement.Rotation = PawnRootComponent->GetComponentRotation();
		RepMovement.LinearVelocity = CharacterMovement->Velocity;
		RepMovementMode = CharacterMovement->PackNetworkMovementMode();
		bProxyIsJumpForceApplied = Character->GetProxyIsJumpForceApplied() || (Character->JumpForceTimeRemaining > 0.0f);
		Stance = CastChecked<UIMGCharacterMovementComponent>(CharacterMovement)->GetStance();

		// Timestamp is sent as zero if unused
		if ((CharacterMovement->NetworkSmoothingMode == ENetworkSmoothingMode::Linear) || CharacterMovement->bNetworkAlwaysReplicateTransformUpdateTimestamp)
		{
			RepTimeStamp = CharacterMovement->GetServerLastTransformUpdateTimeStamp();
		}
		else
		{
			RepTimeStamp = 0.f;
		}

		return true;
	}
	return false;
}

bool FSharedRepMovement::Equals(const FSharedRepMovement& Other, ACharacter* Character) const
{
	if (RepMovement.Location != Other.RepMovement.Location)
	{
		return false;
	}

	if (RepMovement.Rotation != Other.RepMovement.Rotation)
	{
		return false;
	}

	if (RepMovement.LinearVelocity != Other.RepMovement.LinearVelocity)
	{
		return false;
	}

	if (RepMovementMode != Other.RepMovementMode)
	{
		return false;
	}

	if (bProxyIsJumpForceApplied != Other.bProxyIsJumpForceApplied)
	{
		return false;
	}

	if (Stance != Other.Stance)
	{
		return false;
	}

	return true;
}

bool FSharedRepMovement::NetSerialize(FArchive& Ar, class UPackageMap* Map, bool& bOutSuccess)
{
	bOutSuccess = true;
	RepMovement.NetSerialize(Ar, Map, bOutSuccess);
	Ar << RepMovementMode;
	Ar << bProxyIsJumpForceApplied;
	static_assert(static_cast<uint8>(EIMGStance::Crawl) < (1u << 2));
	uint8 PackedStance = static_cast<uint8>(Stance);
	Ar.SerializeBits(&PackedStance, 2);
	if (Ar.IsLoading())
	{
		if (PackedStance > static_cast<uint8>(EIMGStance::Crawl))
		{
			bOutSuccess = false;
		}
		else
		{
			Stance = static_cast<EIMGStance>(PackedStance);
		}
	}

	// Timestamp, if non-zero.
	uint8 bHasTimeStamp = (RepTimeStamp != 0.f);
	Ar.SerializeBits(&bHasTimeStamp, 1);
	if (bHasTimeStamp)
	{
		Ar << RepTimeStamp;
	}
	else
	{
		RepTimeStamp = 0.f;
	}

	bOutSuccess &= !Ar.IsError();
	return true;
}

void UIMGCharacterMeshComponent::RebaseFinalizedPose(const FTransform& PreviousComponentTransform, const FPoseSnapshot* Snapshot)
{
	check(IsInGameThread());
	if (GetNumComponentSpaceTransforms() == 0 || !PreviousComponentTransform.IsValid() || !GetComponentTransform().IsValid()
		|| (!Snapshot && PreviousComponentTransform.Equals(GetComponentTransform())))
	{
		return;
	}
	if (Snapshot && (!Snapshot->bIsValid || !GetSkeletalMeshAsset()
		|| Snapshot->SkeletalMeshName != GetSkeletalMeshAsset()->GetFName()
		|| Snapshot->LocalTransforms.Num() != GetNumComponentSpaceTransforms()))
	{
		return;
	}
	// A pending evaluation belongs to the previous frame; do not dispatch its events during a pose handoff.
	HandleExistingParallelEvaluationTask(/*bBlockOnTask=*/true, /*bPerformPostAnimEvaluation=*/false);
	TArray<FTransform>& RebasedPose = GetEditableComponentSpaceTransforms();
	RebasedPose = GetComponentSpaceTransforms();
	if (Snapshot)
	{
		const FReferenceSkeleton& Skeleton = GetSkeletalMeshAsset()->GetRefSkeleton();
		for (int32 Index = 0; Index < RebasedPose.Num(); ++Index)
		{
			const int32 Parent = Skeleton.GetParentIndex(Index);
			RebasedPose[Index] = Parent == INDEX_NONE ? Snapshot->LocalTransforms[Index]
				: Snapshot->LocalTransforms[Index] * RebasedPose[Parent];
		}
	}
	for (FTransform& Bone : RebasedPose)
	{
		Bone = (Bone * PreviousComponentTransform).GetRelativeTransform(GetComponentTransform());
		Bone.NormalizeRotation();
	}
	GetEditableBoneVisibilityStates() = GetBoneVisibilityStates();
	bNeedToFlipSpaceBaseBuffers = true;
	// Publish coordinates only. The skeletal override dispatches animation events, which were not evaluated here.
	USkinnedMeshComponent::FinalizeBoneTransform();
	// Re-sync bone/socket-attached children (e.g. backpacks/weapons) and follower meshes to the rebased pose
	// so they never spend a frame at OldBoneCS * NewMeshWorld before the next animation tick.
	UpdateChildTransforms(EUpdateTransformFlags::OnlyUpdateIfUsingSocket);
	RefreshFollowerComponents();
	InvalidateCachedBounds();
	UpdateBounds();
	MarkRenderTransformDirty();
	MarkRenderDynamicDataDirty();
}

bool UIMGCharacterMeshComponent::MoveComponentImpl(const FVector& Delta, const FQuat& NewRotation, bool bSweep,
	FHitResult* OutHit, EMoveComponentFlags MoveFlags, ETeleportType Teleport)
{
	if (PhysicsTransformUpdateMode == EPhysicsTransformUpdateMode::ComponentTransformIsKinematic
		&& Teleport == ETeleportType::None)
	{
		if (const FBodyInstance* RootBody = GetBodyInstance(); RootBody && RootBody->IsInstanceSimulatingPhysics())
		{
			// Move the animation target frame, leaving simulated bodies and their velocities in world space.
			MoveFlags |= MOVECOMP_SkipPhysicsMove;
		}
	}
	return Super::MoveComponentImpl(Delta, NewRotation, bSweep, OutHit, MoveFlags, Teleport);
}

AIMGCharacter::AIMGCharacter(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer
		.SetDefaultSubobjectClass<UIMGCharacterMovementComponent>(ACharacter::CharacterMovementComponentName)
		.SetDefaultSubobjectClass<UIMGCharacterMeshComponent>(ACharacter::MeshComponentName))
{
	PrimaryActorTick.bCanEverTick = true;
	PrimaryActorTick.bStartWithTickEnabled = true;
	SetNetUpdateFrequency(150.0f);
	SetMinNetUpdateFrequency(100.0f);

	SetNetCullDistanceSquared(900000000.f);
	GetReplicatedMovement_Mutable().RotationQuantizationLevel = ERotatorQuantization::ShortComponents;

	UCapsuleComponent* CapsuleComp = GetCapsuleComponent();
	check(CapsuleComp);
	CapsuleComp->SetCollisionProfileName(NAME_IMGCharacterCollisionProfile_Capsule);

	USkeletalMeshComponent* MeshComp = GetMesh();
	MeshComp->SetCollisionProfileName(NAME_IMGCharacterCollisionProfile_Mesh);

	PawnExtComponent = CreateDefaultSubobject<UIMGPawnExtensionComponent>(TEXT("PawnExtensionComponent"));
	PawnExtComponent->OnAbilitySystemInitialized_RegisterAndCall(FSimpleMulticastDelegate::FDelegate::CreateUObject(this, &ThisClass::OnAbilitySystemInitialized));
	PawnExtComponent->OnAbilitySystemUninitialized_Register(FSimpleMulticastDelegate::FDelegate::CreateUObject(this, &ThisClass::OnAbilitySystemUninitialized));

	HealthComponent = CreateDefaultSubobject<UIMGHealthComponent>(TEXT("HealthComponent"));
	HealthComponent->OnDeathStarted.AddDynamic(this, &ThisClass::OnDeathStarted);
	HealthComponent->OnDeathFinished.AddDynamic(this, &ThisClass::OnDeathFinished);

	CameraComponent = CreateDefaultSubobject<UIMGCameraComponent>(TEXT("CameraComponent"));
	CameraComponent->SetupAttachment(GetRootComponent());
	CameraComponent->SetRelativeLocation(FVector(-300.0f, 0.0f, 75.0f));

	bUseControllerRotationPitch = false;
	bUseControllerRotationYaw = false;
	bUseControllerRotationRoll = false;

	BaseEyeHeight = 80.f;
	CrouchedEyeHeight = 50.0f;
}

AIMGPlayerController* AIMGCharacter::GetIMGPlayerController() const
{
	return CastChecked<AIMGPlayerController>(GetController(), ECastCheckedType::NullAllowed);
}

AIMGPlayerState* AIMGCharacter::GetIMGPlayerState() const
{
	return CastChecked<AIMGPlayerState>(GetPlayerState(), ECastCheckedType::NullAllowed);
}

UIMGCharacterMovementComponent* AIMGCharacter::GetIMGMovementComponent() const
{
	return CastChecked<UIMGCharacterMovementComponent>(GetCharacterMovement(), ECastCheckedType::NullAllowed);
}

EIMGStance AIMGCharacter::GetStance() const
{
	if (const UIMGCharacterMovementComponent* Movement = GetIMGMovementComponent())
	{
		return Movement->GetStance();
	}
	return ReplicatedStance;
}

UIMGAbilitySystemComponent* AIMGCharacter::GetIMGAbilitySystemComponent() const
{
	return Cast<UIMGAbilitySystemComponent>(GetAbilitySystemComponent());
}

UAbilitySystemComponent* AIMGCharacter::GetAbilitySystemComponent() const
{
	if (PawnExtComponent == nullptr)
	{
		return nullptr;
	}

	return PawnExtComponent->GetIMGAbilitySystemComponent();
}

void AIMGCharacter::GetOwnedGameplayTags(FGameplayTagContainer& TagContainer) const
{
	if (const UIMGAbilitySystemComponent* IMGASC = GetIMGAbilitySystemComponent())
	{
		IMGASC->GetOwnedGameplayTags(TagContainer);
	}
}

bool AIMGCharacter::HasMatchingGameplayTag(FGameplayTag TagToCheck) const
{
	if (const UIMGAbilitySystemComponent* IMGASC = GetIMGAbilitySystemComponent())
	{
		return IMGASC->HasMatchingGameplayTag(TagToCheck);
	}

	return false;
}

bool AIMGCharacter::HasAllMatchingGameplayTags(const FGameplayTagContainer& TagContainer) const
{
	if (const UIMGAbilitySystemComponent* IMGASC = GetIMGAbilitySystemComponent())
	{
		return IMGASC->HasAllMatchingGameplayTags(TagContainer);
	}

	return false;
}

bool AIMGCharacter::HasAnyMatchingGameplayTags(const FGameplayTagContainer& TagContainer) const
{
	if (const UIMGAbilitySystemComponent* IMGASC = GetIMGAbilitySystemComponent())
	{
		return IMGASC->HasAnyMatchingGameplayTags(TagContainer);
	}

	return false;
}

void AIMGCharacter::ToggleCrouch()
{
	ToggleStance(EIMGStance::Crouch);
}

void AIMGCharacter::ToggleCrawl()
{
	ToggleStance(EIMGStance::Crawl);
}

bool AIMGCharacter::ToggleStance(EIMGStance RequestedStance)
{
	const UIMGCharacterMovementComponent* Movement = GetIMGMovementComponent();
	const EIMGStance EffectiveStance = Movement ? Movement->GetDesiredStance() : ReplicatedStance;
	return ChangeStance(EffectiveStance == RequestedStance ? EIMGStance::Stand : RequestedStance);
}

bool AIMGCharacter::ChangeStance(EIMGStance NewStance)
{
	UIMGCharacterMovementComponent* Movement = GetIMGMovementComponent();
	return Movement && Movement->RequestStance(NewStance);
}

void AIMGCharacter::Jump()
{
	if (ChangeStance(EIMGStance::Stand))
	{
		Super::Jump();
	}
}

void AIMGCharacter::Crouch(bool bClientSimulation)
{
	if (UIMGCharacterMovementComponent* Movement = GetIMGMovementComponent())
	{
		Movement->Crouch(bClientSimulation);
	}
}

void AIMGCharacter::UnCrouch(bool bClientSimulation)
{
	if (UIMGCharacterMovementComponent* Movement = GetIMGMovementComponent())
	{
		Movement->UnCrouch(bClientSimulation);
	}
}

void AIMGCharacter::Crawl()
{
	ChangeStance(EIMGStance::Crawl);
}

void AIMGCharacter::UnCrawl()
{
	if (UIMGCharacterMovementComponent* Movement = GetIMGMovementComponent();
		Movement && (Movement->GetStance() == EIMGStance::Crawl || Movement->GetDesiredStance() == EIMGStance::Crawl))
	{
		Movement->RequestStance(EIMGStance::Stand);
	}
}

void AIMGCharacter::SetReplicatedStance(EIMGStance NewStance)
{
	ReplicatedStance = NewStance;
}

void AIMGCharacter::OnRep_ReplicatedStance()
{
	if (UIMGCharacterMovementComponent* Movement = GetIMGMovementComponent())
	{
		Movement->ApplyReplicatedStance(ReplicatedStance);
		Movement->bNetworkUpdateReceived = true;
	}
}

void AIMGCharacter::ClientCorrectStance_Implementation(EIMGStance AuthoritativeStance)
{
	ReplicatedStance = AuthoritativeStance;
	OnRep_ReplicatedStance();
}

void AIMGCharacter::Reset()
{
	DisableMovementAndCollision();

	K2_OnReset();

	UninitAndDestroy();
}

void AIMGCharacter::Restart()
{
	Super::Restart();
	ChangeStance(EIMGStance::Stand);
}

void AIMGCharacter::GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const
{
	Super::GetLifetimeReplicatedProps(OutLifetimeProps);

	DOREPLIFETIME_CONDITION(ThisClass, ReplicatedAcceleration, COND_SimulatedOnly);
	DOREPLIFETIME(ThisClass, MyTeamID);
	// A single stance snapshot owns all proxy transitions, including crouch.
	DISABLE_REPLICATED_PRIVATE_PROPERTY(ACharacter, bIsCrouched);
	DOREPLIFETIME_CONDITION(ThisClass, ReplicatedStance, COND_SimulatedOnly);
}

void AIMGCharacter::PreReplication(IRepChangedPropertyTracker& ChangedPropertyTracker)
{
	Super::PreReplication(ChangedPropertyTracker);

	if (UCharacterMovementComponent* MovementComponent = GetCharacterMovement())
	{
		// Compress Acceleration: XY components as direction + magnitude, Z component as direct value
		const double MaxAccel = MovementComponent->MaxAcceleration;
		const FVector CurrentAccel = MovementComponent->GetCurrentAcceleration();
		if (!FMath::IsFinite(MaxAccel) || MaxAccel <= UE_DOUBLE_SMALL_NUMBER || CurrentAccel.ContainsNaN())
		{
			ReplicatedAcceleration = {};
			return;
		}
		double AccelXYRadians, AccelXYMagnitude;
		FMath::CartesianToPolar(CurrentAccel.X, CurrentAccel.Y, AccelXYMagnitude, AccelXYRadians);

		const double WrappedRadians = FMath::Fmod(AccelXYRadians + TWO_PI, TWO_PI);
		ReplicatedAcceleration.AccelXYRadians = FMath::Clamp(FMath::RoundToInt(WrappedRadians / TWO_PI * 255.0), 0, 255);
		ReplicatedAcceleration.AccelXYMagnitude = FMath::Clamp(FMath::RoundToInt(AccelXYMagnitude / MaxAccel * 255.0), 0, 255);
		ReplicatedAcceleration.AccelZ = FMath::Clamp(FMath::RoundToInt(CurrentAccel.Z / MaxAccel * 127.0), -127, 127);
	}
}

void AIMGCharacter::NotifyControllerChanged()
{
	const FGenericTeamId OldTeamId = GetGenericTeamId();

	Super::NotifyControllerChanged();

	// Update our team ID based on the controller
	if (HasAuthority() && (GetController() != nullptr))
	{
		if (const IIMGTeamAgentInterface* ControllerWithTeam = Cast<IIMGTeamAgentInterface>(GetController()))
		{
			MyTeamID = ControllerWithTeam->GetGenericTeamId();
			ConditionalBroadcastTeamChanged(this, OldTeamId, MyTeamID);
		}
	}
}

void AIMGCharacter::SetGenericTeamId(const FGenericTeamId& NewTeamID)
{
	if (GetController() == nullptr)
	{
		if (HasAuthority())
		{
			const FGenericTeamId OldTeamID = MyTeamID;
			MyTeamID = NewTeamID;
			ConditionalBroadcastTeamChanged(this, OldTeamID, MyTeamID);
		}
		else
		{
			UE_LOG(LogIMGTeams, Error, TEXT("You can't set the team ID on a character (%s) except on the authority"), *GetPathNameSafe(this));
		}
	}
	else
	{
		UE_LOG(LogIMGTeams, Error, TEXT("You can't set the team ID on a possessed character (%s); it's driven by the associated controller"), *GetPathNameSafe(this));
	}
}

FGenericTeamId AIMGCharacter::GetGenericTeamId() const
{
	return MyTeamID;
}

FOnIMGTeamIndexChangedDelegate* AIMGCharacter::GetOnTeamIndexChangedDelegate()
{
	return &OnTeamChangedDelegate;
}

void AIMGCharacter::OnControllerChangedTeam(UObject* TeamAgent, int32 OldTeam, int32 NewTeam)
{
	const FGenericTeamId MyOldTeamID = MyTeamID;
	MyTeamID = IntegerToGenericTeamId(NewTeam);
	ConditionalBroadcastTeamChanged(this, MyOldTeamID, MyTeamID);
}

void AIMGCharacter::OnRep_ReplicatedAcceleration()
{
	if (UIMGCharacterMovementComponent* IMGMovementComponent = Cast<UIMGCharacterMovementComponent>(GetCharacterMovement()))
	{
		// Decompress Acceleration
		const double MaxAccel         = IMGMovementComponent->MaxAcceleration;
		const double AccelXYMagnitude = double(ReplicatedAcceleration.AccelXYMagnitude) * MaxAccel / 255.0; // [0, 255] -> [0, MaxAccel]
		const double AccelXYRadians   = double(ReplicatedAcceleration.AccelXYRadians) * TWO_PI / 255.0;     // [0, 255] -> [0, 2PI]

		FVector UnpackedAcceleration(FVector::ZeroVector);
		FMath::PolarToCartesian(AccelXYMagnitude, AccelXYRadians, UnpackedAcceleration.X, UnpackedAcceleration.Y);
		UnpackedAcceleration.Z = double(ReplicatedAcceleration.AccelZ) * MaxAccel / 127.0; // [-127, 127] -> [-MaxAccel, MaxAccel]

		IMGMovementComponent->SetReplicatedAcceleration(UnpackedAcceleration);
	}
}

void AIMGCharacter::OnRep_MyTeamID(FGenericTeamId OldTeamID)
{
	ConditionalBroadcastTeamChanged(this, OldTeamID, MyTeamID);
}

void AIMGCharacter::OnAbilitySystemInitialized()
{
	UIMGAbilitySystemComponent* IMGASC = GetIMGAbilitySystemComponent();
	check(IMGASC);

	HealthComponent->InitializeWithAbilitySystem(IMGASC);

	InitializeGameplayTags();
}

void AIMGCharacter::OnAbilitySystemUninitialized()
{
	HealthComponent->UninitializeFromAbilitySystem();
}

void AIMGCharacter::PossessedBy(AController* NewController)
{
	Super::PossessedBy(NewController);

	// TODO : Fix: OffsetRootBone one-frame “flick” on Listen Server (CMC timing bug)
	if (IsNetMode(NM_ListenServer)
		&& GetRemoteRole() == ROLE_AutonomousProxy
		&& !IsLocallyControlled())
	{
		if (USkeletalMeshComponent* MeshComp = GetMesh())
		{
			MeshComp->bOnlyAllowAutonomousTickPose = false;
		}
	}

	const FGenericTeamId OldTeamID = MyTeamID;

	PawnExtComponent->HandleControllerChanged();

	// Grab the current team ID and listen for future changes
	if (IIMGTeamAgentInterface* ControllerAsTeamProvider = Cast<IIMGTeamAgentInterface>(NewController))
	{
		MyTeamID = ControllerAsTeamProvider->GetGenericTeamId();
		ControllerAsTeamProvider->GetTeamChangedDelegateChecked().AddDynamic(this, &ThisClass::OnControllerChangedTeam);
	}
	ConditionalBroadcastTeamChanged(this, OldTeamID, MyTeamID);
}

void AIMGCharacter::UnPossessed()
{
	AController* const OldController = GetController();

	// Stop listening for changes from the old controller
	const FGenericTeamId OldTeamID = MyTeamID;
	if (IIMGTeamAgentInterface* ControllerAsTeamProvider = Cast<IIMGTeamAgentInterface>(OldController))
	{
		ControllerAsTeamProvider->GetTeamChangedDelegateChecked().RemoveAll(this);
	}

	Super::UnPossessed();

	PawnExtComponent->HandleControllerChanged();

	// Determine what the new team ID should be afterwards
	MyTeamID = DetermineNewTeamAfterPossessionEnds(OldTeamID);
	ConditionalBroadcastTeamChanged(this, OldTeamID, MyTeamID);
}

void AIMGCharacter::OnRep_Controller()
{
	Super::OnRep_Controller();

	PawnExtComponent->HandleControllerChanged();
}

void AIMGCharacter::OnRep_PlayerState()
{
	Super::OnRep_PlayerState();

	PawnExtComponent->HandlePlayerStateReplicated();
}

void AIMGCharacter::SetupPlayerInputComponent(UInputComponent* PlayerInputComponent)
{
	Super::SetupPlayerInputComponent(PlayerInputComponent);

	PawnExtComponent->SetupPlayerInputComponent();
}

void AIMGCharacter::InitializeGameplayTags()
{
	if (UIMGAbilitySystemComponent* IMGASC = GetIMGAbilitySystemComponent())
	{
		// Clear tags that may be lingering on the ability system from the previous pawn.
		for (const TPair<uint8, FGameplayTag>& TagMapping : IMGGameplayTags::MovementModeTagMap)
		{
			if (TagMapping.Value.IsValid())
			{
				IMGASC->SetLooseGameplayTagCount(TagMapping.Value, 0);
			}
		}

		for (const TPair<uint8, FGameplayTag>& TagMapping : IMGGameplayTags::CustomMovementModeTagMap)
		{
			if (TagMapping.Value.IsValid())
			{
				IMGASC->SetLooseGameplayTagCount(TagMapping.Value, 0);
			}
		}

		UIMGCharacterMovementComponent* IMGMoveComp = CastChecked<UIMGCharacterMovementComponent>(GetCharacterMovement());
		SetMovementModeTag(IMGMoveComp->MovementMode, IMGMoveComp->CustomMovementMode, true);
		const EIMGStance CurrentStance = GetStance();
		IMGASC->SetLooseGameplayTagCount(IMGGameplayTags::Status_Crouching, CurrentStance == EIMGStance::Crouch ? 1 : 0);
		IMGASC->SetLooseGameplayTagCount(IMGGameplayTags::Status_Crawling, CurrentStance == EIMGStance::Crawl ? 1 : 0);
	}
}

void AIMGCharacter::FellOutOfWorld(const class UDamageType& dmgType)
{
	if (HasAuthority() && IsValid(HealthComponent))
	{
		if (!HealthComponent->IsDeadOrDying() && HealthComponent->GetHealth() > 0.f)
		{
			HealthComponent->DamageSelfDestruct(/*bFellOutOfWorld=*/ true);
		}
		if (IsActorBeingDestroyed() || HealthComponent->IsDeadOrDying())
		{
			return;
		}
	}
	Super::FellOutOfWorld(dmgType);
}

void AIMGCharacter::OnDeathStarted(AActor* OwningActor)
{
	DisableMovementAndCollision();
}

void AIMGCharacter::OnDeathFinished(AActor* OwningActor)
{
	GetWorld()->GetTimerManager().SetTimerForNextTick(this, &ThisClass::DestroyDueToDeath);
}

void AIMGCharacter::DisableMovementAndCollision()
{
	if (GetController())
	{
		GetController()->SetIgnoreMoveInput(true);
	}

	UCapsuleComponent* CapsuleComp = GetCapsuleComponent();
	check(CapsuleComp);
	CapsuleComp->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	CapsuleComp->SetCollisionResponseToAllChannels(ECR_Ignore);

	UIMGCharacterMovementComponent* IMGMoveComp = CastChecked<UIMGCharacterMovementComponent>(GetCharacterMovement());
	IMGMoveComp->StopMovementImmediately();
	IMGMoveComp->DisableMovement();
}

void AIMGCharacter::DestroyDueToDeath()
{
	K2_OnDeathFinished();

	UninitAndDestroy();
}

void AIMGCharacter::UninitAndDestroy()
{
	if (GetLocalRole() == ROLE_Authority)
	{
		DetachFromControllerPendingDestroy();
		SetLifeSpan(0.1f);
	}

	// Uninitialize the ASC if we're still the avatar actor (otherwise another pawn already did it when they became the avatar actor)
	if (UIMGAbilitySystemComponent* IMGASC = GetIMGAbilitySystemComponent())
	{
		if (IMGASC->GetAvatarActor() == this)
		{
			PawnExtComponent->UninitializeAbilitySystem();
		}
	}

	SetActorHiddenInGame(true);
}

void AIMGCharacter::OnMovementModeChanged(EMovementMode PrevMovementMode, uint8 PreviousCustomMode)
{
	Super::OnMovementModeChanged(PrevMovementMode, PreviousCustomMode);

	UIMGCharacterMovementComponent* IMGMoveComp = CastChecked<UIMGCharacterMovementComponent>(GetCharacterMovement());

	SetMovementModeTag(PrevMovementMode, PreviousCustomMode, false);
	SetMovementModeTag(IMGMoveComp->MovementMode, IMGMoveComp->CustomMovementMode, true);
}

void AIMGCharacter::SetMovementModeTag(EMovementMode MovementMode, uint8 CustomMovementMode, bool bTagEnabled)
{
	if (UIMGAbilitySystemComponent* IMGASC = GetIMGAbilitySystemComponent())
	{
		const FGameplayTag* MovementModeTag = nullptr;
		if (MovementMode == MOVE_Custom)
		{
			MovementModeTag = IMGGameplayTags::CustomMovementModeTagMap.Find(CustomMovementMode);
		}
		else
		{
			MovementModeTag = IMGGameplayTags::MovementModeTagMap.Find(MovementMode);
		}

		if (MovementModeTag && MovementModeTag->IsValid())
		{
			IMGASC->SetLooseGameplayTagCount(*MovementModeTag, (bTagEnabled ? 1 : 0));
		}
	}
}

void AIMGCharacter::OnStartCrouch(float HalfHeightAdjust, float ScaledHalfHeightAdjust)
{
	if (UIMGAbilitySystemComponent* IMGASC = GetIMGAbilitySystemComponent())
	{
		IMGASC->SetLooseGameplayTagCount(IMGGameplayTags::Status_Crouching, 1);
	}

	if (GetMesh() && GetMesh()->GetAttachParent() != GetRootComponent())
	{
		RecalculateBaseEyeHeight();
		const AIMGCharacter* DefaultCharacter = GetClass()->GetDefaultObject<AIMGCharacter>();
		BaseTranslationOffset.Z = (DefaultCharacter->GetMesh() ? DefaultCharacter->GetMesh()->GetRelativeLocation().Z
			: DefaultCharacter->BaseTranslationOffset.Z) + HalfHeightAdjust;
		K2_OnStartCrouch(HalfHeightAdjust, ScaledHalfHeightAdjust);
		return;
	}
	Super::OnStartCrouch(HalfHeightAdjust, ScaledHalfHeightAdjust);
}

void AIMGCharacter::OnEndCrouch(float HalfHeightAdjust, float ScaledHalfHeightAdjust)
{
	if (UIMGAbilitySystemComponent* IMGASC = GetIMGAbilitySystemComponent())
	{
		IMGASC->SetLooseGameplayTagCount(IMGGameplayTags::Status_Crouching, 0);
	}

	if (GetMesh() && GetMesh()->GetAttachParent() != GetRootComponent())
	{
		RecalculateBaseEyeHeight();
		const AIMGCharacter* DefaultCharacter = GetClass()->GetDefaultObject<AIMGCharacter>();
		BaseTranslationOffset.Z = DefaultCharacter->GetMesh() ? DefaultCharacter->GetMesh()->GetRelativeLocation().Z
			: DefaultCharacter->BaseTranslationOffset.Z;
		K2_OnEndCrouch(HalfHeightAdjust, ScaledHalfHeightAdjust);
		return;
	}
	Super::OnEndCrouch(HalfHeightAdjust, ScaledHalfHeightAdjust);
}

void AIMGCharacter::RecalculateBaseEyeHeight()
{
	if (IsCrawling())
	{
		BaseEyeHeight = CrawledEyeHeight;
	}
	else
	{
		Super::RecalculateBaseEyeHeight();
	}
}

void AIMGCharacter::OnStartCrawl(float HalfHeightAdjust, float ScaledHalfHeightAdjust)
{
	RecalculateBaseEyeHeight();
	const AIMGCharacter* DefaultCharacter = GetClass()->GetDefaultObject<AIMGCharacter>();
	if (GetMesh() && DefaultCharacter->GetMesh() && GetMesh()->GetAttachParent() == GetRootComponent())
	{
		// Match native crouch: a relative-location setter can skip this write when
		// deferred capsule movement makes the desired mesh world displacement zero.
		FVector& MeshRelativeLocation = GetMesh()->GetRelativeLocation_DirectMutable();
		MeshRelativeLocation.Z = DefaultCharacter->GetMesh()->GetRelativeLocation().Z + HalfHeightAdjust;
		BaseTranslationOffset.Z = MeshRelativeLocation.Z;
	}
	else
	{
		BaseTranslationOffset.Z = DefaultCharacter->BaseTranslationOffset.Z + HalfHeightAdjust;
	}
	if (UIMGAbilitySystemComponent* ASC = GetIMGAbilitySystemComponent())
	{
		ASC->SetLooseGameplayTagCount(IMGGameplayTags::Status_Crawling, 1);
	}
}

void AIMGCharacter::OnEndCrawl(float HalfHeightAdjust, float ScaledHalfHeightAdjust)
{
	RecalculateBaseEyeHeight();
	// Crouch installs its own final offset; do not reset the mesh between callbacks.
	if (GetStance() == EIMGStance::Stand)
	{
		const AIMGCharacter* DefaultCharacter = GetClass()->GetDefaultObject<AIMGCharacter>();
		if (GetMesh() && DefaultCharacter->GetMesh() && GetMesh()->GetAttachParent() == GetRootComponent())
		{
			FVector& MeshRelativeLocation = GetMesh()->GetRelativeLocation_DirectMutable();
			MeshRelativeLocation.Z = DefaultCharacter->GetMesh()->GetRelativeLocation().Z;
			BaseTranslationOffset.Z = MeshRelativeLocation.Z;
		}
		else
		{
			BaseTranslationOffset.Z = DefaultCharacter->BaseTranslationOffset.Z;
		}
	}
	if (UIMGAbilitySystemComponent* ASC = GetIMGAbilitySystemComponent())
	{
		ASC->SetLooseGameplayTagCount(IMGGameplayTags::Status_Crawling, 0);
	}
}

bool AIMGCharacter::CanJumpInternal_Implementation() const
{
	// same as ACharacter's implementation but without the crouch check
	return JumpIsAllowedInternal();
}


void AIMGCharacter::OnRep_ReplicatedMovement()
{
	const UIMGCharacterMovementComponent* Movement = GetIMGMovementComponent();
	if (GetLocalRole() == ROLE_SimulatedProxy && Movement && Movement->HasRagdollNetworkMovementMode())
	{
		// External animation must not suppress the authoritative ragdoll capsule stream.
		AActor::OnRep_ReplicatedMovement();
		return;
	}
	Super::OnRep_ReplicatedMovement();
}

bool AIMGCharacter::UpdateSharedReplication()
{
	if (GetLocalRole() == ROLE_Authority)
	{
		FSharedRepMovement SharedMovement;
		if (SharedMovement.FillForCharacter(this))
		{
			// Only call FastSharedReplication if data has changed since the last frame.
			// Skipping this call will cause replication to reuse the same bunch that we previously
			// produced, but not send it to clients that already received. (But a new client who has not received
			// it, will get it this frame)
			if (!SharedMovement.Equals(LastSharedReplication, this))
			{
				LastSharedReplication = SharedMovement;
				SetReplicatedMovementMode(SharedMovement.RepMovementMode);

				FastSharedReplication(SharedMovement);
			}
			return true;
		}
	}

	// We cannot fastrep right now. Don't send anything.
	return false;
}

void AIMGCharacter::FastSharedReplication_Implementation(const FSharedRepMovement& SharedRepMovement)
{
	if (GetWorld()->IsPlayingReplay())
	{
		return;
	}

	// Timestamp is checked to reject old moves.
	if (GetLocalRole() == ROLE_SimulatedProxy)
	{
		// Timestamp
		SetReplicatedServerLastTransformUpdateTimeStamp(SharedRepMovement.RepTimeStamp);

		// Movement mode
		if (GetReplicatedMovementMode() != SharedRepMovement.RepMovementMode)
		{
			SetReplicatedMovementMode(SharedRepMovement.RepMovementMode);
			GetCharacterMovement()->bNetworkMovementModeChanged = true;
			GetCharacterMovement()->bNetworkUpdateReceived = true;
		}

		// Location, Rotation, Velocity, etc.
		FRepMovement& MutableRepMovement = GetReplicatedMovement_Mutable();
		MutableRepMovement = SharedRepMovement.RepMovement;

		// This also sets LastRepMovement
		OnRep_ReplicatedMovement();

		// Jump force
		SetProxyIsJumpForceApplied(SharedRepMovement.bProxyIsJumpForceApplied);

		if (ReplicatedStance != SharedRepMovement.Stance)
		{
			ReplicatedStance = SharedRepMovement.Stance;
			OnRep_ReplicatedStance();
		}
	}
}
