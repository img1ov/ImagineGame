
#include "GameFeatures/GameFeatureAction_AddWidget.h"
#include "Components/GameFrameworkComponentManager.h"
#include "Engine/GameInstance.h"
#include "GameFeatures/GameFeatureAction_WorldActionBase.h"
#include "GameFeaturesSubsystemSettings.h"
#include "CommonUIExtensions.h"
#include "UI/IMGHUD.h"

#if WITH_EDITOR
#include "Misc/DataValidation.h"
#endif

#include UE_INLINE_GENERATED_CPP_BY_NAME(GameFeatureAction_AddWidget)

#define LOCTEXT_NAMESPACE "IMGGameFeatures"

//////////////////////////////////////////////////////////////////////
// UGameFeatureAction_AddWidgets

void UGameFeatureAction_AddWidgets::OnGameFeatureDeactivating(FGameFeatureDeactivatingContext& Context)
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

#if WITH_EDITORONLY_DATA
void UGameFeatureAction_AddWidgets::AddAdditionalAssetBundleData(FAssetBundleData& AssetBundleData)
{
	for (const FIMGHUDElementEntry& Entry : Widgets)
	{
		AssetBundleData.AddBundleAsset(UGameFeaturesSubsystemSettings::LoadStateClient, Entry.WidgetClass.ToSoftObjectPath().GetAssetPath());
	}
}
#endif

#if WITH_EDITOR
EDataValidationResult UGameFeatureAction_AddWidgets::IsDataValid(FDataValidationContext& Context) const
{
	EDataValidationResult Result = CombineDataValidationResults(Super::IsDataValid(Context), EDataValidationResult::Valid);

	{
		int32 EntryIndex = 0;
		for (const FIMGHUDLayoutRequest& Entry : Layout)
		{
			if (Entry.LayoutClass.IsNull())
			{
				Result = EDataValidationResult::Invalid;
				Context.AddError(FText::Format(LOCTEXT("LayoutHasNullClass", "Null WidgetClass at index {0} in Layout"), FText::AsNumber(EntryIndex)));
			}

			if (!Entry.LayerID.IsValid())
			{
				Result = EDataValidationResult::Invalid;
				Context.AddError(FText::Format(LOCTEXT("LayoutHasNoTag", "LayerID is not set at index {0} in Widgets"), FText::AsNumber(EntryIndex)));
			}

			++EntryIndex;
		}
	}

	{
		int32 EntryIndex = 0;
		for (const FIMGHUDElementEntry& Entry : Widgets)
		{
			if (Entry.WidgetClass.IsNull())
			{
				Result = EDataValidationResult::Invalid;
				Context.AddError(FText::Format(LOCTEXT("EntryHasNullClass", "Null WidgetClass at index {0} in Widgets"), FText::AsNumber(EntryIndex)));
			}

			if (!Entry.SlotID.IsValid())
			{
				Result = EDataValidationResult::Invalid;
				Context.AddError(FText::Format(LOCTEXT("EntryHasNoTag", "SlotID is not set at index {0} in Widgets"), FText::AsNumber(EntryIndex)));
			}
			++EntryIndex;
		}
	}

	return Result;
}
#endif

void UGameFeatureAction_AddWidgets::AddToWorld(const FWorldContext& WorldContext, const FGameFeatureStateChangeContext& ChangeContext)
{
	UWorld* World = WorldContext.World();
	UGameInstance* GameInstance = WorldContext.OwningGameInstance;
	TSharedPtr<FPerContextData>& ContextEntry = ContextData.FindOrAdd(ChangeContext);
	if (!ContextEntry) { ContextEntry = MakeShared<FPerContextData>(); }
	const TSharedPtr<FPerContextData> ContextGuard = ContextEntry;
	FPerContextData& ActiveData = *ContextGuard;

	if ((GameInstance != nullptr) && (World != nullptr) && World->IsGameWorld())
	{
		if (UGameFrameworkComponentManager* ComponentManager = UGameInstance::GetSubsystem<UGameFrameworkComponentManager>(GameInstance))
		{
			TSoftClassPtr<AActor> HUDActorClass = AIMGHUD::StaticClass();

			TSharedPtr<FComponentRequestHandle> ExtensionRequestHandle = ComponentManager->AddExtensionHandler(
				HUDActorClass,
				UGameFrameworkComponentManager::FExtensionHandlerDelegate::CreateUObject(this, &ThisClass::HandleActorExtension, ChangeContext));
			ActiveData.ComponentRequests.Add(ExtensionRequestHandle);
		}
	}
}

void UGameFeatureAction_AddWidgets::ReleaseWidgets(FPerActorData& ActorData)
{
	const auto Layouts = MoveTemp(ActorData.LayoutsAdded);
	auto Extensions = MoveTemp(ActorData.ExtensionHandles);
	ActorData.LayoutsAdded.Reset();
	ActorData.ExtensionHandles.Reset();
	for (const auto& AddedLayout : Layouts)
	{
		if (AddedLayout.IsValid())
		{
			AddedLayout->DeactivateWidget();
		}
	}
	for (FUIExtensionHandle& Handle : Extensions)
	{
		Handle.Unregister();
	}
}

void UGameFeatureAction_AddWidgets::Reset(FPerContextData& ActiveData)
{
	auto Requests = MoveTemp(ActiveData.ComponentRequests);
	const auto Actors = MoveTemp(ActiveData.ActorData);
	ActiveData.ComponentRequests.Reset();
	ActiveData.ActorData.Reset();
	Requests.Reset();
	for (const auto& Pair : Actors)
	{
		if (Pair.Value)
		{
			ReleaseWidgets(*Pair.Value);
		}
	}
}

void UGameFeatureAction_AddWidgets::HandleActorExtension(AActor* Actor, FName EventName, FGameFeatureStateChangeContext ChangeContext)
{
	const TSharedPtr<FPerContextData> ContextGuard = ContextData.FindRef(ChangeContext);
	if (!ContextGuard || ContextGuard->bDeactivating)
	{
		return;
	}
	FPerContextData& ActiveData = *ContextGuard;
	if ((EventName == UGameFrameworkComponentManager::NAME_ExtensionRemoved) || (EventName == UGameFrameworkComponentManager::NAME_ReceiverRemoved))
	{
		RemoveWidgets(Actor, ActiveData);
	}
	else if ((EventName == UGameFrameworkComponentManager::NAME_ExtensionAdded) || (EventName == UGameFrameworkComponentManager::NAME_GameActorReady))
	{
		AddWidgets(Actor, ActiveData);
	}
	if (ActiveData.bDeactivating)
	{
		Reset(ActiveData);
	}
}

void UGameFeatureAction_AddWidgets::AddWidgets(AActor* Actor, FPerContextData& ActiveData)
{
	AIMGHUD* HUD = CastChecked<AIMGHUD>(Actor);

	if (!HUD->GetOwningPlayerController())
	{
		return;
	}

	if (ULocalPlayer* LocalPlayer = Cast<ULocalPlayer>(HUD->GetOwningPlayerController()->Player))
	{
		if (ActiveData.ActorData.Contains(HUD) || ActiveData.bDeactivating)
		{
			return;
		}
		const TSharedPtr<FPerActorData> ActorData = MakeShared<FPerActorData>();
		ActiveData.ActorData.Add(HUD, ActorData);

		for (const FIMGHUDLayoutRequest& Entry : Layout)
		{
			if (TSubclassOf<UCommonActivatableWidget> ConcreteWidgetClass = Entry.LayoutClass.Get())
			{
				ActorData->LayoutsAdded.Add(UCommonUIExtensions::PushContentToLayer_ForPlayer(LocalPlayer, Entry.LayerID, ConcreteWidgetClass));
				if (ActiveData.bDeactivating || ActiveData.ActorData.FindRef(HUD) != ActorData)
				{
					ReleaseWidgets(*ActorData);
					return;
				}
			}
		}

		UUIExtensionSubsystem* ExtensionSubsystem = HUD->GetWorld()->GetSubsystem<UUIExtensionSubsystem>();
		for (const FIMGHUDElementEntry& Entry : Widgets)
		{
			if (ExtensionSubsystem)
			{
				ActorData->ExtensionHandles.Add(ExtensionSubsystem->RegisterExtensionAsWidgetForContext(Entry.SlotID, LocalPlayer, Entry.WidgetClass.Get(), -1));
			}
			if (ActiveData.bDeactivating || ActiveData.ActorData.FindRef(HUD) != ActorData)
			{
				ReleaseWidgets(*ActorData);
				return;
			}
		}
	}
}

void UGameFeatureAction_AddWidgets::RemoveWidgets(AActor* Actor, FPerContextData& ActiveData)
{
	TSharedPtr<FPerActorData> ActorData;
	if (ActiveData.ActorData.RemoveAndCopyValue(Actor, ActorData) && ActorData)
	{
		ReleaseWidgets(*ActorData);
	}
}

#undef LOCTEXT_NAMESPACE
