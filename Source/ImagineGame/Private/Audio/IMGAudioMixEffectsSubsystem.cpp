

#include "Audio/IMGAudioMixEffectsSubsystem.h"

#include "AudioMixerBlueprintLibrary.h"
#include "AudioModulationStatics.h"
#include "Engine/GameInstance.h"
#include "Engine/World.h"
#include "LoadingScreenManager.h"
#include "Audio/IMGAudioSettings.h"
#include "Settings/IMGSettingsLocal.h"
#include "Sound/SoundEffectSubmix.h"
#include "SoundControlBus.h"
#include "SoundControlBusMix.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(IMGAudioMixEffectsSubsystem)

class FSubsystemCollectionBase;

void UIMGAudioMixEffectsSubsystem::Initialize(FSubsystemCollectionBase& Collection)
{
	Super::Initialize(Collection);
}

void UIMGAudioMixEffectsSubsystem::Deinitialize()
{
	if (ULoadingScreenManager* LoadingScreenManager = UGameInstance::GetSubsystem<ULoadingScreenManager>(GetWorld() ? GetWorld()->GetGameInstance() : nullptr))
	{
		LoadingScreenManager->OnLoadingScreenVisibilityChangedDelegate().RemoveAll(this);
		ApplyOrRemoveLoadingScreenMix(false);
	}

	Super::Deinitialize();
}

bool UIMGAudioMixEffectsSubsystem::ShouldCreateSubsystem(UObject* Outer) const
{
	bool bShouldCreateSubsystem = Super::ShouldCreateSubsystem(Outer);

	if (Outer)
	{
		if (UWorld* World = Outer->GetWorld())
		{
			bShouldCreateSubsystem = DoesSupportWorldType(World->WorldType) && World->GetNetMode() != NM_DedicatedServer && bShouldCreateSubsystem;
		}
	}

	return bShouldCreateSubsystem;
}

void UIMGAudioMixEffectsSubsystem::PostInitialize()
{
	Super::PostInitialize();

	if (const UIMGAudioSettings* IMGAudioSettings = GetDefault<UIMGAudioSettings>())
	{
		auto LoadAsset = []<typename AssetType>(const FSoftObjectPath& Path, TObjectPtr<AssetType>& Destination)
		{
			Destination = Cast<AssetType>(Path.TryLoad());
		};
		LoadAsset(IMGAudioSettings->DefaultControlBusMix, DefaultBaseMix);
		LoadAsset(IMGAudioSettings->LoadingScreenControlBusMix, LoadingScreenMix);
		LoadAsset(IMGAudioSettings->UserSettingsControlBusMix, UserMix);
		LoadAsset(IMGAudioSettings->OverallVolumeControlBus, OverallControlBus);
		LoadAsset(IMGAudioSettings->MusicVolumeControlBus, MusicControlBus);
		LoadAsset(IMGAudioSettings->SoundFXVolumeControlBus, SoundFXControlBus);
		LoadAsset(IMGAudioSettings->DialogueVolumeControlBus, DialogueControlBus);
		LoadAsset(IMGAudioSettings->VoiceChatVolumeControlBus, VoiceChatControlBus);

		auto LoadChains = [](const TArray<FIMGSubmixEffectChainMap>& Sources, TArray<FIMGAudioSubmixEffectsChain>& Destination)
		{
			Destination.Reset(Sources.Num());
			for (const FIMGSubmixEffectChainMap& Source : Sources)
			{
				USoundSubmix* Submix = Source.Submix.LoadSynchronous();
				if (!Submix)
				{
					continue;
				}
				FIMGAudioSubmixEffectsChain& Chain = Destination.AddDefaulted_GetRef();
				Chain.Submix = Submix;
				for (const TSoftObjectPtr<USoundEffectSubmixPreset>& SoftEffect : Source.SubmixEffectChain)
				{
					if (USoundEffectSubmixPreset* Effect = SoftEffect.LoadSynchronous())
					{
						Chain.SubmixEffectChain.Add(Effect);
					}
				}
			}
		};
		LoadChains(IMGAudioSettings->HDRAudioSubmixEffectChain, HDRSubmixEffectChain);
		LoadChains(IMGAudioSettings->LDRAudioSubmixEffectChain, LDRSubmixEffectChain);
	}
}

void UIMGAudioMixEffectsSubsystem::OnWorldBeginPlay(UWorld& InWorld)
{
	Super::OnWorldBeginPlay(InWorld);

	if (const UWorld* World = InWorld.GetWorld())
	{
		// Activate the default base mix
		if (DefaultBaseMix)
		{
			UAudioModulationStatics::ActivateBusMix(World, DefaultBaseMix);
		}

		// Retrieve the user settings
		if (const UIMGSettingsLocal* IMGSettingsLocal = UIMGSettingsLocal::Get())
		{
			// Activate the User Mix
			if (UserMix)
			{
				UAudioModulationStatics::ActivateBusMix(World, UserMix);

				TArray<FSoundControlBusMixStage> Stages;
				auto AddStage = [&](USoundControlBus* Bus, float Volume)
				{
					if (IsValid(Bus))
					{
						Stages.Add(UAudioModulationStatics::CreateBusMixStage(World, Bus, Volume));
					}
				};
				AddStage(OverallControlBus, IMGSettingsLocal->GetOverallVolume());
				AddStage(MusicControlBus, IMGSettingsLocal->GetMusicVolume());
				AddStage(SoundFXControlBus, IMGSettingsLocal->GetSoundFXVolume());
				AddStage(DialogueControlBus, IMGSettingsLocal->GetDialogueVolume());
				AddStage(VoiceChatControlBus, IMGSettingsLocal->GetVoiceChatVolume());
				UAudioModulationStatics::UpdateMix(World, UserMix, Stages);
			}

			ApplyDynamicRangeEffectsChains(IMGSettingsLocal->IsHDRAudioModeEnabled());
		}
	}
}

void UIMGAudioMixEffectsSubsystem::ApplyDynamicRangeEffectsChains(bool bHDRAudio)
{
	const TArray<FIMGAudioSubmixEffectsChain>& AudioSubmixEffectsChainToApply = bHDRAudio ? HDRSubmixEffectChain : LDRSubmixEffectChain;
	const TArray<FIMGAudioSubmixEffectsChain>& AudioSubmixEffectsChainToClear = bHDRAudio ? LDRSubmixEffectChain : HDRSubmixEffectChain;

	// We want to collect just the submixes we need to actually clear, otherwise they'll be overridden by the new settings
	TArray<USoundSubmix*> SubmixesLeftToClear;

	// We want to get the submixes that are not being overridden by the new effect chains, so we can clear those out separately
	for (const FIMGAudioSubmixEffectsChain& EffectChainToClear : AudioSubmixEffectsChainToClear)
	{
		bool bAddToList = true;

		for (const FIMGAudioSubmixEffectsChain& SubmixEffectChain : AudioSubmixEffectsChainToApply)
		{
			if (SubmixEffectChain.Submix == EffectChainToClear.Submix)
			{
				bAddToList = false;

				break;
			}
		}

		if (bAddToList)
		{
			SubmixesLeftToClear.Add(EffectChainToClear.Submix);
		}
	}


	// Override submixes
	for (const FIMGAudioSubmixEffectsChain& SubmixEffectChain : AudioSubmixEffectsChainToApply)
	{
		if (SubmixEffectChain.Submix)
		{
			UAudioMixerBlueprintLibrary::SetSubmixEffectChainOverride(GetWorld(), SubmixEffectChain.Submix, SubmixEffectChain.SubmixEffectChain, 0.1f);

		}
	}

	// Clear remaining submixes
	for (USoundSubmix* Submix : SubmixesLeftToClear)
	{
		UAudioMixerBlueprintLibrary::ClearSubmixEffectChainOverride(GetWorld(), Submix, 0.1f);
	}
}

void UIMGAudioMixEffectsSubsystem::OnLoadingScreenStatusChanged(bool bShowingLoadingScreen)
{
	ApplyOrRemoveLoadingScreenMix(bShowingLoadingScreen);
}

void UIMGAudioMixEffectsSubsystem::ApplyOrRemoveLoadingScreenMix(bool bWantsLoadingScreenMix)
{
	UWorld* World = GetWorld();

	if (bAppliedLoadingScreenMix != bWantsLoadingScreenMix && LoadingScreenMix && World)
	{
		if (bWantsLoadingScreenMix)
		{
			// Apply the mix
			UAudioModulationStatics::ActivateBusMix(World, LoadingScreenMix);
		}
		else
		{
			// Remove the mix
			UAudioModulationStatics::DeactivateBusMix(World, LoadingScreenMix);
		}
		bAppliedLoadingScreenMix = bWantsLoadingScreenMix;
	}
}

bool UIMGAudioMixEffectsSubsystem::DoesSupportWorldType(const EWorldType::Type World) const
{
	// We only need this subsystem on Game worlds (PIE included)
	return (World == EWorldType::Game || World == EWorldType::PIE);
}
