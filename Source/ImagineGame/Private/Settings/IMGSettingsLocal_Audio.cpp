#include "Settings/IMGSettingsLocal.h"

#include "Audio/IMGAudioMixEffectsSubsystem.h"
#include "Audio/IMGAudioSettings.h"
#include "AudioModulationStatics.h"
#include "CommonUISettings.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "HAL/IConsoleManager.h"
#include "ICommonUIModule.h"
#include "NativeGameplayTags.h"
#include "SoundControlBus.h"
#include "SoundControlBusMix.h"

UE_DEFINE_GAMEPLAY_TAG_STATIC(TAG_Platform_Trait_BinauralSettingControlledByOS, "Platform.Trait.BinauralSettingControlledByOS");

void UIMGSettingsLocal::SetHeadphoneModeEnabled(bool bEnabled)
{
	if (CanModifyHeadphoneModeEnabled())
	{
		static IConsoleVariable* BinauralSpatializationDisabledCVar = IConsoleManager::Get().FindConsoleVariable(TEXT("au.DisableBinauralSpatialization"));
		if (BinauralSpatializationDisabledCVar)
		{
			BinauralSpatializationDisabledCVar->Set(!bEnabled, ECVF_SetByGameSetting);

			// Only save settings if the setting actually changed
			if (bUseHeadphoneMode != bEnabled)
			{
				bUseHeadphoneMode = bEnabled;
				SaveSettings();
			}
		}
	}
}

bool UIMGSettingsLocal::IsHeadphoneModeEnabled() const
{
	return bUseHeadphoneMode;
}

bool UIMGSettingsLocal::CanModifyHeadphoneModeEnabled() const
{
	static IConsoleVariable* BinauralSpatializationDisabledCVar = IConsoleManager::Get().FindConsoleVariable(TEXT("au.DisableBinauralSpatialization"));
	const bool bHRTFOptionAvailable = BinauralSpatializationDisabledCVar && ((BinauralSpatializationDisabledCVar->GetFlags() & EConsoleVariableFlags::ECVF_SetByMask) <= EConsoleVariableFlags::ECVF_SetByGameSetting);

	const bool bBinauralSettingControlledByOS = ICommonUIModule::GetSettings().GetPlatformTraits().HasTag(TAG_Platform_Trait_BinauralSettingControlledByOS);

	return bHRTFOptionAvailable && !bBinauralSettingControlledByOS;
}

bool UIMGSettingsLocal::IsHDRAudioModeEnabled() const
{
	return bUseHDRAudioMode;
}

void UIMGSettingsLocal::SetHDRAudioModeEnabled(bool bEnabled)
{
	bUseHDRAudioMode = bEnabled;

	if (GEngine)
	{
		if (const UWorld* World = GEngine->GetCurrentPlayWorld())
		{
			if (UIMGAudioMixEffectsSubsystem* IMGAudioMixEffectsSubsystem = World->GetSubsystem<UIMGAudioMixEffectsSubsystem>())
			{
				IMGAudioMixEffectsSubsystem->ApplyDynamicRangeEffectsChains(bEnabled);
			}
		}
	}
}

float UIMGSettingsLocal::GetOverallVolume() const
{
	return OverallVolume;
}

void UIMGSettingsLocal::SetOverallVolume(float InVolume)
{
	OverallVolume = FMath::IsFinite(InVolume) ? FMath::Clamp(InVolume, 0.f, 1.f) : 1.f;
	if (!bSoundControlBusMixLoaded)
	{
		LoadUserControlBusMix();
	}
	if (const TObjectPtr<USoundControlBus>* Bus = ControlBusMap.Find(TEXT("Overall")))
	{
		SetVolumeForControlBus(*Bus, OverallVolume);
	}
}

float UIMGSettingsLocal::GetMusicVolume() const
{
	return MusicVolume;
}

void UIMGSettingsLocal::SetMusicVolume(float InVolume)
{
	MusicVolume = FMath::IsFinite(InVolume) ? FMath::Clamp(InVolume, 0.f, 1.f) : 1.f;
	if (!bSoundControlBusMixLoaded)
	{
		LoadUserControlBusMix();
	}
	if (const TObjectPtr<USoundControlBus>* Bus = ControlBusMap.Find(TEXT("Music")))
	{
		SetVolumeForControlBus(*Bus, MusicVolume);
	}
}

float UIMGSettingsLocal::GetSoundFXVolume() const
{
	return SoundFXVolume;
}

void UIMGSettingsLocal::SetSoundFXVolume(float InVolume)
{
	SoundFXVolume = FMath::IsFinite(InVolume) ? FMath::Clamp(InVolume, 0.f, 1.f) : 1.f;
	if (!bSoundControlBusMixLoaded)
	{
		LoadUserControlBusMix();
	}
	if (const TObjectPtr<USoundControlBus>* Bus = ControlBusMap.Find(TEXT("SoundFX")))
	{
		SetVolumeForControlBus(*Bus, SoundFXVolume);
	}
}

float UIMGSettingsLocal::GetDialogueVolume() const
{
	return DialogueVolume;
}

void UIMGSettingsLocal::SetDialogueVolume(float InVolume)
{
	DialogueVolume = FMath::IsFinite(InVolume) ? FMath::Clamp(InVolume, 0.f, 1.f) : 1.f;
	if (!bSoundControlBusMixLoaded)
	{
		LoadUserControlBusMix();
	}
	if (const TObjectPtr<USoundControlBus>* Bus = ControlBusMap.Find(TEXT("Dialogue")))
	{
		SetVolumeForControlBus(*Bus, DialogueVolume);
	}
}

float UIMGSettingsLocal::GetVoiceChatVolume() const
{
	return VoiceChatVolume;
}

void UIMGSettingsLocal::SetVoiceChatVolume(float InVolume)
{
	VoiceChatVolume = FMath::IsFinite(InVolume) ? FMath::Clamp(InVolume, 0.f, 1.f) : 1.f;
	if (!bSoundControlBusMixLoaded)
	{
		LoadUserControlBusMix();
	}
	if (const TObjectPtr<USoundControlBus>* Bus = ControlBusMap.Find(TEXT("VoiceChat")))
	{
		SetVolumeForControlBus(*Bus, VoiceChatVolume);
	}
}

void UIMGSettingsLocal::SetVolumeForControlBus(USoundControlBus* InSoundControlBus, float InVolume)
{
	// Check to see if references to the control buses and control bus mixes have been loaded yet
	// Will likely need to be loaded if this function is the first time a setter has been called
	if (!bSoundControlBusMixLoaded)
	{
		LoadUserControlBusMix();
	}

	// Ensure it's been loaded before continuing
	ensureMsgf(bSoundControlBusMixLoaded, TEXT("UserControlBusMix Settings Failed to Load."));

	// Assuming everything has been loaded correctly, we retrieve the world and use AudioModulationStatics to update the Control Bus Volume values and
	// apply the settings to the cached User Control Bus Mix
	if (GEngine && InSoundControlBus && bSoundControlBusMixLoaded)
	{
			if (const UWorld* AudioWorld = GEngine->GetCurrentPlayWorld())
			{
				ensureMsgf(ControlBusMix, TEXT("Control Bus Mix failed to load."));

				// Create and set the Control Bus Mix Stage Parameters
				FSoundControlBusMixStage UpdatedControlBusMixStage;
				UpdatedControlBusMixStage.Bus = InSoundControlBus;
				UpdatedControlBusMixStage.Value.TargetValue = InVolume;
				UpdatedControlBusMixStage.Value.AttackTime = 0.01f;
				UpdatedControlBusMixStage.Value.ReleaseTime = 0.01f;

				// Add the Control Bus Mix Stage to an Array as the UpdateMix function requires
				TArray<FSoundControlBusMixStage> UpdatedMixStageArray;
				UpdatedMixStageArray.Add(UpdatedControlBusMixStage);

				// Modify the matching bus Mix Stage parameters on the User Control Bus Mix
				UAudioModulationStatics::UpdateMix(AudioWorld, ControlBusMix, UpdatedMixStageArray);
			}
	}
}

void UIMGSettingsLocal::SetAudioOutputDeviceId(const FString& InAudioOutputDeviceId)
{
	AudioOutputDeviceId = InAudioOutputDeviceId;
	OnAudioOutputDeviceChanged.Broadcast(InAudioOutputDeviceId);
}

void UIMGSettingsLocal::LoadUserControlBusMix()
{
	const UWorld* World = GEngine ? GEngine->GetCurrentPlayWorld() : nullptr;
	if (!World || World->GetNetMode() == NM_DedicatedServer)
	{
		return;
	}
	const UIMGAudioSettings* Settings = GetDefault<UIMGAudioSettings>();
	ControlBusMix = Cast<USoundControlBusMix>(Settings->UserSettingsControlBusMix.TryLoad());
	bSoundControlBusMixLoaded = IsValid(ControlBusMix);
	if (!bSoundControlBusMixLoaded)
	{
		return;
	}
	ControlBusMap.Reset();
	TArray<FSoundControlBusMixStage> Stages;
	auto AddBus = [&](FName Name, const FSoftObjectPath& Path, float Volume)
	{
		if (USoundControlBus* Bus = Cast<USoundControlBus>(Path.TryLoad()))
		{
			ControlBusMap.Add(Name, Bus);
			Stages.Add(UAudioModulationStatics::CreateBusMixStage(World, Bus, Volume));
		}
	};
	AddBus(TEXT("Overall"), Settings->OverallVolumeControlBus, OverallVolume);
	AddBus(TEXT("Music"), Settings->MusicVolumeControlBus, MusicVolume);
	AddBus(TEXT("SoundFX"), Settings->SoundFXVolumeControlBus, SoundFXVolume);
	AddBus(TEXT("Dialogue"), Settings->DialogueVolumeControlBus, DialogueVolume);
	AddBus(TEXT("VoiceChat"), Settings->VoiceChatVolumeControlBus, VoiceChatVolume);
	UAudioModulationStatics::UpdateMix(World, ControlBusMix, Stages);
}
