#pragma once

#include "Abilities/GameplayAbilityTargetTypes.h"
#include "Character/Traversal/IMGTraversalTypes.h"

#include "IMGTraversalTargetData.generated.h"

/** Client intent and animation selection. Authority resolves geometry and checks the request. */
USTRUCT()
struct FIMGTraversalTargetData : public FGameplayAbilityTargetData
{
	GENERATED_BODY()

	UPROPERTY()
	FVector_NetQuantizeNormal Direction = FVector::ForwardVector;

	UPROPERTY()
	FVector_NetQuantizeNormal MovementIntent = FVector::ZeroVector;

	UPROPERTY()
	EIMGTraversalRequestSource Source = EIMGTraversalRequestSource::Manual;

	UPROPERTY()
	EIMGTraversalAction Action = EIMGTraversalAction::None;

	UPROPERTY()
	TObjectPtr<UAnimMontage> Montage = nullptr;

	UPROPERTY()
	float StartTime = 0.f;

	UPROPERTY()
	float PlayRate = 1.f;

	/** Advisory client ledge hint for disambiguating adjacent valid edges on the server; never trusted directly. */
	UPROPERTY()
	bool bHasHintFrontLedge = false;

	UPROPERTY()
	FVector_NetQuantize10 HintFrontLedge = FVector::ZeroVector;

	bool NetSerialize(FArchive& Ar, UPackageMap* Map, bool& bOutSuccess);

	virtual UScriptStruct* GetScriptStruct() const override
	{
		return StaticStruct();
	}
};

template <> struct TStructOpsTypeTraits<FIMGTraversalTargetData> : TStructOpsTypeTraitsBase2<FIMGTraversalTargetData>
{
	enum
	{
		WithNetSerializer = true
	};
};
