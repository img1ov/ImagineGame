#include "Character/IMGCharacterMovementComponent.h"

#include "GameFramework/Character.h"
#include "Components/CapsuleComponent.h"
#include "Engine/ReplicatedState.h"
#include "Engine/World.h"
#include "Templates/UnrealTemplate.h"

namespace IMGMovementNet
{
	constexpr double LocomotionBasePositionTolerance = 6.0;
	constexpr double LocomotionSpeedToleranceSeconds = 0.025;
	constexpr double LocomotionMaxPositionTolerance = 18.0;
	constexpr double AnimRootMotionPositionTolerance = 20.0;
	constexpr double RagdollFollowPositionTolerance = 30.0;
	constexpr double RagdollTargetToleranceFraction = 0.25;

	static uint8 QuantizeInputMagnitude(const FVector& InputAcceleration, float MaxAcceleration)
	{
		if (!FMath::IsFinite(MaxAcceleration) || MaxAcceleration <= UE_SMALL_NUMBER || InputAcceleration.ContainsNaN())
		{
			return 0;
		}
		return static_cast<uint8>(FMath::RoundToInt(FMath::Clamp(InputAcceleration.Size() / MaxAcceleration, 0.0, 1.0) * 255.0));
	}
}

void FMovementRequestRuntime::ResetHistory()
{
	if (++Generation == 0)
	{
		++Generation;
	}
	bHasRequest = false;
	Request = 0;
	RequestInput = FVector::ZeroVector;
	InputMagnitude = 0;
	bHasRequestInput = false;
	Context = FMovementSimulationContext();
	AuthorityContext = FMovementSimulationContext();
	AuthorityContextGeneration = 0;
	bContextApplied = false;
	ParameterHash = 0;
	ContextTimeStamp = 0.f;
	SimulationTimeRemaining = 0.f;
	bPhysicsEntryPrepared = false;
	PreparedPhysicsMode = 0;
	PreparedVelocity = FVector::ZeroVector;
	PreparedAcceleration = FVector::ZeroVector;
	PreparedRotation = FQuat::Identity;
	AdjustmentContext = FMovementSimulationContext();
	AdjustmentGeneration = 0;
	AdjustmentTimeStamp = 0.f;
}

class FSavedMove_IMG final : public FSavedMove_Character
{
public:
	EIMGStance SavedStance = EIMGStance::Stand;
	uint8 SavedInputMagnitude = 0;
	bool bSavedHasMovementRequest = false;
	uint8 SavedMovementRequest = 0;
	uint32 SavedMovementRequestGeneration = 0;
	FMovementSimulationContext SavedMovementContext;
	FCharacterMovementParameters SavedMovementParameters;
	uint32 SavedMovementParameterHash = 0;
	float SavedBrakingFriction = 0.f;
	float SavedBrakingFrictionFactor = 0.f;
	bool bSavedUseSeparateBrakingFriction = false;
	FRagdollMovementInput SavedRagdollInput;
	FRagdollRepState SavedRagdollState;
	uint32 SavedRecoveryPredictionAttempt = 0;
	TArray<FMovementReplaySetup> SavedReplaySetups;
	TArray<FMovementReplayRestore> ReplayRestores;

	virtual void Clear() override
	{
		FSavedMove_Character::Clear();
		SavedStance = EIMGStance::Stand;
		SavedInputMagnitude = 0;
		bSavedHasMovementRequest = false;
		SavedMovementRequest = 0;
		SavedMovementRequestGeneration = 0;
		SavedMovementContext = FMovementSimulationContext();
		SavedMovementParameters = FCharacterMovementParameters();
		SavedMovementParameterHash = 0;
		SavedBrakingFriction = 0.f;
		SavedBrakingFrictionFactor = 0.f;
		bSavedUseSeparateBrakingFriction = false;
		SavedRagdollInput = FRagdollMovementInput();
		SavedRagdollState = FRagdollRepState();
		SavedRecoveryPredictionAttempt = 0;
		SavedReplaySetups.Reset();
		ReplayRestores.Reset();
	}

	virtual uint8 GetCompressedFlags() const override
	{
		uint8 Flags = FSavedMove_Character::GetCompressedFlags();
		Flags |= (SavedStance == EIMGStance::Crawl) ? FLAG_Custom_1 : 0;
		return Flags;
	}

	virtual bool CanCombineWith(const FSavedMovePtr& NewMove, ACharacter* Character, float MaxDelta) const override
	{
		const FSavedMove_IMG* OtherMove = static_cast<const FSavedMove_IMG*>(NewMove.Get());
		return bSavedHasMovementRequest == OtherMove->bSavedHasMovementRequest
			&& SavedMovementRequest == OtherMove->SavedMovementRequest
			&& SavedMovementRequestGeneration == OtherMove->SavedMovementRequestGeneration
			&& SavedMovementContext.Revision == OtherMove->SavedMovementContext.Revision
			&& SavedMovementContext.HasSameParameters(OtherMove->SavedMovementContext)
			&& SavedMovementContext.SimulationState == OtherMove->SavedMovementContext.SimulationState
			&& SavedRagdollInput.Session == 0 && OtherMove->SavedRagdollInput.Session == 0
			&& SavedRagdollState.Session == OtherMove->SavedRagdollState.Session
			&& SavedRagdollState.Revision == OtherMove->SavedRagdollState.Revision
			&& SavedRagdollState.Phase == OtherMove->SavedRagdollState.Phase
			&& SavedStance == OtherMove->SavedStance && SavedInputMagnitude == OtherMove->SavedInputMagnitude
			&& (bSavedHasMovementRequest || SavedMovementParameters.Equals(OtherMove->SavedMovementParameters, false))
			&& SavedBrakingFriction == OtherMove->SavedBrakingFriction
			&& SavedBrakingFrictionFactor == OtherMove->SavedBrakingFrictionFactor
			&& bSavedUseSeparateBrakingFriction == OtherMove->bSavedUseSeparateBrakingFriction
			&& FSavedMove_Character::CanCombineWith(NewMove, Character, MaxDelta);
	}

	virtual bool IsImportantMove(const FSavedMovePtr& LastAckedMove) const override
	{
		if (!LastAckedMove.IsValid())
		{
			return true;
		}
		const FSavedMove_IMG* LastMove = static_cast<const FSavedMove_IMG*>(LastAckedMove.Get());
		return bSavedHasMovementRequest != LastMove->bSavedHasMovementRequest
			|| SavedMovementRequest != LastMove->SavedMovementRequest
			|| SavedMovementRequestGeneration != LastMove->SavedMovementRequestGeneration
			|| SavedMovementContext.Revision != LastMove->SavedMovementContext.Revision
			|| !SavedMovementContext.HasSameParameters(LastMove->SavedMovementContext)
			|| SavedInputMagnitude != LastMove->SavedInputMagnitude
			|| SavedRagdollInput.Session != LastMove->SavedRagdollInput.Session
			|| SavedRagdollState.Session != LastMove->SavedRagdollState.Session
			|| SavedRagdollState.Revision != LastMove->SavedRagdollState.Revision
			|| SavedRagdollState.Phase != LastMove->SavedRagdollState.Phase
			|| SavedRagdollInput.Status != LastMove->SavedRagdollInput.Status
			|| (SavedRagdollInput.IsValid()
				&& (SavedRagdollInput.PelvisLocation != LastMove->SavedRagdollInput.PelvisLocation
					|| SavedRagdollInput.PelvisVelocity != LastMove->SavedRagdollInput.PelvisVelocity
					|| SavedRagdollInput.CapsuleHeightOffset != LastMove->SavedRagdollInput.CapsuleHeightOffset
					|| SavedRagdollInput.FacingYaw != LastMove->SavedRagdollInput.FacingYaw
					|| SavedRagdollInput.bFaceUp != LastMove->SavedRagdollInput.bFaceUp))
			|| FSavedMove_Character::IsImportantMove(LastAckedMove);
	}

	virtual void SetMoveFor(ACharacter* Character, float InDeltaTime, FVector const& NewAccel, FNetworkPredictionData_Client_Character& ClientData) override
	{
		FSavedMove_Character::SetMoveFor(Character, InDeltaTime, NewAccel, ClientData);
		UIMGCharacterMovementComponent* Movement = CastChecked<UIMGCharacterMovementComponent>(Character->GetCharacterMovement());
		FMovementRequestRuntime& Runtime = Movement->MovementRequestRuntime;

		SavedReplaySetups.Reset();
		Movement->MovementReplayCapture.Broadcast(*this, SavedReplaySetups);
		bForceNoCombine |= !SavedReplaySetups.IsEmpty();

		// Match the rounded acceleration that ReplicateMoveToServer will use for the initial prediction.
		SavedInputMagnitude = IMGMovementNet::QuantizeInputMagnitude(Acceleration, Movement->GetMaxAcceleration());
		bSavedHasMovementRequest = Runtime.bHasRequest && Movement->HasMovementRequestProvider();
		SavedMovementRequest = bSavedHasMovementRequest ? Runtime.Request : 0;
		SavedMovementRequestGeneration = Runtime.Generation;
		SavedMovementContext = bSavedHasMovementRequest ? Runtime.Context : FMovementSimulationContext();
		if (bSavedHasMovementRequest)
		{
			// Use the same rounded direction and input strength as the packed move, before any rewind.
			Runtime.RequestInput = Acceleration;
			Runtime.InputMagnitude = SavedInputMagnitude;
			Runtime.bHasRequestInput = true;
		}

		SavedMovementParameters = FCharacterMovementParameters::Capture(*Movement);
		SavedBrakingFriction = Movement->BrakingFriction;
		SavedBrakingFrictionFactor = Movement->BrakingFrictionFactor;
		bSavedUseSeparateBrakingFriction = Movement->bUseSeparateBrakingFriction;
		SavedStance = Movement->GetDesiredStance();
		SavedRagdollState = Movement->ActiveRagdollState;
		SavedRecoveryPredictionAttempt = Movement->RagdollRuntime.RecoveryPredictionAttempt;
		SavedRagdollInput = Movement->CaptureRagdollInput();
		Movement->RagdollMode.Input = SavedRagdollInput;
		bForceNoCombine |= SavedRagdollState.Phase != ERagdollPhase::Inactive;
	}

	virtual void PrepMoveFor(ACharacter* Character) override
	{
		FSavedMove_Character::PrepMoveFor(Character);
		UIMGCharacterMovementComponent* Movement = CastChecked<UIMGCharacterMovementComponent>(Character->GetCharacterMovement());
		Movement->PrepareRagdollReplayMove(SavedRagdollState, StartPackedMovementMode, SavedRecoveryPredictionAttempt);
		if (Movement->RagdollRuntime.bSkipReplayMove)
		{
			return;
		}
		for (const FMovementReplaySetup& Setup : SavedReplaySetups)
		{
			ReplayRestores.Add(Setup());
		}

		FMovementRequestRuntime& Runtime = Movement->MovementRequestRuntime;
		Runtime.bHasRequest = Movement->HasMovementRequestProvider()
			&& bSavedHasMovementRequest
			&& SavedMovementRequestGeneration == Runtime.Generation;
		Runtime.Request = Runtime.bHasRequest ? SavedMovementRequest : 0;
		if (Runtime.bHasRequest && Runtime.Context.SimulationState.Num() == SavedMovementContext.SimulationState.Num())
		{
			// Replay continues from the authority baseline and then the preceding replayed move.
			SavedMovementContext.SimulationState = Runtime.Context.SimulationState;
		}
		Runtime.Context = Runtime.bHasRequest ? SavedMovementContext : FMovementSimulationContext();
		Movement->ResolveMovementContext(Runtime.Context);

		// An unloaded provider's old moves must not undo its parameter cleanup.
		if (!bSavedHasMovementRequest || Runtime.bHasRequest)
		{
			SavedMovementParameters.Apply(*Movement, Runtime.bHasRequest);
		}
		Movement->BrakingFriction = SavedBrakingFriction;
		Movement->BrakingFrictionFactor = SavedBrakingFrictionFactor;
		Movement->bUseSeparateBrakingFriction = bSavedUseSeparateBrakingFriction;
		Movement->SetDesiredStanceFromMove(SavedStance);
		Movement->RagdollMode.Input = SavedRagdollInput;
	}

	virtual void CombineWith(const FSavedMove_Character* OldMove, ACharacter* Character,
		APlayerController* PC, const FVector& OldStartLocation) override
	{
		FSavedMove_Character::CombineWith(OldMove, Character, PC, OldStartLocation);
		const FSavedMove_IMG& PreviousMove = static_cast<const FSavedMove_IMG&>(*OldMove);
		UIMGCharacterMovementComponent* Movement = CastChecked<UIMGCharacterMovementComponent>(Character->GetCharacterMovement());
		if (bSavedHasMovementRequest && SavedMovementRequestGeneration == Movement->MovementRequestRuntime.Generation
			&& Movement->HasMovementRequestProvider())
		{
			SavedMovementContext.SimulationState = PreviousMove.SavedMovementContext.SimulationState;
			Movement->MovementRequestRuntime.Context.SimulationState = SavedMovementContext.SimulationState;
		}
	}

	virtual void PostUpdate(ACharacter* Character, EPostUpdateMode PostUpdateMode) override
	{
		if (PostUpdateMode == PostUpdate_Replay)
		{
			for (int32 Index = ReplayRestores.Num() - 1; Index >= 0; --Index)
			{
				if (ReplayRestores[Index])
				{
					ReplayRestores[Index]();
				}
			}
			ReplayRestores.Reset();
		}

		FSavedMove_Character::PostUpdate(Character, PostUpdateMode);
		const UIMGCharacterMovementComponent* Movement = CastChecked<UIMGCharacterMovementComponent>(Character->GetCharacterMovement());
		const FMovementRequestRuntime& Runtime = Movement->MovementRequestRuntime;
		SavedMovementParameterHash = Runtime.bContextApplied
			&& bSavedHasMovementRequest
			&& SavedMovementRequestGeneration == Runtime.Generation
			? Runtime.ParameterHash
			: 0;
	}
};

namespace IMGMovementNet
{
	static bool IsLocomotionMode(uint8 PackedMode, const UCharacterMovementComponent& Movement)
	{
		TEnumAsByte<EMovementMode> Mode;
		TEnumAsByte<EMovementMode> GroundMode;
		uint8 CustomMode = 0;
		Movement.UnpackNetworkMovementMode(PackedMode, Mode, CustomMode, GroundMode);
		return Mode == MOVE_Walking || Mode == MOVE_NavWalking || Mode == MOVE_Falling;
	}

	static bool CanResendLocomotionMove(const FSavedMove_Character& Move, const UCharacterMovementComponent& Movement)
	{
		const FSavedMove_IMG& IMGMove = static_cast<const FSavedMove_IMG&>(Move);
		return !Move.bOldTimeStampBeforeReset
			&& IsLocomotionMode(Move.StartPackedMovementMode, Movement) && IsLocomotionMode(Move.EndPackedMovementMode, Movement)
			&& !Move.RootMotionMontage.IsValid() && !Move.RootMotionMovement.bHasRootMotion
			&& !Move.SavedRootMotion.HasActiveRootMotionSources()
			&& !MovementBaseUtility::IsDynamicBase(&Move.StartMovementBaseInterfaceData)
			&& !MovementBaseUtility::IsDynamicBase(&Move.EndMovementBaseInterfaceData)
			&& IMGMove.bSavedHasMovementRequest && IMGMove.SavedReplaySetups.IsEmpty()
			&& IMGMove.SavedRagdollState.Phase == ERagdollPhase::Inactive;
	}
}

class FNetworkPredictionData_Client_IMG final : public FNetworkPredictionData_Client_Character
{
public:
	explicit FNetworkPredictionData_Client_IMG(const UCharacterMovementComponent& Movement)
		: FNetworkPredictionData_Client_Character(Movement)
	{
	}

	virtual FSavedMovePtr AllocateNewMove() override
	{
		return FSavedMovePtr(new FSavedMove_IMG());
	}

	virtual void FreeMove(const FSavedMovePtr& Move) override
	{
		if (Move.IsValid())
		{
			static_cast<FSavedMove_IMG*>(Move.Get())->SavedReplaySetups.Reset();
		}
		FNetworkPredictionData_Client_Character::FreeMove(Move);
	}
};

void FIMGCharacterNetworkMoveData::ClientFillNetworkMoveData(const FSavedMove_Character& ClientMove, ENetworkMoveType MoveType)
{
	FCharacterNetworkMoveData::ClientFillNetworkMoveData(ClientMove, MoveType);
	const FSavedMove_IMG& IMGMove = static_cast<const FSavedMove_IMG&>(ClientMove);
	InputMagnitude = IMGMove.SavedInputMagnitude;
	bHasMovementRequest = IMGMove.bSavedHasMovementRequest;
	MovementRequest = IMGMove.SavedMovementRequest;
	MovementContextRevision = IMGMove.SavedMovementContext.Revision;
	MovementContextGeneration = IMGMove.SavedMovementRequestGeneration;
	MovementContextHash = IMGMove.SavedMovementContext.GetParameterHash();
	MovementParameterHash = IMGMove.SavedMovementParameterHash;
	RagdollInput = IMGMove.SavedRagdollInput;
}

bool FIMGCharacterNetworkMoveData::Serialize(
	UCharacterMovementComponent& CharacterMovement,
	FArchive& Ar,
	UPackageMap* PackageMap,
	ENetworkMoveType MoveType)
{
	const bool bBaseSuccess = FCharacterNetworkMoveData::Serialize(CharacterMovement, Ar, PackageMap, MoveType);
	Ar << InputMagnitude;
	Ar.SerializeBits(&bHasMovementRequest, 1);
	if (bHasMovementRequest)
	{
		Ar << MovementRequest;
		Ar.SerializeIntPacked(MovementContextRevision);
		Ar.SerializeIntPacked(MovementContextGeneration);
		Ar << MovementContextHash;
		Ar << MovementParameterHash;
		if (MovementContextRevision == 0 || MovementContextGeneration == 0)
		{
			Ar.SetError();
		}
	}
	else if (Ar.IsLoading())
	{
		MovementRequest = 0;
		MovementContextRevision = 0;
		MovementContextGeneration = 0;
		MovementContextHash = 0;
		MovementParameterHash = 0;
	}

	bool bSuccess = true;
	RagdollInput.NetSerialize(Ar, PackageMap, bSuccess);
	return bBaseSuccess && bSuccess && !Ar.IsError();
}

FIMGCharacterNetworkMoveDataContainer::FIMGCharacterNetworkMoveDataContainer()
{
	NewMoveData = &Moves[0];
	PendingMoveData = &Moves[1];
	OldMoveData = &Moves[2];
}

void FIMGCharacterNetworkMoveDataContainer::FillRedundantMoves(
	const FSavedMove_Character& NewMove, const FSavedMove_Character* PendingMove,
	const FNetworkPredictionData_Client_Character& ClientData, const UCharacterMovementComponent& Movement)
{
	NumRedundantMoves = 0;
	if (!IMGMovementNet::CanResendLocomotionMove(NewMove, Movement)
		|| (PendingMove && !IMGMovementNet::CanResendLocomotionMove(*PendingMove, Movement)))
	{
		return;
	}

	const FSavedMove_IMG& LatestMove = static_cast<const FSavedMove_IMG&>(NewMove);
	const float FirstTimeStamp = PendingMove ? PendingMove->TimeStamp : NewMove.TimeStamp;
	int32 LastIndex = ClientData.SavedMoves.Num() - 1;
	while (LastIndex >= 0 && ClientData.SavedMoves[LastIndex]->TimeStamp >= FirstTimeStamp)
	{
		--LastIndex;
	}
	int32 FirstIndex = LastIndex + 1;
	while (FirstIndex > 0 && LastIndex - FirstIndex + 1 < MaxRedundantMoves)
	{
		const FSavedMove_IMG& Candidate = static_cast<const FSavedMove_IMG&>(*ClientData.SavedMoves[FirstIndex - 1]);
		if (!IMGMovementNet::CanResendLocomotionMove(Candidate, Movement)
			|| Candidate.SavedMovementRequestGeneration != LatestMove.SavedMovementRequestGeneration
			|| Candidate.SavedRagdollState.Session != LatestMove.SavedRagdollState.Session
			|| Candidate.SavedRagdollState.Revision != LatestMove.SavedRagdollState.Revision
			|| !Candidate.SavedMovementContext.HasSameParameters(LatestMove.SavedMovementContext))
		{
			break;
		}
		--FirstIndex;
	}
	for (int32 Index = FirstIndex; Index <= LastIndex; ++Index)
	{
		RedundantMoves[NumRedundantMoves++].ClientFillNetworkMoveData(
			*ClientData.SavedMoves[Index], FCharacterNetworkMoveData::ENetworkMoveType::OldMove);
	}
}

bool FIMGCharacterNetworkMoveDataContainer::Serialize(
	UCharacterMovementComponent& CharacterMovement, FArchive& Ar, UPackageMap* PackageMap)
{
	if (!FCharacterNetworkMoveDataContainer::Serialize(CharacterMovement, Ar, PackageMap))
	{
		return false;
	}

	static_assert(MaxRedundantMoves < (1 << 4));
	Ar.SerializeBits(&NumRedundantMoves, 4);
	if (NumRedundantMoves > MaxRedundantMoves)
	{
		Ar.SetError();
		return false;
	}

	bool bSuccess = true;
	float PreviousTimeStamp = 0.f;
	const float FirstTimeStamp = bHasPendingMove ? PendingMoveData->TimeStamp : NewMoveData->TimeStamp;
	if (NumRedundantMoves > 0 && (!FMath::IsFinite(FirstTimeStamp) || FirstTimeStamp <= 0.f))
	{
		Ar.SetError();
		return false;
	}
	for (uint8 Index = 0; Index < NumRedundantMoves; ++Index)
	{
		FIMGCharacterNetworkMoveData& Move = RedundantMoves[Index];
		if (Ar.IsLoading())
		{
			Move = FIMGCharacterNetworkMoveData();
			Move.NetworkMoveType = FCharacterNetworkMoveData::ENetworkMoveType::OldMove;
			Move.bHasMovementRequest = true;
		}
		// Ground/air inputs without a dynamic base need no client location or extra context snapshot.
		Ar << Move.TimeStamp;
		bool bFieldSuccess = true;
		Move.Acceleration.NetSerialize(Ar, PackageMap, bFieldSuccess);
		bSuccess &= bFieldSuccess;
		Move.ControlRotation.NetSerialize(Ar, PackageMap, bFieldSuccess);
		bSuccess &= bFieldSuccess;
		Ar << Move.CompressedMoveFlags;
		Ar << Move.InputMagnitude;
		Ar << Move.MovementRequest;
		Ar << Move.MovementMode;
		if (!FMath::IsFinite(Move.TimeStamp) || Move.TimeStamp <= PreviousTimeStamp || Move.TimeStamp >= FirstTimeStamp
			|| !IMGMovementNet::IsLocomotionMode(Move.MovementMode, CharacterMovement))
		{
			Ar.SetError();
			return false;
		}
		PreviousTimeStamp = Move.TimeStamp;
	}
	return bSuccess && !Ar.IsError();
}

void FIMGCharacterMoveResponseDataContainer::ServerFillResponseData(
	const UCharacterMovementComponent& CharacterMovement,
	const FClientAdjustment& PendingAdjustment)
{
	FCharacterMoveResponseDataContainer::ServerFillResponseData(CharacterMovement, PendingAdjustment);
	const UIMGCharacterMovementComponent& Movement = *CastChecked<const UIMGCharacterMovementComponent>(&CharacterMovement);
	const FMovementRequestRuntime& RequestRuntime = Movement.MovementRequestRuntime;
	const FRagdollMovementRuntime& RagdollRuntime = Movement.RagdollRuntime;

	bHasMovementContext = RequestRuntime.AdjustmentTimeStamp == PendingAdjustment.TimeStamp
		&& RequestRuntime.AdjustmentGeneration != 0
		&& RequestRuntime.AdjustmentContext.IsValid();
	MovementContext = bHasMovementContext ? RequestRuntime.AdjustmentContext : FMovementSimulationContext();
	MovementContextGeneration = bHasMovementContext ? RequestRuntime.AdjustmentGeneration : 0;

	RagdollState = Movement.GetRagdollMovementState();
	bHasRagdollState = RagdollState.Revision != 0;

	RagdollBodyReference = RagdollRuntime.ActiveBodyReference;
	bHasRagdollBodyReference = bHasRagdollState
		&& RagdollBodyReference.Sequence != 0
		&& RagdollBodyReference.Session == RagdollState.Session
		&& RagdollBodyReference.MovementRevision == RagdollState.Revision
		&& (RagdollBodyReference.ClientTimeStamp < 0.f
			|| RagdollBodyReference.ClientTimeStamp == PendingAdjustment.TimeStamp);

	bRagdollPlacementReflected = bHasRagdollState
		&& RagdollState.bHasRecovery
		&& (!PendingAdjustment.bAckGoodMove || !Movement.bIgnoreClientMovementErrorChecksAndCorrection)
		&& RagdollRuntime.AdjustmentTimeStamp == PendingAdjustment.TimeStamp
		&& RagdollRuntime.AdjustmentPlacementSession == RagdollState.Session;

	if (bHasRagdollState && (RagdollState.Phase != ERagdollPhase::Inactive || RagdollState.bHasRecovery))
	{
		bHasRotation = true;
	}

	TEnumAsByte<EMovementMode> PendingMode;
	TEnumAsByte<EMovementMode> PendingGroundMode;
	uint8 PendingCustomMode = 0;
	Movement.UnpackNetworkMovementMode(PendingAdjustment.MovementMode, PendingMode, PendingCustomMode, PendingGroundMode);
	if (Movement.IsRagdollMovementMode()
		|| (PendingMode == MOVE_Custom && PendingCustomMode == static_cast<uint8>(EIMGCustomMovementMode::Ragdoll)))
	{
		bRootMotionMontageCorrection = false;
		bRootMotionSourceCorrection = false;
	}
}

bool FIMGCharacterMoveResponseDataContainer::Serialize(
	UCharacterMovementComponent& CharacterMovement,
	FArchive& Ar,
	UPackageMap* PackageMap)
{
	const bool bBaseSuccess = FCharacterMoveResponseDataContainer::Serialize(CharacterMovement, Ar, PackageMap);
	Ar.SerializeBits(&bHasMovementContext, 1);
	if (bHasMovementContext)
	{
		Ar.SerializeIntPacked(MovementContextGeneration);
		if (!MovementContext.Serialize(Ar) || MovementContextGeneration == 0)
		{
			Ar.SetError();
		}
	}
	else if (Ar.IsLoading())
	{
		MovementContextGeneration = 0;
		MovementContext = FMovementSimulationContext();
	}

	Ar.SerializeBits(&bHasRagdollState, 1);
	bool bSuccess = true;
	if (bHasRagdollState)
	{
		RagdollState.NetSerialize(Ar, PackageMap, bSuccess);
		if (RagdollState.bHasRecovery)
		{
			Ar.SerializeBits(&bRagdollPlacementReflected, 1);
		}
		else if (Ar.IsLoading())
		{
			bRagdollPlacementReflected = false;
		}
	}
	else if (Ar.IsLoading())
	{
		bRagdollPlacementReflected = false;
	}

	Ar.SerializeBits(&bHasRagdollBodyReference, 1);
	if (bHasRagdollBodyReference)
	{
		bool bReferenceSuccess = true;
		RagdollBodyReference.NetSerialize(Ar, PackageMap, bReferenceSuccess);
		bSuccess &= bReferenceSuccess;
	}
	else if (Ar.IsLoading())
	{
		RagdollBodyReference = FRagdollBodyReference();
	}

	return bBaseSuccess && bSuccess && !Ar.IsError();
}

FNetworkPredictionData_Client* UIMGCharacterMovementComponent::GetPredictionData_Client() const
{
	if (!ClientPredictionData)
	{
		UIMGCharacterMovementComponent* MutableThis = const_cast<UIMGCharacterMovementComponent*>(this);
		MutableThis->ClientPredictionData = new FNetworkPredictionData_Client_IMG(*this);
	}
	return ClientPredictionData;
}

bool UIMGCharacterMovementComponent::RegisterMovementRequestProvider(
	UObject* Source,
	FMovementRequestCapture Capture,
	FMovementRequestApply Apply,
	FMovementSimulationUpdate SimulationUpdate)
{
	if (!IsValid(Source) || Capture.GetUObject() != Source || Apply.GetUObject() != Source
		|| SimulationUpdate.GetUObject() != Source)
	{
		UE_LOG(LogIMGMovementNet, Error, TEXT("%s: Invalid movement request provider. Source=%s CaptureOwner=%s ApplyOwner=%s SimulationOwner=%s"),
			*GetPathName(), *GetPathNameSafe(Source), *GetPathNameSafe(Capture.GetUObject()), *GetPathNameSafe(Apply.GetUObject()),
			*GetPathNameSafe(SimulationUpdate.GetUObject()));
		return false;
	}

	if (MovementRequestRuntime.Source.IsValid() && MovementRequestRuntime.Source.Get() != Source)
	{
		UE_LOG(LogIMGMovementNet, Error, TEXT("%s: Cannot register movement request provider %s because %s already owns the slot."),
			*GetPathName(), *GetPathNameSafe(Source), *GetPathNameSafe(MovementRequestRuntime.Source.Get()));
		return false;
	}

	if (IsMovementRequestProvider(Source))
	{
		return true;
	}

	if (CharacterOwner
		&& (CharacterOwner->GetLocalRole() == ROLE_AutonomousProxy || CharacterOwner->GetRemoteRole() == ROLE_AutonomousProxy)
		&& !ShouldUsePackedMovementRPCs())
	{
		UE_LOG(LogIMGMovementNet, Error, TEXT("%s: Movement request provider %s requires Packed Movement RPCs (p.NetUsePackedMovementRPCs)."),
			*GetPathName(), *GetPathNameSafe(Source));
		return false;
	}

	ResetMovementRequestHistory();
	MovementRequestRuntime.Source = Source;
	MovementRequestRuntime.CaptureDelegate = MoveTemp(Capture);
	MovementRequestRuntime.ApplyDelegate = MoveTemp(Apply);
	MovementRequestRuntime.SimulationUpdateDelegate = MoveTemp(SimulationUpdate);
	return true;
}

void UIMGCharacterMovementComponent::UnregisterMovementRequestProvider(const UObject* Source)
{
	if (MovementRequestRuntime.Source.IsValid() && MovementRequestRuntime.Source.Get() != Source)
	{
		return;
	}
	ResetMovementRequestHistory();
	MovementRequestRuntime.Source.Reset();
	MovementRequestRuntime.CaptureDelegate.Unbind();
	MovementRequestRuntime.ApplyDelegate.Unbind();
	MovementRequestRuntime.SimulationUpdateDelegate.Unbind();
}

void UIMGCharacterMovementComponent::ResetMovementRequestHistory()
{
	MovementRequestRuntime.ResetHistory();
}

bool UIMGCharacterMovementComponent::HasMovementRequestProvider() const
{
	return MovementRequestRuntime.Source.IsValid()
		&& MovementRequestRuntime.CaptureDelegate.IsBound()
		&& MovementRequestRuntime.ApplyDelegate.IsBound()
		&& MovementRequestRuntime.SimulationUpdateDelegate.IsBound();
}

void UIMGCharacterMovementComponent::UpdateMovementSimulation(float DeltaTime, bool bLanded)
{
	MovementRequestRuntime.bPhysicsEntryPrepared = false;
	if (HasValidData() && IsRegistered() && IsActive()
		&& CharacterOwner->GetLocalRole() != ROLE_SimulatedProxy
		&& MovementRequestRuntime.bHasRequest && HasMovementRequestProvider()
		&& MovementRequestRuntime.Context.IsValid() && FMath::IsFinite(DeltaTime) && DeltaTime >= 0.f)
	{
		MovementRequestRuntime.SimulationUpdateDelegate.Execute(MovementRequestRuntime.Context, DeltaTime, bLanded);
	}
}

void UIMGCharacterMovementComponent::CopyMovementSimulationState(const UObject* Source, FMovementSimulationContext& Context) const
{
	if (IsMovementRequestProvider(Source) && MovementRequestRuntime.Context.IsValid()
		&& MovementRequestRuntime.Context.SimulationState.Num() == Context.SimulationState.Num())
	{
		Context.SimulationState = MovementRequestRuntime.Context.SimulationState;
	}
}

bool UIMGCharacterMovementComponent::ApplyMovementRequest(const FVector& Input)
{
	if (!MovementRequestRuntime.bHasRequest || !HasMovementRequestProvider() || !HasValidData() || !IsRegistered() || !IsActive())
	{
		return false;
	}

	const uint32 Generation = MovementRequestRuntime.Generation;
	const bool bApplied = MovementRequestRuntime.Context.IsValid()
		&& MovementRequestRuntime.ApplyDelegate.Execute(
			MovementRequestRuntime.Request,
			MovementRequestRuntime.Context,
			Input,
			CharacterOwner->bClientUpdating);
	return bApplied && Generation == MovementRequestRuntime.Generation
		&& HasMovementRequestProvider() && HasValidData() && IsRegistered() && IsActive();
}

bool UIMGCharacterMovementComponent::CaptureMovementRequestContext(bool bCaptureRequest)
{
	MovementRequestRuntime.bPhysicsEntryPrepared = false;
	if (!HasMovementRequestProvider())
	{
		return false;
	}

	const uint32 Generation = MovementRequestRuntime.Generation;
	uint8 Request = 0;
	FMovementSimulationContext Context;
	if (!MovementRequestRuntime.CaptureDelegate.Execute(Request, Context)
		|| Generation != MovementRequestRuntime.Generation
		|| !HasMovementRequestProvider()
		|| !Context.IsValid()
		|| !Context.HasLocalRevisions())
	{
		return false;
	}

	ResolveMovementContext(Context);
	CopyMovementSimulationState(MovementRequestRuntime.Source.Get(), Context);
	MovementRequestRuntime.Context = MoveTemp(Context);
	if (bCaptureRequest)
	{
		MovementRequestRuntime.Request = Request;
	}
	return true;
}

void UIMGCharacterMovementComponent::ResolveMovementContext(FMovementSimulationContext& Context) const
{
	if (CharacterOwner
		&& CharacterOwner->GetLocalRole() == ROLE_AutonomousProxy
		&& MovementRequestRuntime.AuthorityContextGeneration == MovementRequestRuntime.Generation
		&& MovementRequestRuntime.AuthorityContext.IsValid()
		&& Context.Parameters.Num() == MovementRequestRuntime.AuthorityContext.Parameters.Num()
		&& Context.HasLocalRevisions()
		&& MovementRequestRuntime.AuthorityContext.HasLocalRevisions())
	{
		for (int32 Index = 0; Index < Context.Parameters.Num(); ++Index)
		{
			if (Context.Parameters[Index].Revision == MovementRequestRuntime.AuthorityContext.Parameters[Index].Revision)
			{
				Context.Parameters[Index].Value = MovementRequestRuntime.AuthorityContext.Parameters[Index].Value;
			}
		}
	}
}

void UIMGCharacterMovementComponent::ControlledCharacterMove(const FVector& InputVector, float DeltaSeconds)
{
	if (!HasValidData())
	{
		return;
	}

	TGuardValue<bool> InputScope(MovementRequestRuntime.bHasRequestInput, false);
	MovementRequestRuntime.bHasRequest = CaptureMovementRequestContext();
	if (MovementRequestRuntime.bHasRequest)
	{
		// Prepare input scaling here; PerformMovement finalizes the same rules after rewind/jump handling.
		ApplyMovementRequest(InputVector);
	}
	if (HasValidData())
	{
		Super::ControlledCharacterMove(InputVector, DeltaSeconds);
	}
}

void UIMGCharacterMovementComponent::ApplyMovementRequestForSimulation()
{
	MovementRequestRuntime.bContextApplied = false;
	MovementRequestRuntime.ParameterHash = 0;
	if (HasValidData() && CharacterOwner->GetLocalRole() != ROLE_SimulatedProxy)
	{
		const FVector Input = MovementRequestRuntime.bHasRequestInput ? MovementRequestRuntime.RequestInput : Acceleration;
		// Evaluate against this simulation's velocity, after native combining/replay has restored it.
		MovementRequestRuntime.bContextApplied = ApplyMovementRequest(Input);
		if (MovementRequestRuntime.bContextApplied)
		{
			MovementRequestRuntime.ParameterHash = FCharacterMovementParameters::Capture(*this).GetParameterHash();
		}
		if (MovementRequestRuntime.bContextApplied && MovementRequestRuntime.bHasRequestInput)
		{
			Acceleration = ConstrainInputAcceleration(Input).GetSafeNormal()
				* (MovementRequestRuntime.InputMagnitude / 255.f) * GetMaxAcceleration();
			AnalogInputModifier = ComputeAnalogInputModifier();
		}
	}
}

void UIMGCharacterMovementComponent::PerformMovement(float DeltaSeconds)
{
	TGuardValue<bool> PreparedScope(MovementRequestRuntime.bPhysicsEntryPrepared, false);
	TGuardValue<float> SimulationTimeScope(MovementRequestRuntime.SimulationTimeRemaining,
		FMath::IsFinite(DeltaSeconds) ? FMath::Max(0.f, DeltaSeconds) : 0.f);
	ApplyMovementRequestForSimulation();
	if (MovementRequestRuntime.bContextApplied && HasValidData())
	{
		MovementRequestRuntime.PreparedPhysicsMode = PackNetworkMovementMode();
		MovementRequestRuntime.PreparedVelocity = Velocity;
		MovementRequestRuntime.PreparedAcceleration = Acceleration;
		MovementRequestRuntime.PreparedRotation = UpdatedComponent->GetComponentQuat();
		MovementRequestRuntime.bPhysicsEntryPrepared = true;
	}
	Super::PerformMovement(DeltaSeconds);
	// Commit time once per move: walking may stop early or retry CalcVelocity during collision handling.
	UpdateMovementSimulation(MovementRequestRuntime.SimulationTimeRemaining);
}

bool UIMGCharacterMovementComponent::ForcePositionUpdate(float DeltaTime)
{
	// Keep accepted intent/input, but allow a new authority buff to take effect at this simulation boundary.
	if (MovementRequestRuntime.bHasRequest)
	{
		MovementRequestRuntime.bHasRequest = CaptureMovementRequestContext(false);
	}
	TGuardValue<bool> InputScope(
		MovementRequestRuntime.bHasRequestInput,
		MovementRequestRuntime.bHasRequest && HasMovementRequestProvider());
	return Super::ForcePositionUpdate(DeltaTime);
}

float UIMGCharacterMovementComponent::ComputeAnalogInputModifier() const
{
	if (MovementRequestRuntime.bHasRequestInput && MovementRequestRuntime.bHasRequest && HasMovementRequestProvider())
	{
		return Acceleration.IsZero() ? 0.f : MovementRequestRuntime.InputMagnitude / 255.f;
	}
	if (CharacterOwner && (CharacterOwner->HasAuthority() || CharacterOwner->bClientUpdating))
	{
		if (const FCharacterNetworkMoveData* Data = GetCurrentNetworkMoveData())
		{
			// The current authority cap may differ from the cap used when this input was recorded.
			return Acceleration.IsZero() ? 0.f : static_cast<const FIMGCharacterNetworkMoveData*>(Data)->InputMagnitude / 255.f;
		}
	}
	if (CharacterOwner && CharacterOwner->GetLocalRole() == ROLE_AutonomousProxy && ShouldUsePackedMovementRPCs())
	{
		return IMGMovementNet::QuantizeInputMagnitude(Acceleration, GetMaxAcceleration()) / 255.f;
	}
	return Super::ComputeAnalogInputModifier();
}

void UIMGCharacterMovementComponent::CallServerMovePacked(
	const FSavedMove_Character* NewMove, const FSavedMove_Character* PendingMove, const FSavedMove_Character* OldMove)
{
	IMGNetworkMoveData.NumRedundantMoves = 0;
	if (NewMove && HasPredictionData_Client())
	{
		IMGNetworkMoveData.FillRedundantMoves(*NewMove, PendingMove, *GetPredictionData_Client_Character(), *this);
	}
	Super::CallServerMovePacked(NewMove, PendingMove, OldMove);
}

void UIMGCharacterMovementComponent::ServerMove_HandleMoveData(const FCharacterNetworkMoveDataContainer& MoveDataContainer)
{
	if (!HasValidData() || !IsActive())
	{
		return;
	}
	if (&MoveDataContainer != &IMGNetworkMoveData || IMGNetworkMoveData.NumRedundantMoves == 0
		|| (!IsMovingOnGround() && !IsFalling())
		|| ActiveRagdollState.Phase != ERagdollPhase::Inactive || HasAnimRootMotion() || HasRootMotionSources())
	{
		Super::ServerMove_HandleMoveData(MoveDataContainer);
		return;
	}

	TArray<FCharacterNetworkMoveData*, TInlineAllocator<FIMGCharacterNetworkMoveDataContainer::MaxRedundantMoves + 1>> OlderMoves;
	FCharacterNetworkMoveData* NativeOldMove = MoveDataContainer.bHasOldMove ? MoveDataContainer.GetOldMoveData() : nullptr;
	if (NativeOldMove && FMath::IsFinite(NativeOldMove->TimeStamp))
	{
		OlderMoves.Add(NativeOldMove);
	}
	for (uint8 Index = 0; Index < IMGNetworkMoveData.NumRedundantMoves; ++Index)
	{
		OlderMoves.Add(&IMGNetworkMoveData.RedundantMoves[Index]);
	}
	if (OlderMoves.Num() > 1)
	{
		OlderMoves.Sort([](const FCharacterNetworkMoveData& A, const FCharacterNetworkMoveData& B)
		{
			return A.TimeStamp < B.TimeStamp;
		});
	}

	int32 RecoveredMoves = 0;
	float FirstRecoveredTimeStamp = 0.f;
	for (FCharacterNetworkMoveData* Move : OlderMoves)
	{
		if (!HasValidData() || !IsActive())
		{
			SetCurrentNetworkMoveData(nullptr);
			return;
		}
		bool bTimeStampResetDetected = false;
		if (!IsClientTimeStampValid(Move->TimeStamp, *GetPredictionData_Server_Character(), bTimeStampResetDetected))
		{
			continue;
		}
		const float PreviousTimeStamp = GetPredictionData_Server_Character()->CurrentClientTimeStamp;
		SetCurrentNetworkMoveData(Move);
		ServerMove_PerformMovement(*Move);
		if (!HasValidData() || !IsActive())
		{
			SetCurrentNetworkMoveData(nullptr);
			return;
		}
		if (Move != NativeOldMove
			&& GetPredictionData_Server_Character()->CurrentClientTimeStamp != PreviousTimeStamp)
		{
			if (RecoveredMoves++ == 0)
			{
				FirstRecoveredTimeStamp = Move->TimeStamp;
			}
		}
	}
	SetCurrentNetworkMoveData(nullptr);
	if (!HasValidData() || !IsActive())
	{
		return;
	}
	if (RecoveredMoves > 0 && GetMovementNetDiagnosticsLevel() >= 1)
	{
		UE_LOG(LogIMGMovementNet, Log, TEXT("[MoveResend] Actor=%s Recovered=%d First=%.6f Last=%.6f New=%.6f"),
			*GetPathNameSafe(CharacterOwner.Get()), RecoveredMoves, FirstRecoveredTimeStamp,
			GetPredictionData_Server_Character()->CurrentClientTimeStamp, MoveDataContainer.GetNewMoveData()->TimeStamp);
	}

	// The native handler still owns pending/new ordering, root-motion flags and final error checks.
	FCharacterNetworkMoveDataContainer RemainingMoves = MoveDataContainer;
	RemainingMoves.bHasOldMove = false;
	Super::ServerMove_HandleMoveData(RemainingMoves);
}

void UIMGCharacterMovementComponent::MoveAutonomous(
	float ClientTimeStamp,
	float DeltaTime,
	uint8 CompressedFlags,
	const FVector& NewAccel)
{
	if (CharacterOwner && CharacterOwner->bClientUpdating && RagdollRuntime.bSkipReplayMove)
	{
		// Terminal placement supersedes earlier body inputs; they cannot become fresh locomotion input.
		RootMotionParams.Clear();
		CurrentRootMotion.Clear();
		return;
	}
	const FIMGCharacterNetworkMoveData* RequestData = static_cast<const FIMGCharacterNetworkMoveData*>(GetCurrentNetworkMoveData());
	if (CharacterOwner && !CharacterOwner->bClientUpdating)
	{
		if (RequestData)
		{
			MovementRequestRuntime.bHasRequest = RequestData->bHasMovementRequest && CaptureMovementRequestContext(false);
			MovementRequestRuntime.Request = MovementRequestRuntime.bHasRequest ? RequestData->MovementRequest : 0;
		}
		else
		{
			// Without packed data, retain the last request instead of sampling live provider intent.
			MovementRequestRuntime.bHasRequest &= HasMovementRequestProvider();
		}
	}

	TGuardValue<bool> InputScope(MovementRequestRuntime.bHasRequestInput, MovementRequestRuntime.bHasRequest && RequestData != nullptr);
	const uint32 Generation = MovementRequestRuntime.Generation;
	MovementRequestRuntime.bContextApplied = false;
	MovementRequestRuntime.ContextTimeStamp = 0.f;
	MovementRequestRuntime.RequestInput = NewAccel;
	if (RequestData)
	{
		MovementRequestRuntime.InputMagnitude = RequestData->InputMagnitude;
	}

	if (RequestData && CharacterOwner && CharacterOwner->HasAuthority())
	{
		RagdollRuntime.InputMoveTimeStamp = ClientTimeStamp;
		RagdollMode.Input = RequestData->RagdollInput;
		if (ActiveRagdollState.Phase == ERagdollPhase::Simulating
			&& RagdollMode.Input.Session == ActiveRagdollState.Session && RagdollMode.Input.IsValid())
		{
			RagdollRuntime.RemoteInputTime = GetWorld()->GetTimeSeconds();
			if (RagdollRuntime.bAwaitingInitialInput && MovementMode != MOVE_None
				&& GetWorld()->GetTimeSeconds() - ActiveRagdollState.StartServerTime <= ActiveRagdollState.Settings.EntryInputTimeout
				&& FMath::Abs(RagdollMode.Input.CapsuleHeightOffset) <= CharacterOwner->GetCapsuleComponent()->GetScaledCapsuleHalfHeight()
				&& FVector::DistSquared(FRepMovement::RebaseOntoLocalOrigin(RagdollMode.Input.PelvisLocation, this),
					UpdatedComponent->GetComponentLocation()) <= FMath::Square(ActiveRagdollState.Settings.MaxTargetDistance))
			{
				if (GetMovementNetDiagnosticsLevel() >= 1)
				{
					UE_LOG(LogIMGMovementNet, Log, TEXT("[RagdollFirstMove] Actor=%s Session=%u Move=%.6f Capsule=%s Pelvis=%s HeightOffset=%.2f"),
						*GetNameSafe(CharacterOwner.Get()), ActiveRagdollState.Session, ClientTimeStamp,
						*UpdatedComponent->GetComponentLocation().ToCompactString(),
						*FVector(RagdollMode.Input.PelvisLocation).ToCompactString(), RagdollMode.Input.CapsuleHeightOffset);
				}
				RagdollRuntime.bAwaitingInitialInput = false;
				RagdollRuntime.bFirstAcceptedMove = true;
				SetMovementMode(MOVE_Custom, static_cast<uint8>(EIMGCustomMovementMode::Ragdoll));
			}
		}
	}

	if (!HasValidData())
	{
		RagdollRuntime.bFirstAcceptedMove = false;
		RagdollRuntime.InputMoveTimeStamp = -1.f;
		return;
	}
	Super::MoveAutonomous(ClientTimeStamp, DeltaTime, CompressedFlags, NewAccel);
	// Never carry the admission allowance into a forced update or another move.
	RagdollRuntime.bFirstAcceptedMove = false;
	RagdollRuntime.InputMoveTimeStamp = -1.f;

	if (CharacterOwner
		&& CharacterOwner->HasAuthority()
		&& MovementRequestRuntime.bContextApplied
		&& Generation == MovementRequestRuntime.Generation
		&& HasMovementRequestProvider())
	{
		MovementRequestRuntime.ContextTimeStamp = ClientTimeStamp;
	}
}

bool UIMGCharacterMovementComponent::ClientUpdatePositionAfterServerUpdate()
{
	const TOptional<FVector> RagdollCorrectionOrigin = RagdollRuntime.PreCorrectionLocation;
	const uint16 CorrectionSession = RagdollRuntime.CorrectionSession;
	RagdollRuntime.ClearCorrection();

	const bool bFinishingMeshCorrection = AutonomousMeshSmoothing.PreCorrectionLocation.IsSet()
		&& HasPredictionData_Client()
		&& GetPredictionData_Client_Character()->bUpdatePosition;

	const uint32 Generation = MovementRequestRuntime.Generation;
	const uint8 SavedRequest = MovementRequestRuntime.Request;
	const bool bSavedHasRequest = MovementRequestRuntime.bHasRequest;
	const FVector SavedRequestInput = MovementRequestRuntime.RequestInput;
	const uint8 SavedInputMagnitude = MovementRequestRuntime.InputMagnitude;
	const bool bSavedHasRequestInput = MovementRequestRuntime.bHasRequestInput;
	FMovementSimulationContext SavedContext = MovementRequestRuntime.Context;
	// Replay consumes historical parameters; the next live move keeps this frame's configuration.
	const FCharacterMovementParameters SavedParameters = FCharacterMovementParameters::Capture(*this);
	const float SavedBrakingFriction = BrakingFriction;
	const float SavedBrakingFrictionFactor = BrakingFrictionFactor;
	const bool bSavedSeparateBrakingFriction = bUseSeparateBrakingFriction;

	const bool bResult = Super::ClientUpdatePositionAfterServerUpdate();
	FinishRagdollReplay();

	// A callback may have removed/replaced the provider during replay; don't undo its cleanup.
	if (Generation == MovementRequestRuntime.Generation)
	{
		MovementRequestRuntime.Request = SavedRequest;
		MovementRequestRuntime.bHasRequest = bSavedHasRequest;
		MovementRequestRuntime.RequestInput = SavedRequestInput;
		MovementRequestRuntime.InputMagnitude = SavedInputMagnitude;
		MovementRequestRuntime.bHasRequestInput = bSavedHasRequestInput;
		SavedContext.SimulationState = MoveTemp(MovementRequestRuntime.Context.SimulationState);
		MovementRequestRuntime.Context = MoveTemp(SavedContext);
		SavedParameters.Apply(*this, HasMovementRequestProvider());
		UpdateMovementSimulation(0.f);
	}
	BrakingFriction = SavedBrakingFriction;
	BrakingFrictionFactor = SavedBrakingFrictionFactor;
	bUseSeparateBrakingFriction = bSavedSeparateBrakingFriction;

	if (bFinishingMeshCorrection)
	{
		FinishAutonomousMeshCorrection();
	}

	if (RagdollCorrectionOrigin.IsSet()
		&& HasValidData()
		&& IsActive()
		&& IsRegistered()
		&& CharacterOwner->GetLocalRole() == ROLE_AutonomousProxy
		&& IsRagdollMovementMode()
		&& ActiveRagdollState.Phase == ERagdollPhase::Simulating
		&& ActiveRagdollState.Session == CorrectionSession)
	{
		const FVector Delta = UpdatedComponent->GetComponentLocation() - RagdollCorrectionOrigin.GetValue();
		if (!Delta.IsNearlyZero())
		{
			RagdollCapsuleCorrection.Broadcast(CorrectionSession, Delta);
		}
	}

	return bResult;
}

void UIMGCharacterMovementComponent::HandleMoveResponse_MovementContext(
	const FIMGCharacterMoveResponseDataContainer& Response,
	const FSavedMove_Character& AckedMove)
{
	if (!Response.bHasMovementContext
		|| !HasMovementRequestProvider()
		|| Response.MovementContextGeneration != MovementRequestRuntime.Generation)
	{
		return;
	}

	const FSavedMove_IMG& IMGMove = static_cast<const FSavedMove_IMG&>(AckedMove);
	if (!IMGMove.bSavedHasMovementRequest
		|| IMGMove.SavedMovementRequestGeneration != MovementRequestRuntime.Generation
		|| IMGMove.SavedMovementContext.Revision != Response.MovementContext.Revision
		|| IMGMove.SavedMovementContext.Parameters.Num() != Response.MovementContext.Parameters.Num()
		|| IMGMove.SavedMovementContext.SimulationState.Num() != Response.MovementContext.SimulationState.Num())
	{
		return;
	}

	// Rebase unchanged inputs independently: a landing or friction change must not resurrect stale speed.
	MovementRequestRuntime.AuthorityContext = Response.MovementContext;
	for (int32 Index = 0; Index < MovementRequestRuntime.AuthorityContext.Parameters.Num(); ++Index)
	{
		MovementRequestRuntime.AuthorityContext.Parameters[Index].Revision = IMGMove.SavedMovementContext.Parameters[Index].Revision;
	}
	MovementRequestRuntime.AuthorityContextGeneration = MovementRequestRuntime.Generation;
	if (Response.IsCorrection())
	{
		// A good-move ACK describes the past and must never rewind the live simulated state.
		MovementRequestRuntime.Context.SimulationState = Response.MovementContext.SimulationState;
	}

	if (GetMovementNetDiagnosticsLevel() >= 1
		&& !IMGMove.SavedMovementContext.HasSameParameters(MovementRequestRuntime.AuthorityContext))
	{
		UE_LOG(LogIMGMovementNet, Log,
			TEXT("[MovementContext] Actor=%s Move=%.6f Generation=%u Revision=%u PredictedHash=%u AuthorityHash=%u"),
			*GetPathNameSafe(CharacterOwner.Get()),
			Response.ClientAdjustment.TimeStamp,
			MovementRequestRuntime.Generation,
			MovementRequestRuntime.AuthorityContext.Revision,
			IMGMove.SavedMovementContext.GetParameterHash(),
			MovementRequestRuntime.AuthorityContext.GetParameterHash());
	}
}

void UIMGCharacterMovementComponent::HandleMoveResponse_Ragdoll(
	const FIMGCharacterMoveResponseDataContainer& Response,
	bool bAcceptedAckAdvance,
	const FNetworkPredictionData_Client_Character*& ClientData)
{
	if (!HasValidData() || !bAcceptedAckAdvance)
	{
		return;
	}

	if (Response.bHasRagdollState
		&& Response.bRagdollPlacementReflected
		&& Response.RagdollState.bHasRecovery
		&& Response.RagdollState.Session == ActiveRagdollState.Session
		&& !IsRagdollMovementMode())
	{
		// This accepted ACK/correction was evaluated after the approved placement, not merely packed after it.
		RagdollRuntime.RecoveryAppliedSession = ActiveRagdollState.Session;
		RagdollRuntime.LocalPlacementSession = ActiveRagdollState.Session;
		OnRagdollMovementUpdated.Broadcast();
		ClientData = HasPredictionData_Client() ? GetPredictionData_Client_Character() : nullptr;
	}

	if (HasValidData() && Response.bHasRagdollBodyReference && ClientData && ClientData->LastAckedMove.IsValid())
	{
		ReceiveRagdollBodyReference(Response.RagdollBodyReference);
	}
}

bool UIMGCharacterMovementComponent::ShouldDiscardRagdollCorrection(
	const FIMGCharacterMoveResponseDataContainer& Response,
	const FSavedMove_Character& Move, bool& bPreEntryCorrection) const
{
	const FSavedMove_IMG& CorrectedMove = static_cast<const FSavedMove_IMG&>(Move);
	TEnumAsByte<EMovementMode> ServerMode;
	TEnumAsByte<EMovementMode> ServerGroundMode;
	uint8 ServerCustomMode = 0;
	UnpackNetworkMovementMode(Response.ClientAdjustment.MovementMode, ServerMode, ServerCustomMode, ServerGroundMode);
	const bool bCurrentSession = Response.bHasRagdollState
		&& Response.RagdollState.Session == ActiveRagdollState.Session;
	const bool bOldRagdollMode = ServerMode == MOVE_Custom
		&& ServerCustomMode == static_cast<uint8>(EIMGCustomMovementMode::Ragdoll);
	// Admission supersedes walking responses until the owner has supplied a usable body input.
	bPreEntryCorrection = ActiveRagdollState.Session != 0
		&& ActiveRagdollState.Phase == ERagdollPhase::Simulating && IsRagdollMovementMode()
		&& (ServerMode == MOVE_Walking || ServerMode == MOVE_NavWalking || ServerMode == MOVE_Falling)
		&& (CorrectedMove.SavedRagdollState.Session != ActiveRagdollState.Session
			|| CorrectedMove.SavedRagdollState.Phase != ERagdollPhase::Simulating
			|| CorrectedMove.SavedRagdollInput.Session != ActiveRagdollState.Session
			|| !CorrectedMove.SavedRagdollInput.IsValid());
	const bool bTerminalState = ActiveRagdollState.Session != 0
		&& ActiveRagdollState.Phase != ERagdollPhase::Simulating;
	return bPreEntryCorrection || (bTerminalState && (bOldRagdollMode
		|| (ActiveRagdollState.bHasRecovery && (!bCurrentSession || !Response.bRagdollPlacementReflected))));
}

void UIMGCharacterMovementComponent::LogMovementCorrectionResponse(
	const FIMGCharacterMoveResponseDataContainer& Response,
	const FNetworkPredictionData_Client_Character* ClientData,
	bool bDiscardCorrection, bool bPreEntryCorrection, bool bAckAdvanced) const
{
	if (GetMovementNetDiagnosticsLevel() < 1 || !Response.IsCorrection())
	{
		return;
	}

	const FSavedMove_IMG* AckedMove = ClientData && ClientData->LastAckedMove.IsValid()
		? static_cast<const FSavedMove_IMG*>(ClientData->LastAckedMove.Get()) : nullptr;
	UE_LOG(LogIMGMovementNet, Log,
		TEXT("[Correction] Actor=%s Move=%.6f Discarded=%d PreEntryDiscarded=%d AckAdvanced=%d ServerPackedMode=%u CurrentPackedMode=%u ServerLocRaw=%s RelativeLoc=%d ServerVelRaw=%s RelativeVel=%d MontageCorrection=%d SourceCorrection=%d SavedMoves=%d RagdollSession=%u RagdollPhase=%u ResponseRagdollSession=%u PlacementReflected=%d AckRagdollSession=%u"),
		*GetPathNameSafe(CharacterOwner.Get()),
		Response.ClientAdjustment.TimeStamp,
		bDiscardCorrection,
		bDiscardCorrection && bPreEntryCorrection,
		bAckAdvanced,
		Response.ClientAdjustment.MovementMode,
		PackNetworkMovementMode(),
		*Response.ClientAdjustment.NewLoc.ToCompactString(),
		Response.ClientAdjustment.bBaseRelativePosition,
		*Response.ClientAdjustment.NewVel.ToCompactString(),
		Response.ClientAdjustment.bBaseRelativeVelocity,
		Response.bRootMotionMontageCorrection,
		Response.bRootMotionSourceCorrection,
		ClientData ? ClientData->SavedMoves.Num() : 0,
		ActiveRagdollState.Session, static_cast<uint8>(ActiveRagdollState.Phase),
		Response.bHasRagdollState ? static_cast<uint32>(Response.RagdollState.Session) : 0u,
		Response.bRagdollPlacementReflected,
		AckedMove ? AckedMove->SavedRagdollInput.Session : 0);
}

void UIMGCharacterMovementComponent::ClientHandleMoveResponse(const FCharacterMoveResponseDataContainer& MoveResponse)
{
	const FVector PreResponseLocation = UpdatedComponent ? UpdatedComponent->GetComponentLocation() : FVector::ZeroVector;
	const uint16 PreResponseSession = ActiveRagdollState.Phase == ERagdollPhase::Simulating ? ActiveRagdollState.Session : 0;
	const FIMGCharacterMoveResponseDataContainer& Response = static_cast<const FIMGCharacterMoveResponseDataContainer&>(MoveResponse);
	const FNetworkPredictionData_Client_Character* PreviousClientData = HasPredictionData_Client() ? GetPredictionData_Client_Character() : nullptr;
	const FSavedMovePtr PreviousAckedMove = PreviousClientData ? PreviousClientData->LastAckedMove : FSavedMovePtr();

	if (Response.bHasRagdollState)
	{
		ReceiveRagdollMovementState(Response.RagdollState);
	}

	const FNetworkPredictionData_Client_Character* CurrentClientData = HasPredictionData_Client() ? GetPredictionData_Client_Character() : nullptr;
	const int32 MoveIndex = CurrentClientData && Response.IsCorrection()
		? CurrentClientData->GetSavedMoveIndex(Response.ClientAdjustment.TimeStamp) : INDEX_NONE;
	bool bDiscardCorrection = false;
	bool bPreEntryCorrection = false;
	if (HasValidData()
		&& IsActive()
		&& Response.IsCorrection()
		&& !bClientIgnoreMovementCorrections
		&& MoveIndex != INDEX_NONE)
	{
		bDiscardCorrection = ShouldDiscardRagdollCorrection(Response, *CurrentClientData->SavedMoves[MoveIndex], bPreEntryCorrection);
		ClientCorrectionFilter.Broadcast(MoveResponse, bDiscardCorrection);
	}

	if (bDiscardCorrection)
	{
		// Preserve native ACK/buffer bookkeeping without applying the obsolete transform, mode or root motion.
		FCharacterMoveResponseDataContainer Ack;
		Ack.ClientAdjustment.bAckGoodMove = true;
		Ack.ClientAdjustment.TimeStamp = Response.ClientAdjustment.TimeStamp;
		Super::ClientHandleMoveResponse(Ack);
	}
	else
	{
		Super::ClientHandleMoveResponse(MoveResponse);
	}

	const FNetworkPredictionData_Client_Character* ClientData = HasPredictionData_Client() ? GetPredictionData_Client_Character() : nullptr;
	const bool bAckAdvanced = ClientData
		&& ClientData->LastAckedMove.IsValid()
		&& ClientData->LastAckedMove != PreviousAckedMove
		&& ClientData->LastAckedMove->TimeStamp == Response.ClientAdjustment.TimeStamp;
	const bool bAcceptedResponse = HasValidData()
		&& !bDiscardCorrection
		&& (!Response.IsCorrection() || !bClientIgnoreMovementCorrections)
		&& bAckAdvanced;

	if (bAcceptedResponse && Response.IsCorrection())
	{
		const FSavedMovePtr AcceptedMove = ClientData->LastAckedMove;
		if (PreResponseSession != 0
			&& PreResponseSession == ActiveRagdollState.Session
			&& IsRagdollMovementMode()
			&& ActiveRagdollState.Phase == ERagdollPhase::Simulating
			&& !RagdollRuntime.PreCorrectionLocation.IsSet())
		{
			RagdollRuntime.PreCorrectionLocation = PreResponseLocation;
			RagdollRuntime.CorrectionSession = PreResponseSession;
		}
		ClientCorrectionApplied.Broadcast(MoveResponse, *AcceptedMove);
		ClientData = HasPredictionData_Client() ? GetPredictionData_Client_Character() : nullptr;
	}

	if (bAcceptedResponse && HasValidData() && ClientData && ClientData->LastAckedMove.IsValid())
	{
		HandleMoveResponse_MovementContext(Response, *ClientData->LastAckedMove);
	}

	LogMovementCorrectionResponse(Response, ClientData, bDiscardCorrection, bPreEntryCorrection, bAckAdvanced);

	HandleMoveResponse_Ragdoll(Response, bAcceptedResponse, ClientData);
}

bool UIMGCharacterMovementComponent::ServerExceedsAllowablePositionError(
	float ClientTimeStamp,
	float DeltaTime,
	const FVector& Accel,
	const FVector& ClientWorldLocation,
	const FVector& RelativeClientLocation,
	FMovementBaseInterfaceData* ClientMovementBaseInterfaceData,
	FName ClientBaseBoneName,
	uint8 ClientMovementMode)
{
	if (HasValidData()
		&& MovementRequestRuntime.bContextApplied
		&& MovementRequestRuntime.ContextTimeStamp == ClientTimeStamp
		&& (IsMovingOnGround() || IsFalling())
		&& PackNetworkMovementMode() == ClientMovementMode
		&& ActiveRagdollState.Phase == ERagdollPhase::Inactive
		&& !HasAnimRootMotion() && !HasRootMotionSources() && !CharacterOwner->IsPlayingRootMotion()
		&& !UpdatedComponent->IsSimulatingPhysics()
		&& !MovementBaseUtility::IsDynamicBase(GetMovementBaseInterfaceData())
		&& !MovementBaseUtility::IsDynamicBase(ClientMovementBaseInterfaceData)
		&& (UpdatedComponent->GetComponentLocation() - ClientWorldLocation).SizeSquared()
			<= FMath::Square(FMath::Clamp(
				IMGMovementNet::LocomotionBasePositionTolerance + Velocity.Size2D() * IMGMovementNet::LocomotionSpeedToleranceSeconds,
				IMGMovementNet::LocomotionBasePositionTolerance, IMGMovementNet::LocomotionMaxPositionTolerance)))
	{
		// Only tolerate small ordinary-movement drift; forced context corrections bypass this check.
		return false;
	}

	if (HasValidData() && IsRagdollMovementMode()
		&& PackNetworkMovementMode() == ClientMovementMode
		&& ActiveRagdollState.Phase == ERagdollPhase::Simulating
		&& RagdollMode.Input.IsValid() && RagdollMode.Input.Session == ActiveRagdollState.Session
		&& RagdollRuntime.Issue == ERagdollIssue::None
		&& UpdatedComponent->GetCollisionEnabled() == ECollisionEnabled::NoCollision
		&& (UpdatedComponent->GetComponentLocation() - ClientWorldLocation).SizeSquared()
			<= FMath::Square(FMath::Min(IMGMovementNet::RagdollFollowPositionTolerance,
				ActiveRagdollState.Settings.MaxTargetDistance * IMGMovementNet::RagdollTargetToleranceFraction)))
	{
		return false;
	}

	if (HasValidData()
		&& (IsMovingOnGround() || IsFalling() || IsFlying())
		&& PackNetworkMovementMode() == ClientMovementMode
		&& ActiveRagdollState.Phase != ERagdollPhase::Simulating
		&& HasAnimRootMotion() && !HasRootMotionSources()
		&& !UpdatedComponent->IsSimulatingPhysics()
		&& !MovementBaseUtility::IsDynamicBase(GetMovementBaseInterfaceData())
		&& !MovementBaseUtility::IsDynamicBase(ClientMovementBaseInterfaceData)
		&& (UpdatedComponent->GetComponentLocation() - ClientWorldLocation).SizeSquared()
			<= FMath::Square(IMGMovementNet::AnimRootMotionPositionTolerance))
	{
		return false;
	}

	return Super::ServerExceedsAllowablePositionError(
		ClientTimeStamp, DeltaTime, Accel, ClientWorldLocation, RelativeClientLocation,
		ClientMovementBaseInterfaceData, ClientBaseBoneName, ClientMovementMode);
}

void UIMGCharacterMovementComponent::ServerMoveHandleClientError(
	float ClientTimeStamp,
	float DeltaTime,
	const FVector& Accel,
	const FVector& RelativeClientLocation,
	FMovementBaseInterfaceData* ClientMovementBaseInterfaceData,
	FName ClientBaseBoneName,
	uint8 ClientMovementMode)
{
	const uint16 Revision = ActiveRagdollState.Revision;
	const uint16 PlacementSession = ActiveRagdollState.bHasRecovery ? ActiveRagdollState.Session : 0;
	const FIMGCharacterNetworkMoveData* MoveData = static_cast<const FIMGCharacterNetworkMoveData*>(GetCurrentNetworkMoveData());
	const bool bHasContext = MoveData
		&& MoveData->bHasMovementRequest
		&& MovementRequestRuntime.bContextApplied
		&& MovementRequestRuntime.ContextTimeStamp == ClientTimeStamp
		&& MovementRequestRuntime.Context.IsValid();

	if (bHasContext
		&& MoveData->MovementContextHash != MovementRequestRuntime.Context.GetParameterHash()
		&& MoveData->MovementParameterHash != MovementRequestRuntime.ParameterHash)
	{
		// Return a position/velocity baseline together with the actual rule inputs, even before position error grows.
		GetPredictionData_Server_Character()->bForceClientUpdate = true;
	}

	Super::ServerMoveHandleClientError(
		ClientTimeStamp, DeltaTime, Accel, RelativeClientLocation,
		ClientMovementBaseInterfaceData, ClientBaseBoneName, ClientMovementMode);

	if (HasPredictionData_Server() && GetPredictionData_Server_Character()->PendingAdjustment.TimeStamp == ClientTimeStamp)
	{
		RagdollRuntime.AdjustmentTimeStamp = ClientTimeStamp;
		RagdollRuntime.AdjustmentPlacementSession = ActiveRagdollState.Revision == Revision ? PlacementSession : 0;
		MovementRequestRuntime.AdjustmentTimeStamp = ClientTimeStamp;
		MovementRequestRuntime.AdjustmentGeneration = bHasContext ? MoveData->MovementContextGeneration : 0;
		MovementRequestRuntime.AdjustmentContext = bHasContext ? MovementRequestRuntime.Context : FMovementSimulationContext();
		if (bHasContext)
		{
			MovementRequestRuntime.AdjustmentContext.Revision = MoveData->MovementContextRevision;
		}
	}
}
