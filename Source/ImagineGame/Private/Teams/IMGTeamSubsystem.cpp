

#include "Teams/IMGTeamSubsystem.h"

#include "Teams/IMGTeamCheats.h"

#include "AbilitySystemGlobals.h"
#include "GameFramework/Controller.h"
#include "GameFramework/Pawn.h"
#include "IMGLogChannels.h"
#include "Teams/IMGTeamAgentInterface.h"
#include "Teams/IMGTeamPrivateInfo.h"
#include "Teams/IMGTeamPublicInfo.h"
#include "Player/IMGPlayerState.h"
#include "Teams/IMGTeamInfoBase.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(IMGTeamSubsystem)


class FSubsystemCollectionBase;

void FIMGTeamTrackingInfo::SetTeamInfo(AIMGTeamInfoBase* Info)
{
	if (AIMGTeamPublicInfo* NewPublicInfo = Cast<AIMGTeamPublicInfo>(Info))
	{
		ensure((PublicInfo == nullptr) || (PublicInfo == NewPublicInfo));
		PublicInfo = NewPublicInfo;

		DisplayAsset = NewPublicInfo->GetTeamDisplayAsset();

	}
	else if (AIMGTeamPrivateInfo* NewPrivateInfo = Cast<AIMGTeamPrivateInfo>(Info))
	{
		ensure((PrivateInfo == nullptr) || (PrivateInfo == NewPrivateInfo));
		PrivateInfo = NewPrivateInfo;
	}
	else
	{
		checkf(false, TEXT("Expected a public or private team info but got %s"), *GetPathNameSafe(Info))
	}
}

void FIMGTeamTrackingInfo::RemoveTeamInfo(AIMGTeamInfoBase* Info)
{
	if (PublicInfo == Info)
	{
		PublicInfo = nullptr;
		DisplayAsset = nullptr;
	}
	else if (PrivateInfo == Info)
	{
		PrivateInfo = nullptr;
	}
	else
	{
		ensureMsgf(false, TEXT("Expected a previously registered team info but got %s"), *GetPathNameSafe(Info));
	}
}

UIMGTeamSubsystem::UIMGTeamSubsystem()
{
}

void UIMGTeamSubsystem::Initialize(FSubsystemCollectionBase& Collection)
{
	Super::Initialize(Collection);

	auto AddTeamCheats = [this](UCheatManager* CheatManager)
	{
		if (CheatManager && CheatManager->GetWorld() == GetWorld() && !CheatManager->FindCheatManagerExtension<UIMGTeamCheats>())
		{
			CheatManager->AddCheatManagerExtension(NewObject<UIMGTeamCheats>(CheatManager));
		}
	};

	CheatManagerRegistrationHandle = UCheatManager::RegisterForOnCheatManagerCreated(FOnCheatManagerCreated::FDelegate::CreateLambda(AddTeamCheats));
}

void UIMGTeamSubsystem::Deinitialize()
{
	UCheatManager::UnregisterFromOnCheatManagerCreated(CheatManagerRegistrationHandle);

	Super::Deinitialize();
}

bool UIMGTeamSubsystem::RegisterTeamInfo(AIMGTeamInfoBase* TeamInfo)
{
	if (!ensure(TeamInfo))
	{
		return false;
	}

	const int32 TeamId = TeamInfo->GetTeamId();
	if (ensure(TeamId != INDEX_NONE))
	{
		FIMGTeamTrackingInfo& Entry = TeamMap.FindOrAdd(TeamId);
		const UIMGTeamDisplayAsset* Previous = Entry.DisplayAsset;
		Entry.SetTeamInfo(TeamInfo);
		const UIMGTeamDisplayAsset* Current = Entry.DisplayAsset;
		if (Previous != Current)
		{
			const FOnIMGTeamDisplayAssetChangedDelegate Changed = GetTeamDisplayAssetChangedDelegate(TeamId);
			Changed.Broadcast(Current);
		}

		return true;
	}

	return false;
}

bool UIMGTeamSubsystem::UnregisterTeamInfo(AIMGTeamInfoBase* TeamInfo)
{
	if (!ensure(TeamInfo))
	{
		return false;
	}

	const int32 TeamId = TeamInfo->GetTeamId();
	if (ensure(TeamId != INDEX_NONE))
	{
		FIMGTeamTrackingInfo* Entry = TeamMap.Find(TeamId);

		// If it couldn't find the entry, this is probably a leftover actor from a previous world, ignore it
		if (Entry)
		{
			const UIMGTeamDisplayAsset* Previous = Entry->DisplayAsset;
			Entry->RemoveTeamInfo(TeamInfo);
			const UIMGTeamDisplayAsset* Current = Entry->DisplayAsset;
			if (!Entry->PublicInfo && !Entry->PrivateInfo)
			{
				TeamMap.Remove(TeamId);
			}
			if (Previous != Current)
			{
				const FOnIMGTeamDisplayAssetChangedDelegate Changed = GetTeamDisplayAssetChangedDelegate(TeamId);
				Changed.Broadcast(Current);
			}

			return true;
		}
	}

	return false;
}

bool UIMGTeamSubsystem::ChangeTeamForActor(AActor* ActorToChange, int32 NewTeamIndex)
{
	const FGenericTeamId NewTeamID = IntegerToGenericTeamId(NewTeamIndex);
	if (AIMGPlayerState* IMGPS = const_cast<AIMGPlayerState*>(FindPlayerStateFromActor(ActorToChange)))
	{
		IMGPS->SetGenericTeamId(NewTeamID);
		return true;
	}
	else if (IIMGTeamAgentInterface* TeamActor = Cast<IIMGTeamAgentInterface>(ActorToChange))
	{
		TeamActor->SetGenericTeamId(NewTeamID);
		return true;
	}
	else
	{
		return false;
	}
}

int32 UIMGTeamSubsystem::FindTeamFromObject(const UObject* TestObject) const
{
	// See if it's directly a team agent
	if (const IIMGTeamAgentInterface* ObjectWithTeamInterface = Cast<IIMGTeamAgentInterface>(TestObject))
	{
		return GenericTeamIdToInteger(ObjectWithTeamInterface->GetGenericTeamId());
	}

	if (const AActor* TestActor = Cast<const AActor>(TestObject))
	{
		// See if the instigator is a team actor
		if (const IIMGTeamAgentInterface* InstigatorWithTeamInterface = Cast<IIMGTeamAgentInterface>(TestActor->GetInstigator()))
		{
			return GenericTeamIdToInteger(InstigatorWithTeamInterface->GetGenericTeamId());
		}

		// TeamInfo actors don't actually have the team interface, so they need a special case
		if (const AIMGTeamInfoBase* TeamInfo = Cast<AIMGTeamInfoBase>(TestActor))
		{
			return TeamInfo->GetTeamId();
		}

		// Fall back to finding the associated player state
		if (const AIMGPlayerState* IMGPS = FindPlayerStateFromActor(TestActor))
		{
			return IMGPS->GetTeamId();
		}
	}

	return INDEX_NONE;
}

const AIMGPlayerState* UIMGTeamSubsystem::FindPlayerStateFromActor(const AActor* PossibleTeamActor) const
{
	if (PossibleTeamActor != nullptr)
	{
		if (const APawn* Pawn = Cast<const APawn>(PossibleTeamActor))
		{
			//@TODO: Consider an interface instead or have team actors register with the subsystem and have it maintain a map? (or LWC style)
			if (AIMGPlayerState* IMGPS = Pawn->GetPlayerState<AIMGPlayerState>())
			{
				return IMGPS;
			}
		}
		else if (const AController* PC = Cast<const AController>(PossibleTeamActor))
		{
			if (AIMGPlayerState* IMGPS = Cast<AIMGPlayerState>(PC->PlayerState))
			{
				return IMGPS;
			}
		}
		else if (const AIMGPlayerState* IMGPS = Cast<const AIMGPlayerState>(PossibleTeamActor))
		{
			return IMGPS;
		}

		// Try the instigator
// 		if (AActor* Instigator = PossibleTeamActor->GetInstigator())
// 		{
// 			if (ensure(Instigator != PossibleTeamActor))
// 			{
// 				return FindPlayerStateFromActor(Instigator);
// 			}
// 		}
	}

	return nullptr;
}

EIMGTeamComparison UIMGTeamSubsystem::CompareTeams(const UObject* A, const UObject* B, int32& TeamIdA, int32& TeamIdB) const
{
	TeamIdA = FindTeamFromObject(A);
	TeamIdB = FindTeamFromObject(B);

	if ((TeamIdA == INDEX_NONE) || (TeamIdB == INDEX_NONE))
	{
		return EIMGTeamComparison::InvalidArgument;
	}
	else
	{
		return (TeamIdA == TeamIdB) ? EIMGTeamComparison::OnSameTeam : EIMGTeamComparison::DifferentTeams;
	}
}

EIMGTeamComparison UIMGTeamSubsystem::CompareTeams(const UObject* A, const UObject* B) const
{
	int32 TeamIdA;
	int32 TeamIdB;
	return CompareTeams(A, B, /*out*/ TeamIdA, /*out*/ TeamIdB);
}

void UIMGTeamSubsystem::FindTeamFromActor(const UObject* TestObject, bool& bIsPartOfTeam, int32& TeamId) const
{
	TeamId = FindTeamFromObject(TestObject);
	bIsPartOfTeam = TeamId != INDEX_NONE;
}

void UIMGTeamSubsystem::AddTeamTagStack(int32 TeamId, FGameplayTag Tag, int32 StackCount)
{
	auto FailureHandler = [&](const FString& ErrorMessage)
	{
		UE_LOG(LogIMGTeams, Error, TEXT("AddTeamTagStack(TeamId: %d, Tag: %s, StackCount: %d) %s"), TeamId, *Tag.ToString(), StackCount, *ErrorMessage);
	};

	if (FIMGTeamTrackingInfo* Entry = TeamMap.Find(TeamId))
	{
		if (Entry->PublicInfo)
		{
			if (Entry->PublicInfo->HasAuthority())
			{
				Entry->PublicInfo->TeamTags.AddStack(Tag, StackCount);
			}
			else
			{
				FailureHandler(TEXT("failed because it was called on a client"));
			}
		}
		else
		{
			FailureHandler(TEXT("failed because there is no team info spawned yet (called too early, before the experience was ready)"));
		}
	}
	else
	{
		FailureHandler(TEXT("failed because it was passed an unknown team id"));
	}
}

void UIMGTeamSubsystem::RemoveTeamTagStack(int32 TeamId, FGameplayTag Tag, int32 StackCount)
{
	auto FailureHandler = [&](const FString& ErrorMessage)
	{
		UE_LOG(LogIMGTeams, Error, TEXT("RemoveTeamTagStack(TeamId: %d, Tag: %s, StackCount: %d) %s"), TeamId, *Tag.ToString(), StackCount, *ErrorMessage);
	};

	if (FIMGTeamTrackingInfo* Entry = TeamMap.Find(TeamId))
	{
		if (Entry->PublicInfo)
		{
			if (Entry->PublicInfo->HasAuthority())
			{
				Entry->PublicInfo->TeamTags.RemoveStack(Tag, StackCount);
			}
			else
			{
				FailureHandler(TEXT("failed because it was called on a client"));
			}
		}
		else
		{
			FailureHandler(TEXT("failed because there is no team info spawned yet (called too early, before the experience was ready)"));
		}
	}
	else
	{
		FailureHandler(TEXT("failed because it was passed an unknown team id"));
	}
}

int32 UIMGTeamSubsystem::GetTeamTagStackCount(int32 TeamId, FGameplayTag Tag) const
{
	if (const FIMGTeamTrackingInfo* Entry = TeamMap.Find(TeamId))
	{
		const int32 PublicStackCount = (Entry->PublicInfo != nullptr) ? Entry->PublicInfo->TeamTags.GetStackCount(Tag) : 0;
		const int32 PrivateStackCount = (Entry->PrivateInfo != nullptr) ? Entry->PrivateInfo->TeamTags.GetStackCount(Tag) : 0;
		return PublicStackCount + PrivateStackCount;
	}
	else
	{
		UE_LOG(LogIMGTeams, Verbose, TEXT("GetTeamTagStackCount(TeamId: %d, Tag: %s) failed because it was passed an unknown team id"), TeamId, *Tag.ToString());
		return 0;
	}
}

bool UIMGTeamSubsystem::TeamHasTag(int32 TeamId, FGameplayTag Tag) const
{
	return GetTeamTagStackCount(TeamId, Tag) > 0;
}

bool UIMGTeamSubsystem::DoesTeamExist(int32 TeamId) const
{
	return TeamMap.Contains(TeamId);
}

TArray<int32> UIMGTeamSubsystem::GetTeamIDs() const
{
	TArray<int32> Result;
	TeamMap.GenerateKeyArray(Result);
	Result.Sort();
	return Result;
}

bool UIMGTeamSubsystem::CanCauseDamage(const UObject* Instigator, const UObject* Target, bool bAllowDamageToSelf) const
{
	if (!IsValid(Instigator) || !IsValid(Target))
	{
		return false;
	}
	if (bAllowDamageToSelf)
	{
		const APlayerState* InstigatorPlayerState = FindPlayerStateFromActor(Cast<AActor>(Instigator));
		if ((Instigator == Target) || (InstigatorPlayerState && InstigatorPlayerState == FindPlayerStateFromActor(Cast<AActor>(Target))))
		{
			return true;
		}
	}

	int32 InstigatorTeamId;
	int32 TargetTeamId;
	const EIMGTeamComparison Relationship = CompareTeams(Instigator, Target, /*out*/ InstigatorTeamId, /*out*/ TargetTeamId);
	if (Relationship == EIMGTeamComparison::DifferentTeams)
	{
		return true;
	}
	else if ((Relationship == EIMGTeamComparison::InvalidArgument) && (InstigatorTeamId != INDEX_NONE))
	{
		// Allow damaging non-team actors for now, as long as they have an ability system component
		//@TODO: This is temporary until the target practice dummy has a team assignment
		return UAbilitySystemGlobals::GetAbilitySystemComponentFromActor(Cast<const AActor>(Target)) != nullptr;
	}

	return false;
}

UIMGTeamDisplayAsset* UIMGTeamSubsystem::GetTeamDisplayAsset(int32 TeamId, int32 ViewerTeamId)
{
	// Currently ignoring ViewerTeamId

	if (FIMGTeamTrackingInfo* Entry = TeamMap.Find(TeamId))
	{
		return Entry->DisplayAsset;
	}

	return nullptr;
}

UIMGTeamDisplayAsset* UIMGTeamSubsystem::GetEffectiveTeamDisplayAsset(int32 TeamId, UObject* ViewerTeamAgent)
{
	return GetTeamDisplayAsset(TeamId, FindTeamFromObject(ViewerTeamAgent));
}

void UIMGTeamSubsystem::NotifyTeamDisplayAssetModified(UIMGTeamDisplayAsset* /*ModifiedAsset*/)
{
	// Broadcasting to all observers when a display asset is edited right now, instead of only the edited one
	const auto Teams = TeamMap;
	for (const auto& KVP : Teams)
	{
		const FOnIMGTeamDisplayAssetChangedDelegate Changed = GetTeamDisplayAssetChangedDelegate(KVP.Key);
		Changed.Broadcast(KVP.Value.DisplayAsset);
	}
}

FOnIMGTeamDisplayAssetChangedDelegate& UIMGTeamSubsystem::GetTeamDisplayAssetChangedDelegate(int32 TeamId)
{
	return TeamDisplayAssetChangedDelegates.FindOrAdd(TeamId);
}
