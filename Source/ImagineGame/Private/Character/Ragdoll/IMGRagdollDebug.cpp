#include "Character/Ragdoll/IMGRagdollDebug.h"

#if IMG_RAGDOLL_DEBUG_ENABLED
#include "Animation/AnimInstance.h"
#include "Animation/AnimMontage.h"
#include "Character/IMGCharacter.h"
#include "Character/IMGCharacterMovementComponent.h"
#include "Character/Ragdoll/IMGRagdollComponent.h"
#include "Character/Ragdoll/IMGRagdollDebugTrace.h"
#include "Components/CapsuleComponent.h"
#include "Components/SkeletalMeshComponent.h"
#include "Engine/ReplicatedState.h"
#include "Engine/World.h"
#include "HAL/PlatformTime.h"

namespace IMGRagdollDebug
{
namespace
{
constexpr int32 MaxActors = 64;
constexpr int32 MaxEvents = 512;
constexpr int32 MaxShapes = 4096;
constexpr int32 MaxPlacements = 32;
constexpr int32 MaxLiveCommands = 256;
constexpr float DebugPointRadius = 2.5f;
constexpr float DebugNormalLength = 20.f;

struct FObservation
{
	TWeakObjectPtr<const AActor> Actor;
	FRagdollDebugFrame Data;
	FAbilitySnapshot Ability;
	TArray<FCommand> LiveCommands;
	TArray<FCommand> PendingGeometry;
	TMap<FName, FString> LastSignals;
	uint64 LiveFrame = 0;
	uint64 RecordingSerial = 0;
	uint32 Dropped = 0;
	double UpdatedAt = 0.0;
	bool bDirty = false;
	bool bHasAbility = false;
};

TMap<TWeakObjectPtr<const AActor>, TSharedPtr<FObservation>> Observations;
FScope* CurrentScope = nullptr;
FDelegateHandle TickHandle;
FDelegateHandle CleanupHandle;

void Flush(const AActor* Actor, FObservation& Observation);

bool Matches(const AActor* Actor)
{
	return IsValid(Actor) && Actor->GetWorld() && Actor->GetWorld()->IsGameWorld();
}

TSharedRef<FObservation> Observe(const AActor* Actor)
{
	if (!Observations.Contains(Actor) && Observations.Num() >= MaxActors)
	{
		TWeakObjectPtr<const AActor> Oldest;
		double Time = MAX_dbl;
		for (const auto& Pair : Observations)
		{
			if (!Pair.Key.IsValid())
			{
				Oldest = Pair.Key;
				break;
			}
			if (Pair.Value->UpdatedAt < Time)
			{
				Oldest = Pair.Key;
				Time = Pair.Value->UpdatedAt;
			}
		}
		const TSharedPtr<FObservation> Evicted = Observations.FindRef(Oldest);
		if (Evicted && Evicted->bDirty && Matches(Oldest.Get()))
		{
			Flush(Oldest.Get(), *Evicted);
		}
		Observations.Remove(Oldest);
	}

	TSharedPtr<FObservation>& Entry = Observations.FindOrAdd(Actor);
	if (!Entry)
	{
		Entry = MakeShared<FObservation>();
	}

	const uint64 Serial = IMGRagdollDebugTrace::GetRecordingSerial();
	if (Serial != Entry->RecordingSerial)
	{
		Entry->RecordingSerial = Serial;
		Entry->LastSignals.Reset();
		Entry->Data.Events.Reset();
		Entry->Data.Placements.Reset();
		Entry->LiveCommands.Reset();
		Entry->PendingGeometry.Reset();
		Entry->Dropped = 0;
	}

	Entry->Actor = Actor;
	Entry->UpdatedAt = FPlatformTime::Seconds();
	return Entry.ToSharedRef();
}

void Snapshot(const AActor* Actor, FObservation& Observation)
{
	FRagdollDebugFrame& Data = Observation.Data;
	Data.Actor = Actor->GetName();
	Data.World = Actor->GetWorld()->GetName();
	Data.Role = Actor->GetLocalRole();
	Data.NetMode = Actor->GetNetMode();
	Data.Location = Actor->GetActorLocation();
	Data.Velocity = Actor->GetVelocity();
	Data.Dropped = static_cast<int32>(Observation.Dropped);
	Data.Frame = GFrameCounter;
	Data.Time = Actor->GetWorld()->GetTimeSeconds();
	Data.DeltaSeconds = Actor->GetWorld()->GetDeltaSeconds();

	// Reset dynamic fields before sampling live components.
	Data.Session = 0;
	Data.MovementRevision = 0;
	Data.ImpactRevision = 0;
	Data.RecoveryAttempt = 0;
	Data.RejectedAttempt = 0;
	Data.BodyReferenceSequence = 0;
	Data.MontageInstance = 0;
	Data.bActive = false;
	Data.bPredictedRecovery = false;
	Data.bApproved = false;
	Data.bSkipMontage = false;
	Data.bAwaitingAuthorityEnd = false;
	Data.StableSeconds = 0.f;
	Data.RequiredStableTime = 0.f;
	Data.EffectiveMaxLinearSpeed = 0.f;
	Data.EffectiveMaxAngularSpeed = 0.f;
	Data.GAStage.Reset();
	Data.AbilitySpec.Reset();
	Data.AbilityClassPath.Reset();
	Data.RecoveryWaitReason.Reset();
	Data.PredictionKey = 0;
	Data.Montage.Reset();
	Data.MontageAssetPath.Reset();
	Data.MontagePosition = 0.f;
	Data.MontageLength = 0.f;
	Data.MontagePhase = 0.f;
	Data.bBodyActive = false;
	Data.BodyIssue.Reset();
	Data.bFaceUp = false;
	Data.PelvisLocation = FVector::ZeroVector;
	Data.PelvisLinearVelocity = FVector::ZeroVector;
	Data.PelvisAngularSpeed = 0.f;
	Data.BoneSpeed = 0.f;
	Data.bHasCenterOfMass = false;
	Data.CenterOfMass = FVector::ZeroVector;
	Data.bHasCenterOfMassVelocity = false;
	Data.CenterOfMassVelocity = FVector::ZeroVector;
	Data.OwnerCorrectionRemaining = FVector::ZeroVector;
	Data.RecoveryPoseWeight = 0.f;
	Data.TimeToImpact = 0.f;
	Data.InjuryState.Reset();
	Data.Phase.Reset();
	Data.MovementMode.Reset();
	Data.MovementIssue.Reset();
	Data.EndReason.Reset();
	Data.bExternalTransition = false;
	Data.bHasApprovedPlacement = false;
	Data.ApprovedPlacement = FTransform::Identity;

	const ACharacter* Character = Cast<ACharacter>(Actor);
	const UIMGCharacterMovementComponent* Movement = Character
		? Cast<UIMGCharacterMovementComponent>(Character->GetCharacterMovement())
		: nullptr;
	const UIMGRagdollComponent* Ragdoll = UIMGRagdollComponent::FindRagdollComponent(Actor);

	if (Movement)
	{
		const FRagdollRepState& MoveState = Movement->GetRagdollMovementState();
		Data.Session = MoveState.Session;
		Data.MovementRevision = MoveState.Revision;
		Data.Phase = UEnum::GetValueAsString(MoveState.Phase);
		Data.MovementMode = UEnum::GetValueAsString(Movement->MovementMode.GetValue());
		Data.MovementIssue = UEnum::GetValueAsString(Movement->GetRagdollMovementIssue());
		Data.EndReason = UEnum::GetValueAsString(MoveState.EndReason);
		Data.bExternalTransition = MoveState.bExternalTransition;
		Data.bHasApprovedPlacement = MoveState.bHasRecovery;
		Data.bActive = MoveState.Phase != ERagdollPhase::Inactive;
		Data.bFaceUp = MoveState.bFaceUp;
		if (MoveState.bHasRecovery)
		{
			const FVector Up = -Movement->GetGravityDirection();
			const float Yaw = FRotator::DecompressAxisFromShort(MoveState.FacingYaw);
			const FQuat Rot = FQuat::FindBetweenNormals(FVector::UpVector, Up) * FQuat(FVector::UpVector, FMath::DegreesToRadians(Yaw));
			Data.ApprovedPlacement = FTransform(Rot, FRepMovement::RebaseOntoLocalOrigin(MoveState.AnchorLocation, Movement));
		}

		FRagdollBodyReference Ref;
		if (MoveState.Session != 0 && Movement->GetRagdollBodyReference(MoveState.Session, Ref))
		{
			Data.BodyReferenceSequence = Ref.Sequence;
		}
	}

	if (Ragdoll)
	{
		const FRagdollRecoveryRepState& Approval = Ragdoll->GetRecoveryApproval();
		Data.bBodyActive = Data.Session != 0 && Ragdoll->IsRagdollBodyActive(static_cast<int32>(Data.Session));
		Data.BodyIssue = UEnum::GetValueAsString(Ragdoll->GetRagdollBodyIssue());
		Data.bFaceUp = Ragdoll->IsFaceUp();
		Data.OwnerCorrectionRemaining = Ragdoll->GetBodyMovementOffset();
		Data.RecoveryPoseWeight = Ragdoll->GetRecoveryPoseWeight();

		const FRagdollAnimationProperties Props = Ragdoll->GetRagdollProperties();
		Data.BoneSpeed = Props.Speed;
		Data.bHasCenterOfMass = Props.bHasCenterOfMass;
		Data.CenterOfMass = Props.CenterOfMass;
		Data.bHasCenterOfMassVelocity = Props.bHasCenterOfMassVelocity;
		Data.CenterOfMassVelocity = Props.CenterOfMassVelocity;
		Data.TimeToImpact = Props.TimeToImpact;
		Data.InjuryState = UEnum::GetValueAsString(Props.InjuryState);

		FTransform PelvisTarget;
		bool bTargetFaceUp = false;
		if (Ragdoll->GetRagdollFollowTarget(PelvisTarget, bTargetFaceUp))
		{
			Data.PelvisLocation = PelvisTarget.GetLocation();
			Data.bFaceUp = bTargetFaceUp;
		}
		FVector LinVel = FVector::ZeroVector;
		FVector AngVel = FVector::ZeroVector;
		if (Ragdoll->GetRagdollBodyMotion(LinVel, AngVel))
		{
			Data.PelvisLinearVelocity = LinVel;
			Data.PelvisAngularSpeed = static_cast<float>(AngVel.Size());
		}

		if (Approval.Session != 0 && (Data.Session == 0 || Approval.Session == Data.Session))
		{
			Data.ImpactRevision = Approval.ImpactRevision;
			Data.RecoveryAttempt = Approval.Attempt;
			Data.RejectedAttempt = Approval.RejectedAttempt;
			Data.PredictionKey = Approval.ActivationKey;
			Data.bApproved = Approval.bApproved;
			Data.bSkipMontage = Approval.bSkipMontage;
			Data.MontageInstance = Approval.MontagePlayInstanceId;
			if (const UAnimMontage* Montage = Approval.Selection.Montage.Get())
			{
				Data.Montage = Montage->GetName();
				Data.MontageAssetPath = Montage->GetPathName();
				Data.MontageLength = Montage->GetPlayLength();
				const UAnimInstance* Anim = Character && Character->GetMesh()
					? Character->GetMesh()->GetAnimInstance()
					: nullptr;
				const FAnimMontageInstance* Instance = Anim ? Anim->GetActiveInstanceForMontage(Montage) : nullptr;
				if (!Instance && Data.bActive && Anim)
				{
					const FAnimMontageInstance* RootInstance = Anim->GetRootMotionMontageInstance();
					if (RootInstance && RootInstance->Montage == Montage)
					{
						Instance = RootInstance;
					}
				}
				Data.MontagePosition = Instance ? Instance->GetPosition() : 0.f;
				Data.MontagePhase = Data.MontageLength > 0.f ? Data.MontagePosition / Data.MontageLength : 0.f;
			}
		}
	}

	if (Observation.bHasAbility)
	{
		const FAbilitySnapshot& GA = Observation.Ability;
		Data.GAStage = GA.Stage;
		Data.AbilitySpec = GA.AbilitySpec;
		Data.AbilityClassPath = GA.AbilityClassPath;
		Data.RecoveryWaitReason = GA.RecoveryWaitReason;
		if (GA.PredictionKey != 0)
		{
			Data.PredictionKey = GA.PredictionKey;
		}
		if (GA.Session != 0 && Data.Session == 0)
		{
			Data.Session = GA.Session;
		}
		if (GA.ImpactRevision != 0)
		{
			Data.ImpactRevision = GA.ImpactRevision;
		}
		if (GA.Attempt != 0)
		{
			Data.RecoveryAttempt = GA.Attempt;
		}
		Data.bActive |= GA.bActive;
		Data.bPredictedRecovery = GA.bPredictedRecovery;
		Data.bAwaitingAuthorityEnd = GA.bAwaitingAuthorityEnd;
		Data.StableSeconds = GA.StableSeconds;
		Data.RequiredStableTime = GA.RequiredStableTime;
		Data.EffectiveMaxLinearSpeed = GA.EffectiveMaxLinearSpeed;
		Data.EffectiveMaxAngularSpeed = GA.EffectiveMaxAngularSpeed;
	}

	Data.Geometry = Observation.PendingGeometry;

	// Add live capsule / owner correction / approved placement geometry for active frames.
	if (Character && Movement && Data.bActive && Data.Geometry.Num() < MaxShapes)
	{
		if (const UCapsuleComponent* CapsuleComp = Character->GetCapsuleComponent())
		{
			FCommand Cap;
			Cap.Primitive = EPrimitive::Capsule;
			Cap.Stage = EStage::Movement;
			Cap.Start = Movement->UpdatedComponent->GetComponentLocation();
			Cap.Rotation = Movement->UpdatedComponent->GetComponentRotation();
			Cap.Size = CapsuleComp->GetScaledCapsuleHalfHeight();
			Cap.Radius = CapsuleComp->GetScaledCapsuleRadius();
			Cap.Color = FColor::Cyan;
			Cap.Session = Data.Session;
			Cap.Attempt = Data.RecoveryAttempt;
			Cap.Purpose = TEXT("Capsule");
			Data.Geometry.Add(Cap);

			if (Data.bHasApprovedPlacement && Movement->IsRagdollRecovering() && Data.Geometry.Num() + 2 <= MaxShapes)
			{
				FCommand Approved;
				Approved.Primitive = EPrimitive::Capsule;
				Approved.Stage = EStage::Placement;
				Approved.Start = Data.ApprovedPlacement.GetLocation();
				Approved.Rotation = Data.ApprovedPlacement.GetRotation().Rotator();
				Approved.Size = CapsuleComp->GetScaledCapsuleHalfHeight();
				Approved.Radius = CapsuleComp->GetScaledCapsuleRadius();
				Approved.Color = FColor::Orange;
				Approved.Session = Data.Session;
				Approved.Attempt = Data.RecoveryAttempt;
				Approved.Purpose = TEXT("ApprovedPlacement");
				Data.Geometry.Add(Approved);

				FCommand Link;
				Link.Primitive = EPrimitive::Line;
				Link.Stage = EStage::Placement;
				Link.Start = Approved.Start;
				Link.End = Cap.Start;
				Link.Color = FColor::Orange;
				Link.Session = Data.Session;
				Link.Attempt = Data.RecoveryAttempt;
				Data.Geometry.Add(Link);
			}
		}

		if (Data.bBodyActive && !Data.PelvisLocation.IsNearlyZero() && Data.Geometry.Num() < MaxShapes)
		{
			FCommand Pelvis;
			Pelvis.Primitive = EPrimitive::Point;
			Pelvis.Stage = EStage::Body;
			Pelvis.Start = Data.PelvisLocation;
			Pelvis.Size = DebugPointRadius;
			Pelvis.Color = FColor::Cyan;
			Pelvis.Session = Data.Session;
			Pelvis.Purpose = TEXT("Pelvis");
			Data.Geometry.Add(Pelvis);

			if (!Data.OwnerCorrectionRemaining.IsNearlyZero(0.5) && Data.Geometry.Num() < MaxShapes)
			{
				FCommand Corr;
				Corr.Primitive = EPrimitive::Arrow;
				Corr.Stage = EStage::Body;
				Corr.Start = Data.PelvisLocation;
				Corr.End = Data.PelvisLocation + Data.OwnerCorrectionRemaining;
				Corr.Color = FColor::Yellow;
				Corr.Session = Data.Session;
				Corr.Purpose = TEXT("OwnerCorrection");
				Data.Geometry.Add(Corr);
			}
		}
	}
}

void Flush(const AActor* Actor, FObservation& Observation)
{
	Snapshot(Actor, Observation);
	IMGRagdollDebugTrace::Output(Actor, Observation.Data);
	Observation.Data.Events.Reset();
	Observation.Data.Placements.Reset();
	Observation.PendingGeometry.Reset();
	Observation.bDirty = false;
}

void Submit(const UWorld* World, FCommand Command, ELifetime Lifetime, const AActor* ExplicitActor = nullptr)
{
	const AActor* Actor = ExplicitActor ? ExplicitActor : (CurrentScope ? CurrentScope->GetActor() : nullptr);
	if (!Matches(Actor) || (World && World != Actor->GetWorld()) || !IsObserving(Actor))
	{
		return;
	}
	if (Command.Start.ContainsNaN() || Command.End.ContainsNaN()
		|| Command.Rotation.ContainsNaN()
		|| !FMath::IsFinite(Command.Size) || !FMath::IsFinite(Command.Radius))
	{
		return;
	}

	const TSharedRef<FObservation> Handle = Observe(Actor);
	FObservation& Observation = Handle.Get();
	if (Lifetime == ELifetime::Live && Observation.LiveFrame != GFrameCounter)
	{
		Observation.LiveFrame = GFrameCounter;
		Observation.LiveCommands.Reset();
	}
	if (Lifetime == ELifetime::Live)
	{
		const bool bDuplicate = Observation.LiveCommands.ContainsByPredicate([&Command](const FCommand& Shape)
		{
			return Shape.Primitive == Command.Primitive
				&& Shape.Start == Command.Start
				&& Shape.End == Command.End
				&& Shape.Size == Command.Size
				&& Shape.Radius == Command.Radius;
		});
		if (bDuplicate)
		{
			return;
		}
		if (Observation.LiveCommands.Num() < MaxLiveCommands)
		{
			Observation.LiveCommands.Add(Command);
		}
	}
	if (Observation.PendingGeometry.Num() < MaxShapes)
	{
		Observation.PendingGeometry.Add(Command);
	}
	else
	{
		++Observation.Dropped;
	}
	Observation.bDirty = true;
}

void Tick(UWorld* World, ELevelTick TickType, float)
{
	if (!World || !World->IsGameWorld() || TickType == LEVELTICK_ViewportsOnly)
	{
		return;
	}
#if WITH_EDITOR
	if (World->bDebugPauseExecution)
	{
		return;
	}
#endif
	IMGRagdollDebugPresentation::Clear(World);

	TArray<TSharedPtr<FObservation>> Entries;
	Observations.GenerateValueArray(Entries);
	for (const TSharedPtr<FObservation>& Entry : Entries)
	{
		const AActor* Actor = Entry->Actor.Get();
		if (!Matches(Actor))
		{
			Observations.Remove(Entry->Actor);
			continue;
		}
		if (Actor->GetWorld() != World)
		{
			continue;
		}

		// Keep observing while ragdoll movement/body/GA is active even without discrete events this frame.
		const UIMGRagdollComponent* Ragdoll = UIMGRagdollComponent::FindRagdollComponent(Actor);
		const bool bActiveRagdoll = Entry->bHasAbility
			|| (Ragdoll && (Ragdoll->GetRagdollPhase() != ERagdollPhase::Inactive || Ragdoll->HasActiveRecoveryPoseBlend()));
		if (!Entry->bDirty && !bActiveRagdoll && FPlatformTime::Seconds() - Entry->UpdatedAt > 0.25)
		{
			Observations.Remove(Entry->Actor);
			continue;
		}

		if (bActiveRagdoll)
		{
			Entry->UpdatedAt = FPlatformTime::Seconds();
		}

		Flush(Actor, *Entry);
		IMGRagdollDebugPresentation::Draw(World, Entry->Data);
	}
}

void WorldCleanup(UWorld* World, bool, bool)
{
	IMGRagdollDebugPresentation::Clear(World);
	for (auto It = Observations.CreateIterator(); It; ++It)
	{
		if (!It.Key().IsValid() || It.Key()->GetWorld() == World)
		{
			It.RemoveCurrent();
		}
	}
}
} // namespace

void Startup()
{
	IMGRagdollDebugTrace::Startup();
	TickHandle = FWorldDelegates::OnWorldPostActorTick.AddStatic(&Tick);
	CleanupHandle = FWorldDelegates::OnWorldCleanup.AddStatic(&WorldCleanup);
}

void Shutdown()
{
	for (const auto& Pair : Observations)
	{
		if (const AActor* Actor = Pair.Key.Get())
		{
			IMGRagdollDebugPresentation::Clear(Actor->GetWorld());
		}
	}
	IMGRagdollDebugTrace::Shutdown();
	FWorldDelegates::OnWorldPostActorTick.Remove(TickHandle);
	FWorldDelegates::OnWorldCleanup.Remove(CleanupHandle);
	TickHandle.Reset();
	CleanupHandle.Reset();
	Observations.Reset();
}

bool IsObserving(const AActor* Actor)
{
	return Matches(Actor) && (IMGRagdollDebugTrace::IsRecording() || IMGRagdollDebugPresentation::IsShown());
}

bool IsEnabled()
{
	return CurrentScope && IsObserving(CurrentScope->GetActor());
}

void ReleaseActor(const AActor* Actor)
{
	if (!Actor)
	{
		return;
	}
	if (const TSharedPtr<FObservation>* Entry = Observations.Find(Actor))
	{
		if ((*Entry)->bDirty && Matches(Actor))
		{
			TSharedPtr<FObservation> Keep = *Entry;
			Flush(Actor, *Keep);
		}
	}
	Observations.Remove(Actor);
}

void FlushRecording()
{
	TArray<TSharedPtr<FObservation>> Entries;
	Observations.GenerateValueArray(Entries);
	for (const TSharedPtr<FObservation>& Entry : Entries)
	{
		if (Entry->bDirty && Matches(Entry->Actor.Get()))
		{
			Flush(Entry->Actor.Get(), *Entry);
		}
	}
}

FScope::FScope(const AActor* InActor, EPhase InPhase)
	: Actor(InActor)
	, Previous(CurrentScope)
	, Phase(InPhase)
{
	CurrentScope = this;
}

FScope::~FScope()
{
	check(CurrentScope == this);
	CurrentScope = Previous;
}

void UpdateAbilitySnapshot(const AActor* Actor, const FAbilitySnapshot& InSnapshot)
{
	if (!IsObserving(Actor))
	{
		return;
	}
	const TSharedRef<FObservation> Handle = Observe(Actor);
	Handle->Ability = InSnapshot;
	Handle->bHasAbility = true;
	Handle->bDirty = true;
}

void ClearAbilitySnapshot(const AActor* Actor)
{
	if (!Actor)
	{
		return;
	}
	if (const TSharedPtr<FObservation>* Entry = Observations.Find(Actor))
	{
		(*Entry)->bHasAbility = false;
		(*Entry)->Ability = FAbilitySnapshot();
	}
}

void Event(
	const AActor* Actor,
	const TCHAR* Name,
	const FString& Detail,
	bool bWarning,
	EStage Stage,
	const FString& AbilitySpec,
	int32 PredictionKey)
{
	if (!Actor && CurrentScope)
	{
		Actor = CurrentScope->GetActor();
	}
	if (!IsObserving(Actor))
	{
		return;
	}

	const TSharedRef<FObservation> Handle = Observe(Actor);
	FObservation& Observation = Handle.Get();

	// Deduplicate noisy repetitive wait/network signals until their payload changes.
	if (Stage == EStage::Network || FCString::Strcmp(Name, TEXT("RecoveryWait")) == 0
		|| FCString::Strcmp(Name, TEXT("MontagePrereqWait")) == 0)
	{
		const FName Key(Name);
		if (const FString* Last = Observation.LastSignals.Find(Key); Last && *Last == Detail)
		{
			return;
		}
		if (Observation.LastSignals.Num() >= 32 && !Observation.LastSignals.Contains(Key))
		{
			Observation.LastSignals.Reset();
		}
		Observation.LastSignals.Add(Key, Detail);
	}

	if (Observation.Data.Events.Num() >= MaxEvents)
	{
		++Observation.Dropped;
		return;
	}

	FRagdollDebugEvent& Value = Observation.Data.Events.AddDefaulted_GetRef();
	Value.Name = Name;
	Value.Detail = Detail;
	Value.Stage = Stage;
	Value.Phase = CurrentScope ? CurrentScope->GetPhase() : EPhase::External;
	Value.Time = Actor->GetWorld()->GetTimeSeconds();
	Value.bWarning = bWarning;
	Value.AbilitySpec = AbilitySpec;
	Value.PredictionKey = PredictionKey;

	if (const ACharacter* Character = Cast<ACharacter>(Actor))
	{
		if (const UIMGCharacterMovementComponent* Movement = Cast<UIMGCharacterMovementComponent>(Character->GetCharacterMovement()))
		{
			const FRagdollRepState& MoveState = Movement->GetRagdollMovementState();
			Value.Session = MoveState.Session;
			Value.MovementRevision = MoveState.Revision;
			Value.bActive = MoveState.Phase != ERagdollPhase::Inactive;
			FRagdollBodyReference Ref;
			if (MoveState.Session != 0 && Movement->GetRagdollBodyReference(MoveState.Session, Ref))
			{
				Value.BodyReferenceSequence = Ref.Sequence;
			}
		}
	}
	if (const UIMGRagdollComponent* Ragdoll = UIMGRagdollComponent::FindRagdollComponent(Actor))
	{
		const FRagdollRecoveryRepState& Approval = Ragdoll->GetRecoveryApproval();
		if (Approval.Session != 0 && (Value.Session == 0 || Approval.Session == Value.Session))
		{
			Value.Attempt = Approval.Attempt;
			Value.ImpactRevision = Approval.ImpactRevision;
			Value.MontageInstance = Approval.MontagePlayInstanceId;
			if (Value.PredictionKey == 0)
			{
				Value.PredictionKey = Approval.ActivationKey;
			}
		}
	}
	if (Observation.bHasAbility)
	{
		if (Value.AbilitySpec.IsEmpty())
		{
			Value.AbilitySpec = Observation.Ability.AbilitySpec;
		}
		if (Value.PredictionKey == 0)
		{
			Value.PredictionKey = Observation.Ability.PredictionKey;
		}
		if (Value.Attempt == 0)
		{
			Value.Attempt = Observation.Ability.Attempt;
		}
		if (Value.ImpactRevision == 0)
		{
			Value.ImpactRevision = Observation.Ability.ImpactRevision;
		}
	}

	Observation.bDirty = true;
}

void PlacementCandidate(
	const AActor* Actor,
	const FTransform& Transform,
	ERagdollIssue Issue,
	const FVector& BodyLocalOffset,
	const FVector& BodyLocation,
	bool bHasBodyLocation,
	const TCHAR* Label)
{
	if (!IsObserving(Actor))
	{
		return;
	}

	const TSharedRef<FObservation> Handle = Observe(Actor);
	FObservation& Observation = Handle.Get();
	const bool bAccepted = Issue == ERagdollIssue::None;
	const FColor Color = bAccepted ? FColor::Green : FColor::Red;
	const FVector MatchedBodyLocation = bHasBodyLocation ? Transform.TransformPosition(BodyLocalOffset) : FVector::ZeroVector;

	if (Observation.Data.Placements.Num() < MaxPlacements)
	{
		FRagdollDebugPlacement& Entry = Observation.Data.Placements.AddDefaulted_GetRef();
		if (const UIMGRagdollComponent* Ragdoll = UIMGRagdollComponent::FindRagdollComponent(Actor))
		{
			Entry.Session = static_cast<uint32>(Ragdoll->GetRagdollSession());
			Entry.Attempt = Ragdoll->GetRecoveryApproval().Attempt;
		}
		Entry.Phase = CurrentScope ? CurrentScope->GetPhase() : EPhase::Placement;
		Entry.Label = Label;
		Entry.Issue = UEnum::GetValueAsString(Issue);
		Entry.bAccepted = bAccepted;
		Entry.Transform = Transform;
		Entry.BodyLocalOffset = BodyLocalOffset;
		Entry.BodyLocation = BodyLocation;
		Entry.MatchedBodyLocation = MatchedBodyLocation;
	}
	else
	{
		++Observation.Dropped;
	}

	const ACharacter* Character = Cast<ACharacter>(Actor);
	const UCapsuleComponent* CapsuleComp = Character ? Character->GetCapsuleComponent() : nullptr;
	if (CapsuleComp)
	{
		FScope Scope(Actor, EPhase::Placement);
		const UWorld* World = Actor->GetWorld();
		Capsule(World, Transform.GetLocation(), CapsuleComp->GetScaledCapsuleHalfHeight(),
			CapsuleComp->GetScaledCapsuleRadius(), Transform.GetRotation().Rotator(), Color,
			ELifetime::Snapshot, EStage::Placement, Label);
		Line(World, CapsuleComp->GetComponentLocation(), Transform.GetLocation(), Color, 1.f,
			ELifetime::Snapshot, EStage::Placement);
		if (bHasBodyLocation)
		{
			Point(World, BodyLocation, FColor::Cyan, DebugPointRadius, ELifetime::Snapshot, EStage::Placement);
			Point(World, MatchedBodyLocation, FColor::Yellow, DebugPointRadius, ELifetime::Snapshot, EStage::Placement);
			Line(World, BodyLocation, MatchedBodyLocation, Color, 1.f, ELifetime::Snapshot, EStage::Placement);
			Line(World, MatchedBodyLocation, Transform.GetLocation(), Color, 1.f, ELifetime::Snapshot, EStage::Placement);
		}
	}
	Observation.bDirty = true;
}

void Line(const UWorld* World, const FVector& Start, const FVector& End, const FColor& Color,
	float Thickness, ELifetime Lifetime, EStage Stage)
{
	FCommand Command;
	Command.Primitive = EPrimitive::Line;
	Command.Start = Start;
	Command.End = End;
	Command.Color = Color;
	Command.Thickness = Thickness;
	Command.Stage = Stage;
	Submit(World, Command, Lifetime);
}

void Arrow(const UWorld* World, const FVector& Start, const FVector& End, const FColor& Color,
	ELifetime Lifetime, EStage Stage)
{
	FCommand Command;
	Command.Primitive = EPrimitive::Arrow;
	Command.Start = Start;
	Command.End = End;
	Command.Color = Color;
	Command.Stage = Stage;
	Submit(World, Command, Lifetime);
}

void Point(const UWorld* World, const FVector& Location, const FColor& Color,
	float Size, ELifetime Lifetime, EStage Stage)
{
	FCommand Command;
	Command.Primitive = EPrimitive::Point;
	Command.Start = Location;
	Command.Size = Size;
	Command.Color = Color;
	Command.Stage = Stage;
	Submit(World, Command, Lifetime);
}

void Sphere(const UWorld* World, const FVector& Center, float Radius, const FColor& Color,
	ELifetime Lifetime, EStage Stage)
{
	FCommand Command;
	Command.Primitive = EPrimitive::Sphere;
	Command.Start = Center;
	Command.Size = Radius;
	Command.Color = Color;
	Command.Stage = Stage;
	Submit(World, Command, Lifetime);
}

void Capsule(const UWorld* World, const FVector& Center, float HalfHeight, float Radius,
	const FRotator& Rotation, const FColor& Color, ELifetime Lifetime, EStage Stage, const TCHAR* Purpose)
{
	FCommand Command;
	Command.Primitive = EPrimitive::Capsule;
	Command.Start = Center;
	Command.Rotation = Rotation;
	Command.Size = HalfHeight;
	Command.Radius = Radius;
	Command.Color = Color;
	Command.Stage = Stage;
	Command.Purpose = Purpose;
	Submit(World, Command, Lifetime);
}

void LimbContact(
	const AActor* Actor,
	const FVector& PreIKPos,
	const FVector* TargetPos,
	const FVector* ProbeStart,
	const FVector* ProbeEnd,
	float ProbeRadius,
	const FVector* HitPoint,
	const FVector* HitNormal,
	const FColor& ContactColor,
	const FColor& SideColor)
{
	if (!IsObserving(Actor))
	{
		return;
	}
	FScope Scope(Actor, EPhase::Recovery);
	const UWorld* World = Actor->GetWorld();
	Sphere(World, PreIKPos, DebugPointRadius, FColor::Cyan, ELifetime::Live, EStage::Grounding);
	if (TargetPos)
	{
		Sphere(World, *TargetPos, DebugPointRadius, ContactColor, ELifetime::Live, EStage::Grounding);
		Line(World, PreIKPos, *TargetPos, ContactColor, 1.f, ELifetime::Live, EStage::Grounding);
	}
	if (ProbeStart && ProbeEnd)
	{
		Line(World, *ProbeStart, *ProbeEnd, ContactColor, 1.f, ELifetime::Live, EStage::Grounding);
		if (ProbeRadius > 0.f)
		{
			Sphere(World, *ProbeStart, ProbeRadius, SideColor, ELifetime::Live, EStage::Grounding);
			Sphere(World, *ProbeEnd, ProbeRadius, SideColor, ELifetime::Live, EStage::Grounding);
		}
	}
	if (HitPoint && HitNormal && !HitPoint->ContainsNaN() && !HitNormal->ContainsNaN())
	{
		Sphere(World, *HitPoint, DebugPointRadius, ContactColor, ELifetime::Live, EStage::Grounding);
		Arrow(World, *HitPoint, *HitPoint + *HitNormal * DebugNormalLength, ContactColor, ELifetime::Live, EStage::Grounding);
	}
}

void GroundingProbe(
	const AActor* Actor,
	const FVector& Start,
	const FVector& End,
	float Radius,
	bool bHit,
	const FVector& HitPoint,
	const FVector& HitNormal)
{
	if (!IsObserving(Actor))
	{
		return;
	}
	FScope Scope(Actor, EPhase::Recovery);
	const UWorld* World = Actor->GetWorld();
	Line(World, Start, End, bHit ? FColor::Green : FColor::Red, 1.f, ELifetime::Live, EStage::Grounding);
	if (bHit)
	{
		Sphere(World, HitPoint, Radius, FColor::Yellow, ELifetime::Live, EStage::Grounding);
		Arrow(World, HitPoint, HitPoint + HitNormal * DebugNormalLength, FColor::Yellow, ELifetime::Live, EStage::Grounding);
	}
}

void GroundingPlane(const AActor* Actor, const FVector& Origin, const FVector& Normal)
{
	if (!IsObserving(Actor))
	{
		return;
	}
	FScope Scope(Actor, EPhase::Recovery);
	Arrow(Actor->GetWorld(), Origin, Origin + Normal * (DebugNormalLength * 2.f), FColor::White, ELifetime::Live, EStage::Grounding);
}
} // namespace IMGRagdollDebug
#endif
