

#include "GameFeatures/GameFeatureAction_AddInputBinding.h"
#include "Components/GameFrameworkComponentManager.h"
#include "Engine/GameInstance.h"
#include "GameFramework/PlayerController.h"
#include "Engine/World.h"
#include "GameFramework/Pawn.h"
#include "EnhancedInputSubsystems.h"
#include "Engine/LocalPlayer.h"
#include "Character/IMGHeroComponent.h"
#include "GameFeatures/GameFeatureAction_WorldActionBase.h"
#include "Input/IMGInputConfig.h"

#if WITH_EDITOR
#include "Misc/DataValidation.h"
#endif

#include UE_INLINE_GENERATED_CPP_BY_NAME(GameFeatureAction_AddInputBinding)

#define LOCTEXT_NAMESPACE "GameFeatures"

//////////////////////////////////////////////////////////////////////
// UGameFeatureAction_AddInputBinding

void UGameFeatureAction_AddInputBinding::OnGameFeatureActivating(FGameFeatureActivatingContext& Context)
{
	TSharedPtr<FPerContextData>& ContextEntry = ContextData.FindOrAdd(Context);
	if (!ContextEntry)
	{
		ContextEntry = MakeShared<FPerContextData>();
	}
	const TSharedPtr<FPerContextData> ContextGuard = ContextEntry;
	FPerContextData& ActiveData = *ContextGuard;
	ActiveData.bDeactivating = true;
	if (!ensure(ActiveData.ExtensionRequestHandles.IsEmpty()) ||
		!ensure(ActiveData.PawnsAddedTo.IsEmpty()))
	{
		Reset(ActiveData);
	}
	ActiveData.bDeactivating = false;
	Super::OnGameFeatureActivating(Context);
}

void UGameFeatureAction_AddInputBinding::OnGameFeatureDeactivating(FGameFeatureDeactivatingContext& Context)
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
EDataValidationResult UGameFeatureAction_AddInputBinding::IsDataValid(class FDataValidationContext& Context) const
{
	EDataValidationResult Result = CombineDataValidationResults(Super::IsDataValid(Context), EDataValidationResult::Valid);

	int32 Index = 0;

	for (const TSoftObjectPtr<const UIMGInputConfig>& Entry : InputConfigs)
	{
		if (Entry.IsNull())
		{
			Result = EDataValidationResult::Invalid;
			Context.AddError(FText::Format(LOCTEXT("NullInputConfig", "Null InputConfig at index {0}."), Index));
		}
		++Index;
	}

	return Result;
}
#endif

void UGameFeatureAction_AddInputBinding::AddToWorld(const FWorldContext& WorldContext,
	const FGameFeatureStateChangeContext& ChangeContext)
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
		if (UGameFrameworkComponentManager* ComponentManager = UGameInstance::GetSubsystem<UGameFrameworkComponentManager>(GameInstance))
		{
			UGameFrameworkComponentManager::FExtensionHandlerDelegate AddAbilitiesDelegate =
				UGameFrameworkComponentManager::FExtensionHandlerDelegate::CreateUObject(this, &ThisClass::HandlePawnExtension, ChangeContext);
			TSharedPtr<FComponentRequestHandle> ExtensionRequestHandle =
				ComponentManager->AddExtensionHandler(APawn::StaticClass(), AddAbilitiesDelegate);

			ActiveData.ExtensionRequestHandles.Add(ExtensionRequestHandle);
		}
	}
}

void UGameFeatureAction_AddInputBinding::Reset(FPerContextData& ActiveData)
{
	ActiveData.ExtensionRequestHandles.Empty();

	while (!ActiveData.PawnsAddedTo.IsEmpty())
	{
		RemoveInputMapping(ActiveData.PawnsAddedTo.CreateConstIterator().Key(), ActiveData);
	}
}

void UGameFeatureAction_AddInputBinding::HandlePawnExtension(AActor* Actor, FName EventName,
	FGameFeatureStateChangeContext ChangeContext)
{
	APawn* AsPawn = CastChecked<APawn>(Actor);
	const TSharedPtr<FPerContextData> ContextGuard = ContextData.FindRef(ChangeContext);
	if (!ContextGuard || ContextGuard->bDeactivating)
	{
		return;
	}
	FPerContextData& ActiveData = *ContextGuard;

	if ((EventName == UGameFrameworkComponentManager::NAME_ExtensionRemoved) || (EventName == UGameFrameworkComponentManager::NAME_ReceiverRemoved))
	{
		RemoveInputMapping(AsPawn, ActiveData);
	}
	else if ((EventName == UGameFrameworkComponentManager::NAME_ExtensionAdded) || (EventName == UIMGHeroComponent::NAME_BindInputsNow))
	{
		AddInputMappingForPlayer(AsPawn, ActiveData);
	}
	if (ActiveData.bDeactivating)
	{
		Reset(ActiveData);
	}
}

void UGameFeatureAction_AddInputBinding::AddInputMappingForPlayer(APawn* Pawn, FPerContextData& ActiveData)
{
	APlayerController* PlayerController = Cast<APlayerController>(Pawn->GetController());

	if (ULocalPlayer* LocalPlayer = PlayerController ? PlayerController->GetLocalPlayer() : nullptr)
	{
		if (UEnhancedInputLocalPlayerSubsystem* InputSystem = LocalPlayer->GetSubsystem<UEnhancedInputLocalPlayerSubsystem>())
		{
			UIMGHeroComponent* HeroComponent = Pawn->FindComponentByClass<UIMGHeroComponent>();
			if (HeroComponent && HeroComponent->IsReadyToBindInputs())
			{
				if (const auto* PreviousHero = ActiveData.PawnsAddedTo.Find(Pawn); PreviousHero && PreviousHero->Get() != HeroComponent)
				{
					RemoveInputMapping(Pawn, ActiveData);
				}
				for (const TSoftObjectPtr<const UIMGInputConfig>& Entry : InputConfigs)
				{
					if (const UIMGInputConfig* BindSet = Entry.Get())
					{
						HeroComponent->AddAdditionalInputConfig(BindSet, this);
					}
				}
				ActiveData.PawnsAddedTo.Add(Pawn, HeroComponent);
			}
		}
		else
		{
			UE_LOG(LogGameFeatures, Error, TEXT("Failed to find `UEnhancedInputLocalPlayerSubsystem` for local player. Input mappings will not be added. Make sure you're set to use the EnhancedInput system via config file."));
		}
	}
}

void UGameFeatureAction_AddInputBinding::RemoveInputMapping(TWeakObjectPtr<APawn> Pawn, FPerContextData& ActiveData)
{
	TWeakObjectPtr<UIMGHeroComponent> HeroPtr;
	if (!ActiveData.PawnsAddedTo.RemoveAndCopyValue(Pawn, HeroPtr))
	{
		return;
	}
	if (UIMGHeroComponent* HeroComponent = HeroPtr.Get())
	{
		for (const TSoftObjectPtr<const UIMGInputConfig>& Entry : InputConfigs)
		{
			if (const UIMGInputConfig* InputConfig = Entry.Get())
			{
				HeroComponent->RemoveAdditionalInputConfig(InputConfig, this);
			}
		}
	}
}

#undef LOCTEXT_NAMESPACE
