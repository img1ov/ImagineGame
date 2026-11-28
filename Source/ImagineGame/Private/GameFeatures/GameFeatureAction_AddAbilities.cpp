
#include "GameFeatures/GameFeatureAction_AddAbilities.h"
#include "Engine/GameInstance.h"
#include "Components/GameFrameworkComponentManager.h"
#include "AbilitySystem/IMGAbilitySystemComponent.h"
#include "Abilities/GameplayAbility.h"
#include "AttributeSet.h"
#include "Engine/DataTable.h"
#include "Engine/World.h"
#include "UObject/StrongObjectPtr.h"
#include "Player/IMGPlayerState.h" //@TODO: For the fname
#include "GameFeatures/GameFeatureAction_WorldActionBase.h"

#if WITH_EDITOR
#include "Misc/DataValidation.h"
#endif

#include UE_INLINE_GENERATED_CPP_BY_NAME(GameFeatureAction_AddAbilities)

#define LOCTEXT_NAMESPACE "GameFeatures"

//////////////////////////////////////////////////////////////////////
// UGameFeatureAction_AddAbilities

void UGameFeatureAction_AddAbilities::OnGameFeatureActivating(FGameFeatureActivatingContext& Context)
{
	TSharedPtr<FPerContextData>& ContextEntry = ContextData.FindOrAdd(Context);
	if (!ContextEntry)
	{
		ContextEntry = MakeShared<FPerContextData>();
	}
	const TSharedPtr<FPerContextData> ContextGuard = ContextEntry;
	FPerContextData& ActiveData = *ContextGuard;
	ActiveData.bDeactivating = true;

	if (!ensureAlways(ActiveData.ActiveExtensions.IsEmpty()) ||
		!ensureAlways(ActiveData.ComponentRequests.IsEmpty()))
	{
		Reset(ActiveData);
	}
	ActiveData.bDeactivating = false;
	Super::OnGameFeatureActivating(Context);
}

void UGameFeatureAction_AddAbilities::OnGameFeatureDeactivating(FGameFeatureDeactivatingContext& Context)
{
	Super::OnGameFeatureDeactivating(Context);
	const TSharedPtr<FPerContextData> ActiveData = ContextData.FindRef(Context);

	if (ensure(ActiveData))
	{
		ContextData.Remove(Context);
		ActiveData->bDeactivating = true;
		Reset(*ActiveData);
	}
}

#if WITH_EDITOR
EDataValidationResult UGameFeatureAction_AddAbilities::IsDataValid(FDataValidationContext& Context) const
{
	EDataValidationResult Result = CombineDataValidationResults(Super::IsDataValid(Context), EDataValidationResult::Valid);

	int32 EntryIndex = 0;
	for (const FGameFeatureAbilitiesEntry& Entry : AbilitiesList)
	{
		if (Entry.ActorClass.IsNull())
		{
			Result = EDataValidationResult::Invalid;
			Context.AddError(FText::Format(LOCTEXT("EntryHasNullActor", "Null ActorClass at index {0} in AbilitiesList"), FText::AsNumber(EntryIndex)));
		}

		if (Entry.GrantedAbilities.IsEmpty() && Entry.GrantedAttributes.IsEmpty() && Entry.GrantedAbilitySets.IsEmpty())
		{
			Result = EDataValidationResult::Invalid;
			Context.AddError(FText::Format(LOCTEXT("EntryHasNoAddOns", "Index {0} in AbilitiesList will do nothing (no granted abilities, attributes, or ability sets)"), FText::AsNumber(EntryIndex)));
		}

		int32 AbilityIndex = 0;
		for (const FIMGAbilityGrant& Ability : Entry.GrantedAbilities)
		{
			if (Ability.AbilityType.IsNull())
			{
				Result = EDataValidationResult::Invalid;
				Context.AddError(FText::Format(LOCTEXT("EntryHasNullAbility", "Null AbilityType at index {0} in AbilitiesList[{1}].GrantedAbilities"), FText::AsNumber(AbilityIndex), FText::AsNumber(EntryIndex)));
			}
			++AbilityIndex;
		}

		int32 AttributesIndex = 0;
		for (const FIMGAttributeSetGrant& Attributes : Entry.GrantedAttributes)
		{
			if (Attributes.AttributeSetType.IsNull())
			{
				Result = EDataValidationResult::Invalid;
				Context.AddError(FText::Format(LOCTEXT("EntryHasNullAttributeSet", "Null AttributeSetType at index {0} in AbilitiesList[{1}].GrantedAttributes"), FText::AsNumber(AttributesIndex), FText::AsNumber(EntryIndex)));
			}
			++AttributesIndex;
		}

		int32 AttributeSetIndex = 0;
		for (const TSoftObjectPtr<const UIMGAbilitySet>& AttributeSetPtr : Entry.GrantedAbilitySets)
		{
			if (AttributeSetPtr.IsNull())
			{
				Result = EDataValidationResult::Invalid;
				Context.AddError(FText::Format(LOCTEXT("EntryHasNullAttributeSet", "Null AbilitySet at index {0} in AbilitiesList[{1}].GrantedAbilitySets"), FText::AsNumber(AttributeSetIndex), FText::AsNumber(EntryIndex)));
			}
			++AttributeSetIndex;
		}
		++EntryIndex;
	}

	return Result;
}
#endif

void UGameFeatureAction_AddAbilities::AddToWorld(const FWorldContext& WorldContext, const FGameFeatureStateChangeContext& ChangeContext)
{
	UWorld* World = WorldContext.World();
	UGameInstance* GameInstance = WorldContext.OwningGameInstance;
	TSharedPtr<FPerContextData>& ContextEntry = ContextData.FindOrAdd(ChangeContext);
	if (!ContextEntry)
	{
		ContextEntry = MakeShared<FPerContextData>();
	}
	const TSharedPtr<FPerContextData> ContextGuard = ContextEntry;
	FPerContextData& ActiveData = *ContextGuard;

	if ((GameInstance != nullptr) && (World != nullptr) && World->IsGameWorld())
	{
		if (UGameFrameworkComponentManager* ComponentMan = UGameInstance::GetSubsystem<UGameFrameworkComponentManager>(GameInstance))
		{
			int32 EntryIndex = 0;
			for (const FGameFeatureAbilitiesEntry& Entry : AbilitiesList)
			{
				if (!Entry.ActorClass.IsNull())
				{
					UGameFrameworkComponentManager::FExtensionHandlerDelegate AddAbilitiesDelegate = UGameFrameworkComponentManager::FExtensionHandlerDelegate::CreateUObject(
						this, &UGameFeatureAction_AddAbilities::HandleActorExtension, EntryIndex, ChangeContext);
					TSharedPtr<FComponentRequestHandle> ExtensionRequestHandle = ComponentMan->AddExtensionHandler(Entry.ActorClass, AddAbilitiesDelegate);

					ActiveData.ComponentRequests.Add(ExtensionRequestHandle);
				}
				++EntryIndex;
			}
		}
	}
}

void UGameFeatureAction_AddAbilities::Reset(FPerContextData& ActiveData)
{
	while (!ActiveData.ActiveExtensions.IsEmpty())
	{
		auto ExtensionIt = ActiveData.ActiveExtensions.CreateIterator();
		if (AActor* Actor = ExtensionIt->Key.Get())
		{
			RemoveActorAbilities(Actor, ActiveData);
		}
		else
		{
			const TSharedPtr<FActorExtensions> Extensions = ExtensionIt->Value;
			ExtensionIt.RemoveCurrent();
			if (Extensions)
			{
				RemoveGrantedExtensions(*Extensions);
			}
		}
	}

	ActiveData.ComponentRequests.Empty();
}

void UGameFeatureAction_AddAbilities::HandleActorExtension(AActor* Actor, FName EventName, int32 EntryIndex, FGameFeatureStateChangeContext ChangeContext)
{
	const TSharedPtr<FPerContextData> ActiveData = ContextData.FindRef(ChangeContext);
	if (AbilitiesList.IsValidIndex(EntryIndex) && ActiveData && !ActiveData->bDeactivating)
	{
		const FGameFeatureAbilitiesEntry& Entry = AbilitiesList[EntryIndex];
		if ((EventName == UGameFrameworkComponentManager::NAME_ExtensionRemoved) || (EventName == UGameFrameworkComponentManager::NAME_ReceiverRemoved))
		{
			RemoveActorAbilities(Actor, *ActiveData);
		}
		else if ((EventName == UGameFrameworkComponentManager::NAME_ExtensionAdded) || (EventName == AIMGPlayerState::NAME_IMGAbilityReady))
		{
			AddActorAbilities(Actor, Entry, *ActiveData);
		}
	}
}

void UGameFeatureAction_AddAbilities::AddActorAbilities(AActor* Actor, const FGameFeatureAbilitiesEntry& AbilitiesEntry, FPerContextData& ActiveData)
{
	if (!IsValid(Actor) || !Actor->HasAuthority() || ActiveData.bDeactivating || ActiveData.ActiveExtensions.Contains(Actor))
	{
		return;
	}
	UIMGAbilitySystemComponent* ASC = Cast<UIMGAbilitySystemComponent>(
		FindOrAddComponentForActor<UAbilitySystemComponent>(Actor, AbilitiesEntry, ActiveData));
	if (!IsValid(ASC) || ActiveData.bDeactivating || !IsValid(Actor) || ActiveData.ActiveExtensions.Contains(Actor))
	{
		return;
	}
	const TWeakObjectPtr<AActor> ActorKey = Actor;
	const TSharedPtr<FActorExtensions> Extensions = MakeShared<FActorExtensions>();
	Extensions->AbilitySystem = ASC;
	ActiveData.ActiveExtensions.Add(ActorKey, Extensions);
	const auto CanContinue = [&]()
	{
		return !ActiveData.bDeactivating && ActorKey.IsValid() && !ActorKey->IsActorBeingDestroyed() &&
			Extensions->AbilitySystem.IsValid() && !ASC->IsBeingDestroyed() &&
			ActiveData.ActiveExtensions.FindRef(ActorKey) == Extensions;
	};
	for (const FIMGAbilityGrant& Grant : AbilitiesEntry.GrantedAbilities)
	{
		if (TSubclassOf<UGameplayAbility> AbilityClass = Grant.AbilityType.LoadSynchronous())
		{
			if (!CanContinue())
			{
				RemoveGrantedExtensions(*Extensions);
				return;
			}
			FGameplayAbilitySpec Spec(AbilityClass);
			Extensions->Abilities.Add(ASC->GiveAbility(Spec));
			if (!CanContinue())
			{
				RemoveGrantedExtensions(*Extensions);
				return;
			}
		}
	}
	for (const FIMGAttributeSetGrant& Grant : AbilitiesEntry.GrantedAttributes)
	{
		if (TSubclassOf<UAttributeSet> SetClass = Grant.AttributeSetType.LoadSynchronous())
		{
			if (!CanContinue())
			{
				RemoveGrantedExtensions(*Extensions);
				return;
			}
			UAttributeSet* Set = NewObject<UAttributeSet>(ASC->GetOwner(), SetClass);
			const TStrongObjectPtr<UAttributeSet> SetGuard(Set);
			if (UDataTable* Data = Grant.InitializationData.LoadSynchronous())
			{
				Set->InitFromMetaDataTable(Data);
			}
			if (!CanContinue())
			{
				RemoveGrantedExtensions(*Extensions);
				return;
			}
			Extensions->Attributes.Add(Set);
			ASC->AddRuntimeAttributeSet(Set);
			if (!CanContinue())
			{
				RemoveGrantedExtensions(*Extensions);
				return;
			}
		}
	}
	for (const TSoftObjectPtr<const UIMGAbilitySet>& SetPtr : AbilitiesEntry.GrantedAbilitySets)
	{
		if (const UIMGAbilitySet* Set = SetPtr.Get())
		{
			// Grant callbacks may remove this actor's record; never pass a map/array element into them.
			FIMGAbilitySet_GrantedHandles Handles;
			Set->GiveToAbilitySystem(ASC, &Handles);
			Extensions->AbilitySetHandles.Add(MoveTemp(Handles));
			if (!CanContinue())
			{
				RemoveGrantedExtensions(*Extensions);
				return;
			}
		}
	}
}

void UGameFeatureAction_AddAbilities::RemoveGrantedExtensions(FActorExtensions& Extensions)
{
	const TWeakObjectPtr<UIMGAbilitySystemComponent> WeakASC = Extensions.AbilitySystem;
	const auto Attributes = MoveTemp(Extensions.Attributes);
	const auto Abilities = MoveTemp(Extensions.Abilities);
	auto AbilitySets = MoveTemp(Extensions.AbilitySetHandles);
	Extensions.Attributes.Reset();
	Extensions.Abilities.Reset();
	Extensions.AbilitySetHandles.Reset();
	for (const TWeakObjectPtr<UAttributeSet>& Attribute : Attributes)
	{
		if (WeakASC.IsValid() && Attribute.IsValid())
		{
			WeakASC->RemoveRuntimeAttributeSet(Attribute.Get());
		}
	}
	for (FGameplayAbilitySpecHandle Handle : Abilities)
	{
		if (WeakASC.IsValid())
		{
			WeakASC->SetRemoveAbilityOnEnd(Handle);
		}
	}
	for (FIMGAbilitySet_GrantedHandles& Handles : AbilitySets)
	{
		if (WeakASC.IsValid())
		{
			Handles.TakeFromAbilitySystem(WeakASC.Get());
		}
	}
}

void UGameFeatureAction_AddAbilities::RemoveActorAbilities(AActor* Actor, FPerContextData& ActiveData)
{
	TSharedPtr<FActorExtensions> Extensions;
	if (ActiveData.ActiveExtensions.RemoveAndCopyValue(Actor, Extensions) && Extensions)
	{
		RemoveGrantedExtensions(*Extensions);
	}
}

UActorComponent* UGameFeatureAction_AddAbilities::FindOrAddComponentForActor(UClass* ComponentType, AActor* Actor, const FGameFeatureAbilitiesEntry& AbilitiesEntry, FPerContextData& ActiveData)
{
	UActorComponent* Component = Actor->FindComponentByClass(ComponentType);

	bool bMakeComponentRequest = (Component == nullptr);
	if (Component)
	{
		// Check to see if this component was created from a different `UGameFrameworkComponentManager` request.
		// `Native` is what `CreationMethod` defaults to for dynamically added components.
		if (Component->CreationMethod == EComponentCreationMethod::Native)
		{
			// Attempt to tell the difference between a true native component and one created by the GameFrameworkComponent system.
			// If it is from the UGameFrameworkComponentManager, then we need to make another request (requests are ref counted).
			UObject* ComponentArchetype = Component->GetArchetype();
			bMakeComponentRequest = ComponentArchetype->HasAnyFlags(RF_ClassDefaultObject);
		}
	}

	if (bMakeComponentRequest)
	{
		UWorld* World = Actor->GetWorld();
		UGameInstance* GameInstance = World->GetGameInstance();

		if (UGameFrameworkComponentManager* ComponentMan = UGameInstance::GetSubsystem<UGameFrameworkComponentManager>(GameInstance))
		{
			TSharedPtr<FComponentRequestHandle> RequestHandle = ComponentMan->AddComponentRequest(AbilitiesEntry.ActorClass, ComponentType);
			ActiveData.ComponentRequests.Add(RequestHandle);
		}

		if (!Component)
		{
			Component = Actor->FindComponentByClass(ComponentType);
			ensureAlways(Component);
		}
	}

	return Component;
}

#undef LOCTEXT_NAMESPACE
