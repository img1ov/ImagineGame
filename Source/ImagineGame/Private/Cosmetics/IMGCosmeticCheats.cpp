

#include "Cosmetics/IMGCosmeticCheats.h"
#include "Cosmetics/IMGCharacterPartTypes.h"
#include "Cosmetics/IMGControllerComponent_CharacterParts.h"
#include "GameFramework/CheatManagerDefines.h"
#include "System/IMGDevelopmentStatics.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(IMGCosmeticCheats)

//////////////////////////////////////////////////////////////////////
// UIMGCosmeticCheats

UIMGCosmeticCheats::UIMGCosmeticCheats()
{
#if UE_WITH_CHEAT_MANAGER
	if (HasAnyFlags(RF_ClassDefaultObject) && GetClass() == StaticClass())
	{
		RegistrationHandle = UCheatManager::RegisterForOnCheatManagerCreated(FOnCheatManagerCreated::FDelegate::CreateLambda(
			[](UCheatManager* CheatManager)
			{
				if (CheatManager && !CheatManager->FindCheatManagerExtension<ThisClass>())
				{
					CheatManager->AddCheatManagerExtension(NewObject<ThisClass>(CheatManager));
				}
			}));
	}
#endif
}

void UIMGCosmeticCheats::BeginDestroy()
{
#if UE_WITH_CHEAT_MANAGER
	UCheatManager::UnregisterFromOnCheatManagerCreated(RegistrationHandle);
	RegistrationHandle.Reset();
#endif
	Super::BeginDestroy();
}

void UIMGCosmeticCheats::AddCharacterPart(const FString& AssetName, bool bSuppressNaturalParts)
{
#if UE_WITH_CHEAT_MANAGER
	if (UIMGControllerComponent_CharacterParts* CosmeticComponent = GetCosmeticComponent())
	{
		TSubclassOf<AActor> PartClass = UIMGDevelopmentStatics::FindClassByShortName<AActor>(AssetName);
		if (PartClass != nullptr)
		{
			FIMGCharacterPart Part;
			Part.PartClass = PartClass;

			CosmeticComponent->AddCheatPart(Part, bSuppressNaturalParts);
		}
	}
#endif	
}

void UIMGCosmeticCheats::ReplaceCharacterPart(const FString& AssetName, bool bSuppressNaturalParts)
{
	ClearCharacterPartOverrides();
	AddCharacterPart(AssetName, bSuppressNaturalParts);
}

void UIMGCosmeticCheats::ClearCharacterPartOverrides()
{
#if UE_WITH_CHEAT_MANAGER
	if (UIMGControllerComponent_CharacterParts* CosmeticComponent = GetCosmeticComponent())
	{
		CosmeticComponent->ClearCheatParts();
	}
#endif	
}

UIMGControllerComponent_CharacterParts* UIMGCosmeticCheats::GetCosmeticComponent() const
{
	if (APlayerController* PC = GetPlayerController())
	{
		return PC->FindComponentByClass<UIMGControllerComponent_CharacterParts>();
	}

	return nullptr;
}

