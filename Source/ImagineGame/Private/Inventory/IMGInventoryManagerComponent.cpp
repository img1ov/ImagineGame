
#include "Inventory/IMGInventoryManagerComponent.h"

#include "Engine/ActorChannel.h"
#include "Engine/World.h"
#include "GameFramework/GameplayMessageSubsystem.h"
#include "Inventory/IMGInventoryItemDefinition.h"
#include "Inventory/IMGInventoryItemInstance.h"
#include "NativeGameplayTags.h"
#include "Net/UnrealNetwork.h"
#include "UObject/StrongObjectPtr.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(IMGInventoryManagerComponent)

class FLifetimeProperty;
struct FReplicationFlags;


UE_DEFINE_GAMEPLAY_TAG_STATIC(TAG_IMG_Inventory_Message_StackChanged, "IMG.Inventory.Message.StackChanged");

//////////////////////////////////////////////////////////////////////
// FIMGInventoryEntry

FString FIMGInventoryEntry::GetDebugString() const
{
	TSubclassOf<UIMGInventoryItemDefinition> ItemDef;
	if (Instance != nullptr)
	{
		ItemDef = Instance->GetItemDef();
	}

	return FString::Printf(TEXT("%s (%d x %s)"), *GetNameSafe(Instance), StackCount, *GetNameSafe(ItemDef));
}

//////////////////////////////////////////////////////////////////////
// FIMGInventoryList

void FIMGInventoryList::PreReplicatedRemove(const TArrayView<int32> RemovedIndices, int32 FinalSize)
{
	for (int32 Index : RemovedIndices)
	{
		const FIMGInventoryEntry Previous = Entries[Index];
		Entries[Index].NotifiedInstance.Reset();
		Entries[Index].LastObservedCount = 0;
		BroadcastChangeMessage(Previous.NotifiedInstance.Get(), Previous.LastObservedCount, 0);
	}
}

void FIMGInventoryList::PostReplicatedAdd(const TArrayView<int32> AddedIndices, int32 FinalSize)
{
	for (int32 Index : AddedIndices)
	{
		NotifyEntryChanged(Index);
	}
}

void FIMGInventoryList::PostReplicatedChange(const TArrayView<int32> ChangedIndices, int32 FinalSize)
{
	for (int32 Index : ChangedIndices)
	{
		NotifyEntryChanged(Index);
	}
}

void FIMGInventoryList::PostReplicatedReceive(const FFastArraySerializer::FPostReplicatedReceiveParameters& Parameters)
{
	// This hook also runs when previously unmapped subobjects resolve.
	for (int32 Index = 0; Index < Entries.Num(); ++Index)
	{
		NotifyEntryChanged(Index);
	}
}

void FIMGInventoryList::NotifyEntryChanged(int32 Index)
{
	if (!Entries.IsValidIndex(Index) || !IsValid(Entries[Index].Instance))
	{
		return;
	}
	FIMGInventoryEntry& Entry = Entries[Index];
	UIMGInventoryItemInstance* Current = Entry.Instance;
	UIMGInventoryItemInstance* Previous = Entry.NotifiedInstance.Get();
	const int32 OldCount = Entry.LastObservedCount;
	const int32 NewCount = Entry.StackCount;
	Entry.NotifiedInstance = Current;
	Entry.LastObservedCount = NewCount;
	if (Previous && Previous != Current)
	{
		BroadcastChangeMessage(Previous, OldCount, 0);
	}
	if (Previous != Current || OldCount != NewCount)
	{
		BroadcastChangeMessage(Current, Previous == Current ? OldCount : 0, NewCount);
	}
}

void FIMGInventoryList::BroadcastChangeMessage(UIMGInventoryItemInstance* Instance, int32 OldCount, int32 NewCount)
{
	if (!IsValid(Instance) || OldCount == NewCount || !UGameplayMessageSubsystem::HasInstance(OwnerComponent))
	{
		return;
	}
	FIMGInventoryChangeMessage Message;
	Message.InventoryOwner = OwnerComponent;
	Message.Instance = Instance;
	Message.NewCount = NewCount;
	Message.Delta = NewCount - OldCount;
	UGameplayMessageSubsystem::Get(OwnerComponent).BroadcastMessage(TAG_IMG_Inventory_Message_StackChanged, Message);
}

UIMGInventoryItemInstance* FIMGInventoryList::AddEntry(TSubclassOf<UIMGInventoryItemDefinition> ItemDef, int32 StackCount)
{
	UIMGInventoryItemInstance* Result = nullptr;

	check(ItemDef != nullptr);
 	check(OwnerComponent);

	AActor* OwningActor = OwnerComponent->GetOwner();
	check(OwningActor->HasAuthority());


	Result = NewObject<UIMGInventoryItemInstance>(OwningActor);
	const TStrongObjectPtr<UIMGInventoryItemInstance> InstanceGuard(Result);
	Result->SetItemDef(ItemDef);
	for (UIMGInventoryItemFragment* Fragment : GetDefault<UIMGInventoryItemDefinition>(ItemDef)->Fragments)
	{
		if (Fragment != nullptr)
		{
			Fragment->OnInstanceCreated(Result);
		}
	}
	FIMGInventoryEntry& NewEntry = Entries.AddDefaulted_GetRef();
	NewEntry.Instance = Result;
	NewEntry.StackCount = StackCount;

	MarkItemDirty(NewEntry);

	return Result;
}

UIMGInventoryItemInstance* FIMGInventoryList::AddEntry(UIMGInventoryItemInstance* Instance)
{
	check(OwnerComponent && OwnerComponent->GetOwner()->HasAuthority());
	// Replicated objects keep their network outer. Copy foreign pickups instead of renaming them.
	UIMGInventoryItemInstance* OwnedInstance = Instance->GetOuter() == OwnerComponent->GetOwner()
		? Instance : DuplicateObject<UIMGInventoryItemInstance>(Instance, OwnerComponent->GetOwner());
	if (!OwnedInstance)
	{
		return nullptr;
	}
	FIMGInventoryEntry& NewEntry = Entries.AddDefaulted_GetRef();
	NewEntry.Instance = OwnedInstance;
	NewEntry.StackCount = 1;
	MarkItemDirty(NewEntry);
	return OwnedInstance;
}

void FIMGInventoryList::RemoveEntry(int32 Index)
{
	Entries.RemoveAt(Index);
	MarkArrayDirty();
}

TArray<UIMGInventoryItemInstance*> FIMGInventoryList::GetAllItems() const
{
	TArray<UIMGInventoryItemInstance*> Results;
	Results.Reserve(Entries.Num());
	for (const FIMGInventoryEntry& Entry : Entries)
	{
		if (Entry.Instance != nullptr) //@TODO: Would prefer to not deal with this here and hide it further?
		{
			Results.Add(Entry.Instance);
		}
	}
	return Results;
}

//////////////////////////////////////////////////////////////////////
// UIMGInventoryManagerComponent

UIMGInventoryManagerComponent::UIMGInventoryManagerComponent(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
	, InventoryList(this)
{
	SetIsReplicatedByDefault(true);
}

void UIMGInventoryManagerComponent::GetLifetimeReplicatedProps(TArray< FLifetimeProperty >& OutLifetimeProps) const
{
	Super::GetLifetimeReplicatedProps(OutLifetimeProps);

	DOREPLIFETIME(ThisClass, InventoryList);
}

bool UIMGInventoryManagerComponent::CanAddItemDefinition(TSubclassOf<UIMGInventoryItemDefinition> ItemDef, int32 StackCount)
{
	return GetOwner() && GetOwner()->HasAuthority() && ItemDef && StackCount > 0;
}

UIMGInventoryItemInstance* UIMGInventoryManagerComponent::AddItemDefinition(TSubclassOf<UIMGInventoryItemDefinition> ItemDef, int32 StackCount)
{
	UIMGInventoryItemInstance* Result = nullptr;
	if (CanAddItemDefinition(ItemDef, StackCount))
	{
		Result = InventoryList.AddEntry(ItemDef, StackCount);
		
		if (IsUsingRegisteredSubObjectList() && IsReadyForReplication() && Result)
		{
			AddReplicatedSubObject(Result);
		}
		InventoryList.NotifyEntryChanged(InventoryList.Entries.IndexOfByPredicate([Result](const FIMGInventoryEntry& Entry) { return Entry.Instance == Result; }));
	}
	return Result;
}

UIMGInventoryItemInstance* UIMGInventoryManagerComponent::AddItemInstance(UIMGInventoryItemInstance* ItemInstance)
{
	if (!GetOwner() || !GetOwner()->HasAuthority() || !IsValid(ItemInstance) || !ItemInstance->GetItemDef())
	{
		return nullptr;
	}
	if (InventoryList.Entries.ContainsByPredicate([ItemInstance](const FIMGInventoryEntry& Entry) { return Entry.Instance == ItemInstance; }))
	{
		return ItemInstance;
	}
	UIMGInventoryItemInstance* Result = InventoryList.AddEntry(ItemInstance);
	if (IsUsingRegisteredSubObjectList() && IsReadyForReplication() && Result)
	{
		AddReplicatedSubObject(Result);
	}
	InventoryList.NotifyEntryChanged(InventoryList.Entries.IndexOfByPredicate([Result](const FIMGInventoryEntry& Entry) { return Entry.Instance == Result; }));
	return Result;
}

void UIMGInventoryManagerComponent::RemoveItemInstance(UIMGInventoryItemInstance* ItemInstance)
{
	if (!GetOwner() || !GetOwner()->HasAuthority() || !ItemInstance)
	{
		return;
	}
	const int32 Index = InventoryList.Entries.IndexOfByPredicate([ItemInstance](const FIMGInventoryEntry& Entry) { return Entry.Instance == ItemInstance; });
	if (Index != INDEX_NONE)
	{
		RemoveItemAt(Index);
	}
}

void UIMGInventoryManagerComponent::RemoveItemAt(int32 Index, bool bNotify)
{
	const FIMGInventoryEntry Previous = InventoryList.Entries[Index];
	UIMGInventoryItemInstance* Instance = Previous.Instance;
	if (Instance && IsUsingRegisteredSubObjectList())
	{
		RemoveReplicatedSubObject(Instance);
	}
	InventoryList.RemoveEntry(Index);
	if (bNotify)
	{
		InventoryList.BroadcastChangeMessage(Instance, Previous.StackCount, 0);
	}
}

TArray<UIMGInventoryItemInstance*> UIMGInventoryManagerComponent::GetAllItems() const
{
	return InventoryList.GetAllItems();
}

UIMGInventoryItemInstance* UIMGInventoryManagerComponent::FindFirstItemStackByDefinition(TSubclassOf<UIMGInventoryItemDefinition> ItemDef) const
{
	for (const FIMGInventoryEntry& Entry : InventoryList.Entries)
	{
		UIMGInventoryItemInstance* Instance = Entry.Instance;

		if (IsValid(Instance))
		{
			if (Instance->GetItemDef() == ItemDef && Entry.StackCount > 0)
			{
				return Instance;
			}
		}
	}

	return nullptr;
}

int32 UIMGInventoryManagerComponent::GetTotalItemCountByDefinition(TSubclassOf<UIMGInventoryItemDefinition> ItemDef) const
{
	int32 TotalCount = 0;
	for (const FIMGInventoryEntry& Entry : InventoryList.Entries)
	{
		UIMGInventoryItemInstance* Instance = Entry.Instance;

		if (IsValid(Instance))
		{
			if (Instance->GetItemDef() == ItemDef && Entry.StackCount > 0)
			{
				TotalCount = static_cast<int32>(FMath::Min<int64>(static_cast<int64>(TotalCount) + Entry.StackCount, MAX_int32));
			}
		}
	}

	return TotalCount;
}

bool UIMGInventoryManagerComponent::ConsumeItemsByDefinition(TSubclassOf<UIMGInventoryItemDefinition> ItemDef, int32 NumToConsume)
{
	AActor* OwningActor = GetOwner();
	if (!OwningActor || !OwningActor->HasAuthority() || !ItemDef || NumToConsume < 0 ||
		GetTotalItemCountByDefinition(ItemDef) < NumToConsume)
	{
		return false;
	}

	TArray<FIMGInventoryChangeMessage> Changes;
	int32 Remaining = NumToConsume;
	for (int32 Index = InventoryList.Entries.Num() - 1; Index >= 0 && Remaining > 0; --Index)
	{
		FIMGInventoryEntry& Entry = InventoryList.Entries[Index];
		if (!IsValid(Entry.Instance) || Entry.Instance->GetItemDef() != ItemDef || Entry.StackCount <= 0)
		{
			continue;
		}
		const int32 Count = FMath::Min(Entry.StackCount, Remaining);
		FIMGInventoryChangeMessage& Change = Changes.AddDefaulted_GetRef();
		Change.InventoryOwner = this;
		Change.Instance = Entry.Instance;
		Change.NewCount = Entry.StackCount - Count;
		Change.Delta = -Count;
		Remaining -= Count;
		if (Count == Entry.StackCount)
		{
			RemoveItemAt(Index, false);
		}
		else
		{
			Entry.StackCount -= Count;
			Entry.LastObservedCount = Entry.StackCount;
			Entry.NotifiedInstance = Entry.Instance;
			InventoryList.MarkItemDirty(Entry);
		}
	}

	for (const FIMGInventoryChangeMessage& Change : Changes)
	{
		InventoryList.BroadcastChangeMessage(Change.Instance, Change.NewCount - Change.Delta, Change.NewCount);
	}
	return Remaining == 0;
}

void UIMGInventoryManagerComponent::ReadyForReplication()
{
	Super::ReadyForReplication();

	// Register existing UIMGInventoryItemInstance
	if (IsUsingRegisteredSubObjectList())
	{
		for (const FIMGInventoryEntry& Entry : InventoryList.Entries)
		{
			UIMGInventoryItemInstance* Instance = Entry.Instance;

			if (IsValid(Instance))
			{
				AddReplicatedSubObject(Instance);
			}
		}
	}
}

bool UIMGInventoryManagerComponent::ReplicateSubobjects(UActorChannel* Channel, class FOutBunch* Bunch, FReplicationFlags* RepFlags)
{
	bool WroteSomething = Super::ReplicateSubobjects(Channel, Bunch, RepFlags);

	for (FIMGInventoryEntry& Entry : InventoryList.Entries)
	{
		UIMGInventoryItemInstance* Instance = Entry.Instance;

		if (Instance && IsValid(Instance))
		{
			WroteSomething |= Channel->ReplicateSubobject(Instance, *Bunch, *RepFlags);
		}
	}

	return WroteSomething;
}

//////////////////////////////////////////////////////////////////////
//

// UCLASS(Abstract)
// class UIMGInventoryFilter : public UObject
// {
// public:
// 	virtual bool PassesFilter(UIMGInventoryItemInstance* Instance) const { return true; }
// };

// UCLASS()
// class UIMGInventoryFilter_HasTag : public UIMGInventoryFilter
// {
// public:
// 	virtual bool PassesFilter(UIMGInventoryItemInstance* Instance) const { return true; }
// };
