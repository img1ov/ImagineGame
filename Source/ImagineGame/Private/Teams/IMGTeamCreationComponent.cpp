

#include "Teams/IMGTeamCreationComponent.h"
#include "GameModes/IMGGameState.h"
#include "GameModes/IMGExperienceManagerComponent.h"
#include "Teams/IMGTeamPublicInfo.h"
#include "Teams/IMGTeamPrivateInfo.h"
#include "Player/IMGPlayerState.h"
#include "Engine/World.h"
#include "GameModes/IMGGameMode.h"

#if WITH_EDITOR
#include "Misc/DataValidation.h"
#endif

#include UE_INLINE_GENERATED_CPP_BY_NAME(IMGTeamCreationComponent)

UIMGTeamCreationComponent::UIMGTeamCreationComponent(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	PublicTeamInfoClass = AIMGTeamPublicInfo::StaticClass();
	PrivateTeamInfoClass = AIMGTeamPrivateInfo::StaticClass();
}

#if WITH_EDITOR
EDataValidationResult UIMGTeamCreationComponent::IsDataValid(FDataValidationContext& Context) const
{
	EDataValidationResult Result = Super::IsDataValid(Context);

	//@TODO: TEAMS: Validate that all display assets have the same properties set!

	return Result;
}
#endif

void UIMGTeamCreationComponent::BeginPlay()
{
	bEndingPlay = false;
	Super::BeginPlay();

	// Listen for the experience load to complete
	AGameStateBase* GameState = GetGameStateChecked<AGameStateBase>();
	const AIMGGameState* IMGState = Cast<AIMGGameState>(GameState);
	UIMGExperienceManagerComponent* ExperienceComponent = IMGState ? IMGState->GetExperienceManagerComponent() : nullptr;
	check(ExperienceComponent);
	ExperienceComponent->CallOrRegister_OnExperienceLoaded_HighPriority(FOnIMGExperienceLoaded::FDelegate::CreateUObject(this, &ThisClass::OnExperienceLoaded));
}

void UIMGTeamCreationComponent::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
	bEndingPlay = true;
	if (AIMGGameState* State = GetGameState<AIMGGameState>())
	{
		if (UIMGExperienceManagerComponent* Experience = State->GetExperienceManagerComponent())
		{
			Experience->RemoveExperienceLoadDelegates(this);
		}
	}
#if WITH_SERVER_CODE
	if (AIMGGameMode* GameMode = BoundGameMode.Get())
	{
		GameMode->OnGameModePlayerInitialized.RemoveAll(this);
	}
#endif
	BoundGameMode.Reset();
	Super::EndPlay(EndPlayReason);
}

void UIMGTeamCreationComponent::OnExperienceLoaded(const UIMGExperienceDefinition* Experience)
{
#if WITH_SERVER_CODE
	if (HasAuthority() && !bEndingPlay)
	{
		ServerCreateTeams();
		ServerAssignPlayersToTeams();
	}
#endif
}

#if WITH_SERVER_CODE

void UIMGTeamCreationComponent::ServerCreateTeams()
{
	for (const auto& KVP : TeamsToCreate)
	{
		const int32 TeamId = KVP.Key;
		ServerCreateTeam(TeamId, KVP.Value);
	}
}

void UIMGTeamCreationComponent::ServerAssignPlayersToTeams()
{
	// Assign players that already exist to teams
	AGameStateBase* GameState = GetGameStateChecked<AGameStateBase>();
	for (APlayerState* PS : GameState->PlayerArray)
	{
		if (AIMGPlayerState* IMGPS = Cast<AIMGPlayerState>(PS))
		{
			ServerChooseTeamForPlayer(IMGPS);
		}
	}

	// Listen for new players logging in
	AIMGGameMode* GameMode = Cast<AIMGGameMode>(GameState->AuthorityGameMode);
	if (!GameMode)
	{
		return;
	}
	BoundGameMode = GameMode;

	GameMode->OnGameModePlayerInitialized.RemoveAll(this);
	GameMode->OnGameModePlayerInitialized.AddUObject(this, &ThisClass::OnPlayerInitialized);
}

void UIMGTeamCreationComponent::ServerChooseTeamForPlayer(AIMGPlayerState* PS)
{
	if (PS->IsOnlyASpectator())
	{
		PS->SetGenericTeamId(FGenericTeamId::NoTeam);
	}
	else
	{
		const FGenericTeamId TeamID = IntegerToGenericTeamId(GetLeastPopulatedTeamID());
		PS->SetGenericTeamId(TeamID);
	}
}

void UIMGTeamCreationComponent::OnPlayerInitialized(AGameModeBase* GameMode, AController* NewPlayer)
{
	if (bEndingPlay || !IsValid(NewPlayer) || !IsValid(NewPlayer->PlayerState))
	{
		return;
	}
	if (AIMGPlayerState* IMGPS = Cast<AIMGPlayerState>(NewPlayer->PlayerState))
	{
		ServerChooseTeamForPlayer(IMGPS);
	}
}

void UIMGTeamCreationComponent::ServerCreateTeam(int32 TeamId, UIMGTeamDisplayAsset* DisplayAsset)
{
	check(HasAuthority());

	//@TODO: ensure the team doesn't already exist

	UWorld* World = GetWorld();
	check(World);

	FActorSpawnParameters SpawnInfo;
	SpawnInfo.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;

	AIMGTeamPublicInfo* NewTeamPublicInfo = World->SpawnActor<AIMGTeamPublicInfo>(PublicTeamInfoClass, SpawnInfo);
	if (!NewTeamPublicInfo)
	{
		return;
	}
	NewTeamPublicInfo->SetTeamId(TeamId);
	NewTeamPublicInfo->SetTeamDisplayAsset(DisplayAsset);

	AIMGTeamPrivateInfo* NewTeamPrivateInfo = World->SpawnActor<AIMGTeamPrivateInfo>(PrivateTeamInfoClass, SpawnInfo);
	if (!NewTeamPrivateInfo)
	{
		NewTeamPublicInfo->Destroy();
		return;
	}
	NewTeamPrivateInfo->SetTeamId(TeamId);
}

int32 UIMGTeamCreationComponent::GetLeastPopulatedTeamID() const
{
	const int32 NumTeams = TeamsToCreate.Num();
	if (NumTeams > 0)
	{
		TMap<int32, uint32> TeamMemberCounts;
		TeamMemberCounts.Reserve(NumTeams);

		for (const auto& KVP : TeamsToCreate)
		{
			const int32 TeamId = KVP.Key;
			TeamMemberCounts.Add(TeamId, 0);
		}

		AGameStateBase* GameState = GetGameStateChecked<AGameStateBase>();
		for (APlayerState* PS : GameState->PlayerArray)
		{
			if (AIMGPlayerState* IMGPS = Cast<AIMGPlayerState>(PS))
			{
				const int32 PlayerTeamID = IMGPS->GetTeamId();

				if ((PlayerTeamID != INDEX_NONE) && !IMGPS->IsInactive())	// do not count unassigned or disconnected players
				{
					if (uint32* Count = TeamMemberCounts.Find(PlayerTeamID))
					{
					++*Count;
					}
				}
			}
		}

		// sort by lowest team population, then by team ID
		int32 BestTeamId = INDEX_NONE;
		uint32 BestPlayerCount = TNumericLimits<uint32>::Max();
		for (const auto& KVP : TeamMemberCounts)
		{
			const int32 TestTeamId = KVP.Key;
			const uint32 TestTeamPlayerCount = KVP.Value;

			if (TestTeamPlayerCount < BestPlayerCount)
			{
				BestTeamId = TestTeamId;
				BestPlayerCount = TestTeamPlayerCount;
			}
			else if (TestTeamPlayerCount == BestPlayerCount)
			{
				if ((TestTeamId < BestTeamId) || (BestTeamId == INDEX_NONE))
				{
					BestTeamId = TestTeamId;
					BestPlayerCount = TestTeamPlayerCount;
				}
			}
		}

		return BestTeamId;
	}

	return INDEX_NONE;
}
#endif	// WITH_SERVER_CODE

