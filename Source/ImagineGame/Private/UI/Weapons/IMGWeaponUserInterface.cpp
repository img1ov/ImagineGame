#include "UI/Weapons/IMGWeaponUserInterface.h"

#include "Equipment/IMGEquipmentManagerComponent.h"
#include "GameFramework/Pawn.h"
#include "Weapons/IMGWeaponInstance.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(IMGWeaponUserInterface)

struct FGeometry;

UIMGWeaponUserInterface::UIMGWeaponUserInterface(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
}

void UIMGWeaponUserInterface::NativeConstruct()
{
	Super::NativeConstruct();
}

void UIMGWeaponUserInterface::NativeDestruct()
{
	CurrentInstance = nullptr;
	CachedPawn.Reset();
	CachedEquipmentManager.Reset();
	Super::NativeDestruct();
}

void UIMGWeaponUserInterface::NativeTick(const FGeometry& MyGeometry, float InDeltaTime)
{
	Super::NativeTick(MyGeometry, InDeltaTime);

	APawn* Pawn = GetOwningPlayerPawn();
	if (CachedPawn.Get() != Pawn)
	{
		CachedPawn = Pawn;
		CachedEquipmentManager.Reset();
	}
	if (Pawn && !CachedEquipmentManager.IsValid())
	{
		CachedEquipmentManager = Pawn->FindComponentByClass<UIMGEquipmentManagerComponent>();
	}
	UIMGWeaponInstance* NewInstance = CachedEquipmentManager.IsValid()
		? CachedEquipmentManager->GetFirstInstanceOfType<UIMGWeaponInstance>() : nullptr;
	if (NewInstance && !NewInstance->GetInstigator())
	{
		NewInstance = nullptr;
	}
	if (CurrentInstance != NewInstance)
	{
		UIMGWeaponInstance* Previous = CurrentInstance;
		CurrentInstance = NewInstance;
		RebuildWidgetFromWeapon();
		OnWeaponChanged(Previous, CurrentInstance);
	}
}

void UIMGWeaponUserInterface::RebuildWidgetFromWeapon()
{
	
}

