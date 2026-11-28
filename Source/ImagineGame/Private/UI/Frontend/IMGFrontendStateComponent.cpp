#include "UI/Frontend/IMGFrontendStateComponent.h"
#include "GameModes/IMGGameState.h"

#include "CommonGameInstance.h"
#include "CommonSessionSubsystem.h"
#include "CommonUserSubsystem.h"
#include "ControlFlowManager.h"
#include "Engine/StreamableManager.h"
#include "GameModes/IMGExperienceManagerComponent.h"
#include "Kismet/GameplayStatics.h"
#include "NativeGameplayTags.h"
#include "PrimaryGameLayout.h"
#include "Widgets/CommonActivatableWidgetContainer.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(IMGFrontendStateComponent)

namespace FrontendTags
{
	UE_DEFINE_GAMEPLAY_TAG_STATIC(TAG_PLATFORM_TRAIT_SINGLEONLINEUSER, "Platform.Trait.SingleOnlineUser");
	UE_DEFINE_GAMEPLAY_TAG_STATIC(TAG_UI_LAYER_MENU, "UI.Layer.Menu");
}

UIMGFrontendStateComponent::UIMGFrontendStateComponent(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
}

void UIMGFrontendStateComponent::BeginPlay()
{
	bEndingPlay = false;
	bShouldShowLoadingScreen = true;
	Super::BeginPlay();

	// Listen for the experience load to complete
	AGameStateBase* GameState = GetGameStateChecked<AGameStateBase>();
	const AIMGGameState* IMGState = Cast<AIMGGameState>(GameState);
	UIMGExperienceManagerComponent* ExperienceComponent = IMGState ? IMGState->GetExperienceManagerComponent() : nullptr;
	check(ExperienceComponent);

	// This delegate is on a component with the same lifetime as this one, so no need to unhook it in 
	ExperienceComponent->CallOrRegister_OnExperienceLoaded_HighPriority(FOnIMGExperienceLoaded::FDelegate::CreateUObject(this, &ThisClass::OnExperienceLoaded));
}

void UIMGFrontendStateComponent::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
	bEndingPlay = true;
	bShouldShowLoadingScreen = false;
	if (UWorld* World = GetWorld())
	{
		if (AIMGGameState* State = World->GetGameState<AIMGGameState>())
		{
			if (UIMGExperienceManagerComponent* Experience = State->GetExperienceManagerComponent())
			{
				Experience->RemoveExperienceLoadDelegates(this);
			}
		}
		if (UGameInstance* GameInstance = World->GetGameInstance())
		{
			if (UCommonUserSubsystem* Users = GameInstance->GetSubsystem<UCommonUserSubsystem>())
			{
				Users->OnUserInitializeComplete.RemoveDynamic(this, &ThisClass::OnUserInitialized);
			}
			if (UCommonSessionSubsystem* Sessions = GameInstance->GetSubsystem<UCommonSessionSubsystem>())
			{
				Sessions->OnJoinSessionCompleteEvent.Remove(OnJoinSessionCompleteEventHandle);
			}
		}
	}
	OnJoinSessionCompleteEventHandle.Reset();
	if (PendingScreenLoad)
	{
		PendingScreenLoad->CancelHandle();
		PendingScreenLoad.Reset();
	}
	InProgressPressStartScreen.Reset();
	if (FrontEndFlow)
	{
		FrontEndFlow->CancelFlow();
		FrontEndFlow.Reset();
	}
	Super::EndPlay(EndPlayReason);
}

bool UIMGFrontendStateComponent::ShouldShowLoadingScreen(FString& OutReason) const
{
	if (bShouldShowLoadingScreen)
	{
		OutReason = TEXT("Frontend Flow Pending...");
		
		if (FrontEndFlow.IsValid())
		{
			const TOptional<FString> StepDebugName = FrontEndFlow->GetCurrentStepDebugName();
			if (StepDebugName.IsSet())
			{
				OutReason = StepDebugName.GetValue();
			}
		}
		
		return true;
	}

	return false;
}

void UIMGFrontendStateComponent::OnExperienceLoaded(const UIMGExperienceDefinition* Experience)
{
	if (bEndingPlay || FrontEndFlow)
	{
		return;
	}
	FControlFlow& Flow = FControlFlowStatics::Create(this, TEXT("FrontendFlow"))
		.QueueStep(TEXT("Wait For User Initialization"), this, &ThisClass::FlowStep_WaitForUserInitialization)
		.QueueStep(TEXT("Try Show Press Start Screen"), this, &ThisClass::FlowStep_TryShowPressStartScreen)
		.QueueStep(TEXT("Try Join Requested Session"), this, &ThisClass::FlowStep_TryJoinRequestedSession)
		.QueueStep(TEXT("Try Show Main Screen"), this, &ThisClass::FlowStep_TryShowMainScreen);

	FrontEndFlow = Flow.AsShared();
	Flow.ExecuteFlow();
}

void UIMGFrontendStateComponent::FlowStep_WaitForUserInitialization(FControlFlowNodeRef SubFlow)
{
	// If this was a hard disconnect, explicitly destroy all user and session state
	// TODO: Refactor the engine disconnect flow so it is more explicit about why it happened
	bool bWasHardDisconnect = false;
	AGameModeBase* GameMode = GetWorld()->GetAuthGameMode<AGameModeBase>();
	UGameInstance* GameInstance = UGameplayStatics::GetGameInstance(this);

	if (ensure(GameMode) && UGameplayStatics::HasOption(GameMode->OptionsString, TEXT("closed")))
	{
		bWasHardDisconnect = true;
	}

	// Only reset users on hard disconnect
	UCommonUserSubsystem* UserSubsystem = GameInstance->GetSubsystem<UCommonUserSubsystem>();
	if (ensure(UserSubsystem) && bWasHardDisconnect)
	{
		UserSubsystem->ResetUserState();
	}

	// Always reset sessions
	UCommonSessionSubsystem* SessionSubsystem = GameInstance->GetSubsystem<UCommonSessionSubsystem>();
	if (ensure(SessionSubsystem))
	{
		SessionSubsystem->CleanUpSessions();
	}

	SubFlow->ContinueFlow();
}

void UIMGFrontendStateComponent::FlowStep_TryShowPressStartScreen(FControlFlowNodeRef SubFlow)
{
	const UGameInstance* GameInstance = UGameplayStatics::GetGameInstance(this);
	UCommonUserSubsystem* UserSubsystem = GameInstance ? GameInstance->GetSubsystem<UCommonUserSubsystem>() : nullptr;
	if (!UserSubsystem)
	{
		SubFlow->ContinueFlow();
		return;
	}

	// Check to see if the first player is already logged in, if they are, we can skip the press start screen.
	if (const UCommonUserInfo* FirstUser = UserSubsystem->GetUserInfoForLocalPlayerIndex(0))
	{
		if (FirstUser->InitializationState == ECommonUserInitializationState::LoggedInLocalOnly ||
			FirstUser->InitializationState == ECommonUserInitializationState::LoggedInOnline)
		{
			SubFlow->ContinueFlow();
			return;
		}
	}

	// Check to see if the platform actually requires a 'Press Start' screen.  This is only
	// required on platforms where there can be multiple online users where depending on what player's
	// controller presses 'Start' establishes the player to actually login to the game with.
	if (!UserSubsystem->ShouldWaitForStartInput())
	{
		// Start the auto login process, this should finish quickly and will use the default input device id
		InProgressPressStartScreen = SubFlow;
		UserSubsystem->OnUserInitializeComplete.AddDynamic(this, &UIMGFrontendStateComponent::OnUserInitialized);
		if (!UserSubsystem->TryToInitializeForLocalPlay(0, FInputDeviceId(), false))
		{
			UserSubsystem->OnUserInitializeComplete.RemoveDynamic(this, &ThisClass::OnUserInitialized);
			InProgressPressStartScreen.Reset();
			SubFlow->ContinueFlow();
		}

		return;
	}

	// Add the Press Start screen, move to the next flow when it deactivates.
	if (UPrimaryGameLayout* RootLayout = UPrimaryGameLayout::GetPrimaryGameLayoutForPrimaryPlayer(this))
	{
		constexpr bool bSuspendInputUntilComplete = true;
		TWeakObjectPtr<UIMGFrontendStateComponent> WeakThis = this;
		PendingScreenLoad = RootLayout->PushWidgetToLayerStackAsync<UCommonActivatableWidget>(FrontendTags::TAG_UI_LAYER_MENU, bSuspendInputUntilComplete, PressStartScreenClass,
			[this, WeakThis, SubFlow](EAsyncWidgetLayerState State, UCommonActivatableWidget* Screen) 
			{
				if (WeakThis.IsValid() && !bEndingPlay)
				{
					switch (State)
					{
					case EAsyncWidgetLayerState::AfterPush:
						bShouldShowLoadingScreen = false;
						Screen->OnDeactivated().AddWeakLambda(this, [this, SubFlow]() {
							if (!bEndingPlay) { SubFlow->ContinueFlow(); }
						});
						break;
					case EAsyncWidgetLayerState::Canceled:
						bShouldShowLoadingScreen = false;
						SubFlow->ContinueFlow();
						return;
					}
				}
			}
		);
	}
	else
	{
		bShouldShowLoadingScreen = false;
		SubFlow->ContinueFlow();
	}
}

void UIMGFrontendStateComponent::OnUserInitialized(const UCommonUserInfo* UserInfo, bool bSuccess, FText Error, ECommonUserPrivilege RequestedPrivilege, ECommonUserOnlineContext OnlineContext)
{
	if (bEndingPlay)
	{
		return;
	}
	FControlFlowNodePtr FlowToContinue = InProgressPressStartScreen;
	UGameInstance* GameInstance = UGameplayStatics::GetGameInstance(this);
	UCommonUserSubsystem* UserSubsystem = GameInstance->GetSubsystem<UCommonUserSubsystem>();

	if (ensure(FlowToContinue.IsValid() && UserSubsystem))
	{
		UserSubsystem->OnUserInitializeComplete.RemoveDynamic(this, &UIMGFrontendStateComponent::OnUserInitialized);
		InProgressPressStartScreen.Reset();

		if (bSuccess)
		{
			// On success continue flow normally
			FlowToContinue->ContinueFlow();
		}
		else
		{
			// TODO: Just continue for now, could go to some sort of error screen
			FlowToContinue->ContinueFlow();
		}
	}
}

void UIMGFrontendStateComponent::FlowStep_TryJoinRequestedSession(FControlFlowNodeRef SubFlow)
{
	UCommonGameInstance* GameInstance = Cast<UCommonGameInstance>(UGameplayStatics::GetGameInstance(this));
	if (GameInstance && GameInstance->GetRequestedSession() != nullptr && GameInstance->CanJoinRequestedSession())
	{
		UCommonSessionSubsystem* SessionSubsystem = GameInstance->GetSubsystem<UCommonSessionSubsystem>();
		if (ensure(SessionSubsystem))
		{
			// Bind to session join completion to continue or cancel the flow
			// TODO:  Need to ensure that after session join completes, the server travel completes.
			OnJoinSessionCompleteEventHandle = SessionSubsystem->OnJoinSessionCompleteEvent.AddWeakLambda(this, [this, SubFlow, SessionSubsystem](const FOnlineResultInformation& Result)
			{
				// Unbind delegate. SessionSubsystem is the object triggering this event, so it must still be valid.
				SessionSubsystem->OnJoinSessionCompleteEvent.Remove(OnJoinSessionCompleteEventHandle);
				OnJoinSessionCompleteEventHandle.Reset();

				if (Result.bWasSuccessful)
				{
					// No longer transitioning to the main menu
					SubFlow->CancelFlow();
				}
				else
				{
					// Proceed to the main menu
					SubFlow->ContinueFlow();
					return;
				}
			});
			GameInstance->JoinRequestedSession();
			return;
		}
	}
	// Skip this step if we didn't start requesting a session join
	SubFlow->ContinueFlow();
}

void UIMGFrontendStateComponent::FlowStep_TryShowMainScreen(FControlFlowNodeRef SubFlow)
{
	if (UPrimaryGameLayout* RootLayout = UPrimaryGameLayout::GetPrimaryGameLayoutForPrimaryPlayer(this))
	{
		constexpr bool bSuspendInputUntilComplete = true;
		TWeakObjectPtr<UIMGFrontendStateComponent> WeakThis = this;
		PendingScreenLoad = RootLayout->PushWidgetToLayerStackAsync<UCommonActivatableWidget>(FrontendTags::TAG_UI_LAYER_MENU, bSuspendInputUntilComplete, MainScreenClass,
		    [this, WeakThis, SubFlow](EAsyncWidgetLayerState State, UCommonActivatableWidget* Screen)
		    {
			    if (WeakThis.IsValid() && !bEndingPlay)
			    {
				    switch (State)
				    {
				    case EAsyncWidgetLayerState::AfterPush:
					    bShouldShowLoadingScreen = false;
					    SubFlow->ContinueFlow();
					    return;
				    case EAsyncWidgetLayerState::Canceled:
					    bShouldShowLoadingScreen = false;
					    SubFlow->ContinueFlow();
					    return;
				    }
			    }
		    }
		);
	}
	else
	{
		bShouldShowLoadingScreen = false;
		SubFlow->ContinueFlow();
	}
}

