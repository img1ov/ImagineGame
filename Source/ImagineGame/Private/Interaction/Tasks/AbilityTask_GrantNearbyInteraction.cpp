#include "Interaction/Tasks/AbilityTask_GrantNearbyInteraction.h"

#include "AbilitySystemComponent.h"
#include "Engine/OverlapResult.h"
#include "Engine/World.h"
#include "GameFramework/Controller.h"
#include "GameFramework/Pawn.h"
#include "Interaction/IInteractableTarget.h"
#include "Interaction/InteractionOption.h"
#include "Interaction/InteractionQuery.h"
#include "Interaction/InteractionStatics.h"
#include "Physics/IMGCollisionChannels.h"
#include "TimerManager.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(AbilityTask_GrantNearbyInteraction)

UAbilityTask_GrantNearbyInteraction::UAbilityTask_GrantNearbyInteraction(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
}

UAbilityTask_GrantNearbyInteraction* UAbilityTask_GrantNearbyInteraction::GrantAbilitiesForNearbyInteractors(UGameplayAbility* OwningAbility, float InteractionScanRange, float InteractionScanRate)
{
	UAbilityTask_GrantNearbyInteraction* MyObj = NewAbilityTask<UAbilityTask_GrantNearbyInteraction>(OwningAbility);
	MyObj->InteractionScanRange = InteractionScanRange;
	MyObj->InteractionScanRate = InteractionScanRate;
	return MyObj;
}

void UAbilityTask_GrantNearbyInteraction::Activate()
{
	SetWaitingOnAvatar();

	UWorld* World = GetWorld();
	if (!World || !AbilitySystemComponent.IsValid() || !GetAvatarActor() || !GetAvatarActor()->HasAuthority() ||
		!FMath::IsFinite(InteractionScanRange) || InteractionScanRange <= 0.f ||
		!FMath::IsFinite(InteractionScanRate) || InteractionScanRate <= 0.f)
	{
		EndTask();
		return;
	}
	World->GetTimerManager().SetTimer(QueryTimerHandle, this, &ThisClass::QueryInteractables, InteractionScanRate, true);
}

void UAbilityTask_GrantNearbyInteraction::OnDestroy(bool AbilityEnded)
{
	if (UWorld* World = GetWorld())
	{
		World->GetTimerManager().ClearTimer(QueryTimerHandle);
	}

	const auto Grants = MoveTemp(InteractionAbilityCache);
	InteractionAbilityCache.Reset();
	if (UAbilitySystemComponent* ASC = AbilitySystemComponent.Get())
	{
		for (const auto& Grant : Grants)
		{
			ASC->SetRemoveAbilityOnEnd(Grant.Value);
		}
	}
	Super::OnDestroy(AbilityEnded);
}

void UAbilityTask_GrantNearbyInteraction::QueryInteractables()
{
	UWorld* World = GetWorld();
	AActor* Avatar = GetAvatarActor();
	UAbilitySystemComponent* ASC = AbilitySystemComponent.Get();
	if (!World || !IsValid(Avatar) || !Avatar->HasAuthority() || !ASC || IsFinished())
	{
		return;
	}
	FCollisionQueryParams Params(SCENE_QUERY_STAT(UAbilityTask_GrantNearbyInteraction), false, Avatar);
	TArray<FOverlapResult> Overlaps;
	World->OverlapMultiByChannel(Overlaps, Avatar->GetActorLocation(), FQuat::Identity,
		IMG_TraceChannel_Interaction, FCollisionShape::MakeSphere(InteractionScanRange), Params);
	TArray<TScriptInterface<IInteractableTarget>> Targets;
	UInteractionStatics::AppendInteractableTargetsFromOverlapResults(Overlaps, Targets);
	FInteractionQuery Query;
	Query.RequestingAvatar = Avatar;
	Query.RequestingController = Cast<APawn>(Avatar) ? Cast<APawn>(Avatar)->GetController() : Cast<AController>(Avatar->GetOwner());
	TArray<FInteractionOption> Options;
	for (const TScriptInterface<IInteractableTarget>& Target : Targets)
	{
		if (Target)
		{
			FInteractionOptionBuilder Builder(Target, Options);
			Target->GatherInteractionOptions(Query, Builder);
			if (IsFinished() || !IsValid(ASC))
			{
				return;
			}
		}
	}
	TSet<FObjectKey> NeededAbilities;
	for (const FInteractionOption& Option : Options)
	{
		if (Option.InteractionAbilityToGrant)
		{
			const FObjectKey Key(Option.InteractionAbilityToGrant);
			NeededAbilities.Add(Key);
			if (!InteractionAbilityCache.Contains(Key))
			{
				FGameplayAbilitySpec Spec(Option.InteractionAbilityToGrant, 1, INDEX_NONE, Ability);
				InteractionAbilityCache.Add(Key, Spec.Handle);
				ASC->GiveAbility(Spec);
				if (IsFinished() || !IsValid(ASC))
				{
					return;
				}
			}
		}
	}
	TArray<FGameplayAbilitySpecHandle> RemovedGrants;
	for (auto It = InteractionAbilityCache.CreateIterator(); It; ++It)
	{
		if (!NeededAbilities.Contains(It.Key()))
		{
			RemovedGrants.Add(It.Value());
			It.RemoveCurrent();
		}
	}
	for (FGameplayAbilitySpecHandle Handle : RemovedGrants)
	{
		ASC->SetRemoveAbilityOnEnd(Handle);
	}
}
