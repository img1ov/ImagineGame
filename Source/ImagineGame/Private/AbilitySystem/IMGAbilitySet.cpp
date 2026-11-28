
#include "AbilitySystem/IMGAbilitySet.h"

#include "IMGLogChannels.h"
#include "AbilitySystem/IMGAbilitySystemComponent.h"
#include "AbilitySystem/Abilities/IMGGameplayAbility.h"

void FIMGAbilitySet_GrantedHandles::AddAbilitySpecHandle(const FGameplayAbilitySpecHandle& Handle)
{
	if (Handle.IsValid())
	{
		AbilitySpecHandles.Add(Handle);
	}
}

void FIMGAbilitySet_GrantedHandles::AddGameplayEffectHandle(const FActiveGameplayEffectHandle& Handle)
{
	if (Handle.IsValid())
	{
		GameplayEffectHandles.Add(Handle);
	}
}

void FIMGAbilitySet_GrantedHandles::AddAttributeSet(UAttributeSet* Set)
{
	if (Set)
	{
		GrantedAttributeSets.Add(Set);
	}
}

void FIMGAbilitySet_GrantedHandles::TakeFromAbilitySystem(UIMGAbilitySystemComponent* IMGASC)
{
	if (!IsValid(IMGASC) || !IMGASC->IsOwnerActorAuthoritative())
	{
		return;
	}
	const TWeakObjectPtr<UIMGAbilitySystemComponent> ASC = IMGASC;
	const auto Abilities = MoveTemp(AbilitySpecHandles);
	const auto Effects = MoveTemp(GameplayEffectHandles);
	const auto Attributes = MoveTemp(GrantedAttributeSets);
	AbilitySpecHandles.Reset();
	GameplayEffectHandles.Reset();
	GrantedAttributeSets.Reset();
	for (FGameplayAbilitySpecHandle Handle : Abilities)
	{
		if (ASC.IsValid() && Handle.IsValid())
		{
			ASC->ClearAbility(Handle);
		}
	}
	for (FActiveGameplayEffectHandle Handle : Effects)
	{
		if (ASC.IsValid() && Handle.IsValid())
		{
			ASC->RemoveActiveGameplayEffect(Handle);
		}
	}
	for (const TWeakObjectPtr<UAttributeSet>& Set : Attributes)
	{
		if (ASC.IsValid() && Set.IsValid())
		{
			ASC->RemoveRuntimeAttributeSet(Set.Get());
		}
	}
}

UIMGAbilitySet::UIMGAbilitySet(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
}

void UIMGAbilitySet::GiveToAbilitySystem(UIMGAbilitySystemComponent* IMGASC, FIMGAbilitySet_GrantedHandles* OutGrantedHandles, UObject* SourceObject) const
{
	check(IMGASC);

	if (!IMGASC->IsOwnerActorAuthoritative())
	{
		// Must be authoritative to give or take ability sets.
		return;;
	}

	// Grant the attribute sets.
	for (int32 SetIndex = 0; SetIndex < GrantedAttributes.Num(); ++SetIndex)
	{
		const FIMGAbilitySet_AttributeSet& SetToGrant = GrantedAttributes[SetIndex];

		if (!IsValid(SetToGrant.AttributeSet))
		{
			UE_LOG(LogIMGAbilitySystem, Error, TEXT("GrantedAttributes[%d] on ability set [%s] is not valid"), SetIndex, *GetNameSafe(this));
			continue;
		}

		UAttributeSet* NewSet = NewObject<UAttributeSet>(IMGASC->GetOwner(), SetToGrant.AttributeSet);
		IMGASC->AddRuntimeAttributeSet(NewSet);

		if (OutGrantedHandles)
		{
			OutGrantedHandles->AddAttributeSet(NewSet);
		}
	}

	// Grant the gameplay abilities.
	for (int32 AbilityIndex = 0; AbilityIndex < GrantedGameplayAbilities.Num(); ++AbilityIndex)
	{
		const FIMGAbilitySet_GameplayAbility& AbilityToGrant = GrantedGameplayAbilities[AbilityIndex];

		if (!IsValid(AbilityToGrant.Ability))
		{
			UE_LOG(LogIMGAbilitySystem, Error, TEXT("GrantedGameplayAbilities[%d] on ability set [%s] is not valid."), AbilityIndex, *GetNameSafe(this));
			continue;
		}

		UIMGGameplayAbility* AbilityCDO = AbilityToGrant.Ability->GetDefaultObject<UIMGGameplayAbility>();
		
		FGameplayAbilitySpec AbilitySpec(AbilityCDO, AbilityToGrant.AbilityLevel);
		
		AbilitySpec.SourceObject = SourceObject;
		AbilitySpec.GetDynamicSpecSourceTags().AddTag(AbilityToGrant.InputTag);

		const FGameplayAbilitySpecHandle AbilitySpecHandle = IMGASC->GiveAbility(AbilitySpec);

		if (OutGrantedHandles)
		{
			OutGrantedHandles->AddAbilitySpecHandle(AbilitySpecHandle);
		}
	}

	// Grant the gameplay effects.
	for (int32 EffectIndex = 0; EffectIndex < GrantedGameplayEffects.Num(); ++EffectIndex)
	{
		const FIMGAbilitySet_GameplayEffect& EffectToGrant = GrantedGameplayEffects[EffectIndex];

		if (!IsValid(EffectToGrant.GameplayEffect))
		{
			UE_LOG(LogIMGAbilitySystem, Error, TEXT("GrantedGameplayEffects[%d] on ability set [%s] is not valid"), EffectIndex, *GetNameSafe(this));
			continue;
		}

		const UGameplayEffect* GameplayEffect = EffectToGrant.GameplayEffect->GetDefaultObject<UGameplayEffect>();
		const FActiveGameplayEffectHandle GameplayEffectHandle = IMGASC->ApplyGameplayEffectToSelf(GameplayEffect, EffectToGrant.EffectLevel, IMGASC->MakeEffectContext());

		if (OutGrantedHandles)
		{
			OutGrantedHandles->AddGameplayEffectHandle(GameplayEffectHandle);
		}
	}
}
