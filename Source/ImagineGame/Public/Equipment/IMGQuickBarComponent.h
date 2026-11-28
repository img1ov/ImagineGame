
#pragma once

#include "Components/ControllerComponent.h"
#include "Inventory/IMGInventoryItemInstance.h"

#include "IMGQuickBarComponent.generated.h"

class AActor;
class APawn;
class UIMGEquipmentInstance;
class UIMGEquipmentManagerComponent;
class UObject;
struct FFrame;

/*
 * UIMGQuickBarComponent
 */
UCLASS(Blueprintable, meta=(BlueprintSpawnableComponent))
class IMAGINEGAME_API UIMGQuickBarComponent : public UControllerComponent
{
	GENERATED_BODY()

public:
	UIMGQuickBarComponent(const FObjectInitializer& ObjectInitializer = FObjectInitializer::Get());

	UFUNCTION(BlueprintCallable, Category="IMG")
	void CycleActiveSlotForward();

	UFUNCTION(BlueprintCallable, Category="IMG")
	void CycleActiveSlotBackward();

	UFUNCTION(Server, Reliable, BlueprintCallable, Category="IMG")
	void SetActiveSlotIndex(int32 NewIndex);

	UFUNCTION(BlueprintCallable, BlueprintPure=false)
	TArray<UIMGInventoryItemInstance*> GetSlots() const
	{
		return Slots;
	}

	UFUNCTION(BlueprintCallable, BlueprintPure=false)
	int32 GetActiveSlotIndex() const { return ActiveSlotIndex; }

	UFUNCTION(BlueprintCallable, BlueprintPure = false)
	UIMGInventoryItemInstance* GetActiveSlotItem() const;

	UFUNCTION(BlueprintCallable, BlueprintPure=false)
	int32 GetNextFreeItemSlot() const;

	UFUNCTION(BlueprintCallable, BlueprintAuthorityOnly)
	void AddItemToSlot(int32 SlotIndex, UIMGInventoryItemInstance* Item);

	UFUNCTION(BlueprintCallable, BlueprintAuthorityOnly)
	UIMGInventoryItemInstance* RemoveItemFromSlot(int32 SlotIndex);

	virtual void BeginPlay() override;
	virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;

private:
	void UnequipItemInSlot();
	void EquipItemInSlot();

	UFUNCTION()
	void HandlePossessedPawnChanged(APawn* OldPawn, APawn* NewPawn);

	UIMGEquipmentManagerComponent* FindEquipmentManager() const;

protected:
	UPROPERTY(EditDefaultsOnly, Category=QuickBar, meta=(ClampMin="1"))
	int32 NumSlots = 3;

	UFUNCTION()
	void OnRep_Slots();

	UFUNCTION()
	void OnRep_ActiveSlotIndex();

private:
	UPROPERTY(ReplicatedUsing=OnRep_Slots)
	TArray<TObjectPtr<UIMGInventoryItemInstance>> Slots;

	UPROPERTY(ReplicatedUsing=OnRep_ActiveSlotIndex)
	int32 ActiveSlotIndex = -1;

	UPROPERTY()
	TObjectPtr<UIMGEquipmentInstance> EquippedItem;

	TWeakObjectPtr<APawn> ActiveSlotPawn;
	uint32 SelectionRevision = 0;
	bool bEndingPlay = false;
};


USTRUCT(BlueprintType)
struct FIMGQuickBarSlotsChangedMessage
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category=Inventory)
	TObjectPtr<AActor> Owner = nullptr;

	UPROPERTY(BlueprintReadOnly, Category = Inventory)
	TArray<TObjectPtr<UIMGInventoryItemInstance>> Slots;
};


USTRUCT(BlueprintType)
struct FIMGQuickBarActiveIndexChangedMessage
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category=Inventory)
	TObjectPtr<AActor> Owner = nullptr;

	UPROPERTY(BlueprintReadOnly, Category=Inventory)
	int32 ActiveIndex = 0;
};
