#pragma once

#include "CoreMinimal.h"

class UCharacterMovementComponent;

struct IMAGINEGAME_API FMovementSimulationParameter
{
	float Value = 0.f;
	uint32 Revision = 0;

	FMovementSimulationParameter() = default;
	FMovementSimulationParameter(float InValue) : Value(InValue) {}
};

/** Provider-owned nonnegative inputs and simulated state. CMC does not interpret their gameplay meaning. */
struct IMAGINEGAME_API FMovementSimulationContext
{
	static constexpr int32 MaxParameters = 16;
	static constexpr int32 MaxSimulationStateValues = 4;
	uint32 Revision = 0;
	// Revisions stay local and are recovered from the acknowledged SavedMove.
	TArray<FMovementSimulationParameter, TInlineAllocator<8>> Parameters;
	// Predicted state is advanced by simulation and rebased only by an accepted correction, never by a good-move ACK.
	TArray<float, TInlineAllocator<MaxSimulationStateValues>> SimulationState;
	bool HasLocalRevisions() const;

	bool IsValid() const;
	// Only rule inputs participate in revision matching and forced context corrections.
	bool HasSameParameters(const FMovementSimulationContext& Other) const;
	uint32 GetParameterHash() const;
	bool Serialize(FArchive& Ar);
};

/** The CMC configuration owned by the movement rule provider, not its physical velocity/input. */
struct IMAGINEGAME_API FCharacterMovementParameters
{
	float MaxWalkSpeed = 0.f;
	float MaxWalkSpeedCrouched = 0.f;
	float MaxAcceleration = 0.f;
	float GroundFriction = 0.f;
	float BrakingDecelerationWalking = 0.f;
	FRotator RotationRate = FRotator::ZeroRotator;
	bool bOrientRotationToMovement = false;
	bool bUseControllerDesiredRotation = false;

	static FCharacterMovementParameters Capture(const UCharacterMovementComponent& Movement);
	bool Equals(const FCharacterMovementParameters& Other, bool bCompareRotation = true) const;
	uint32 GetParameterHash() const;
	bool IsValid() const;
	void Apply(UCharacterMovementComponent& Movement, bool bApplyRotation = true) const;
};
