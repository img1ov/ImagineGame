
#include "Input/IMGInputModifiers.h"

#include "EnhancedPlayerInput.h"
#include "GameFramework/PlayerController.h"
#include "Input/IMGAimSensitivityData.h"
#include "Player/IMGLocalPlayer.h"
#include "Settings/IMGSettingsShared.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(IMGInputModifiers)

DEFINE_LOG_CATEGORY_STATIC(LogIMGInputModifiers, Log, All);

//////////////////////////////////////////////////////////////////////
// IMGInputModifiersHelpers

namespace IMGInputModifiersHelpers
{
	/** Returns the owning IMGLocalPlayer of an Enhanced Player Input pointer */
	static UIMGLocalPlayer* GetLocalPlayer(const UEnhancedPlayerInput* PlayerInput)
	{
		if (PlayerInput)
		{
			if (APlayerController* PC = Cast<APlayerController>(PlayerInput->GetOuter()))
			{
				return Cast<UIMGLocalPlayer>(PC->GetLocalPlayer());
			}
		}
		return nullptr;
	}

}

//////////////////////////////////////////////////////////////////////
// UIMGSettingBasedScalar

FInputActionValue UIMGSettingBasedScalar::ModifyRaw_Implementation(const UEnhancedPlayerInput* PlayerInput, FInputActionValue CurrentValue, float DeltaTime)
{
	if (ensureMsgf(CurrentValue.GetValueType() != EInputActionValueType::Boolean, TEXT("Setting Based Scalar modifier doesn't support boolean values.")))
	{
		if (UIMGLocalPlayer* LocalPlayer = IMGInputModifiersHelpers::GetLocalPlayer(PlayerInput))
		{
			UIMGSettingsShared* SharedSettings = LocalPlayer->GetSharedSettings();
			if (!SharedSettings)
			{
				return CurrentValue;
			}
			const UClass* SettingsClass = SharedSettings->GetClass();
			const auto ResolveProperty = [SettingsClass](FName Name, TWeakFieldPtr<const FDoubleProperty>& Cache)
			{
				const FDoubleProperty* Property = Cache.Get();
				if (!Property || Property->GetFName() != Name || !SettingsClass->IsChildOf(Property->GetOwnerStruct()))
				{
					Property = FindFProperty<FDoubleProperty>(SettingsClass, Name);
					Cache = Property;
				}
				return Property;
			};
			const FDoubleProperty* XAxisValue = ResolveProperty(XAxisScalarSettingName, XAxisProperty);
			const FDoubleProperty* YAxisValue = ResolveProperty(YAxisScalarSettingName, YAxisProperty);
			const FDoubleProperty* ZAxisValue = ResolveProperty(ZAxisScalarSettingName, ZAxisProperty);

			FVector ScalarToUse = FVector(1.0, 1.0, 1.0);

			switch (CurrentValue.GetValueType())
			{
			case EInputActionValueType::Axis3D:
				ScalarToUse.Z = ZAxisValue ? *ZAxisValue->ContainerPtrToValuePtr<double>(SharedSettings) : 1.0;
				//[[fallthrough]];
			case EInputActionValueType::Axis2D:
				ScalarToUse.Y = YAxisValue ? *YAxisValue->ContainerPtrToValuePtr<double>(SharedSettings) : 1.0;
				//[[fallthrough]];
			case EInputActionValueType::Axis1D:
				ScalarToUse.X = XAxisValue ? *XAxisValue->ContainerPtrToValuePtr<double>(SharedSettings) : 1.0;
				break;
			}

			ScalarToUse.X = FMath::Clamp(ScalarToUse.X, MinValueClamp.X, MaxValueClamp.X);
			ScalarToUse.Y = FMath::Clamp(ScalarToUse.Y, MinValueClamp.Y, MaxValueClamp.Y);
			ScalarToUse.Z = FMath::Clamp(ScalarToUse.Z, MinValueClamp.Z, MaxValueClamp.Z);

			return CurrentValue.Get<FVector>() * ScalarToUse;
		}
	}

	return CurrentValue;
}

//////////////////////////////////////////////////////////////////////
// UIMGInputModifierDeadZone

FInputActionValue UIMGInputModifierDeadZone::ModifyRaw_Implementation(const UEnhancedPlayerInput* PlayerInput, FInputActionValue CurrentValue, float DeltaTime)
{
	EInputActionValueType ValueType = CurrentValue.GetValueType();
	UIMGLocalPlayer* LocalPlayer = IMGInputModifiersHelpers::GetLocalPlayer(PlayerInput);
	if (ValueType == EInputActionValueType::Boolean || !LocalPlayer)
	{
		return CurrentValue;
	}

	UIMGSettingsShared* Settings = LocalPlayer->GetSharedSettings();
	if (!ensure(Settings))
	{
		return CurrentValue;
	}

	float LowerThreshold =
		(DeadzoneStick == EDeadzoneStick::MoveStick) ?
		Settings->GetGamepadMoveStickDeadZone() :
		Settings->GetGamepadLookStickDeadZone();

	LowerThreshold = FMath::IsFinite(LowerThreshold) ? FMath::Clamp(LowerThreshold, 0.0f, 1.0f) : 0.f;
	const float EffectiveUpperThreshold = FMath::IsFinite(UpperThreshold)
		? FMath::Max(UpperThreshold, LowerThreshold + KINDA_SMALL_NUMBER) : 1.f;

	auto DeadZoneLambda = [LowerThreshold, EffectiveUpperThreshold](const float AxisVal)
	{
		// We need to translate and scale the input to the +/- 1 range after removing the dead zone.
		return FMath::Min(1.f, (FMath::Max(0.f, FMath::Abs(AxisVal) - LowerThreshold) / (EffectiveUpperThreshold - LowerThreshold))) * FMath::Sign(AxisVal);
	};

	FVector NewValue = CurrentValue.Get<FVector>();
	switch (Type)
	{
	case EDeadZoneType::Axial:
		NewValue.X = DeadZoneLambda(NewValue.X);
		NewValue.Y = DeadZoneLambda(NewValue.Y);
		NewValue.Z = DeadZoneLambda(NewValue.Z);
		break;
	case EDeadZoneType::Radial:
		if (ValueType == EInputActionValueType::Axis3D)
		{
			NewValue = NewValue.GetSafeNormal() * DeadZoneLambda(NewValue.Size());
		}
		else if (ValueType == EInputActionValueType::Axis2D)
		{
			NewValue = NewValue.GetSafeNormal2D() * DeadZoneLambda(NewValue.Size2D());
		}
		else
		{
			NewValue.X = DeadZoneLambda(NewValue.X);
		}
		break;
	}

	return NewValue;
}

FLinearColor UIMGInputModifierDeadZone::GetVisualizationColor_Implementation(FInputActionValue SampleValue, FInputActionValue FinalValue) const
{
	// Taken from UInputModifierDeadZone::GetVisualizationColor_Implementation
	if (FinalValue.GetValueType() == EInputActionValueType::Boolean || FinalValue.GetValueType() == EInputActionValueType::Axis1D)
	{
		return FLinearColor(FinalValue.Get<float>() == 0.f ? 1.f : 0.f, 0.f, 0.f);
	}
	return FLinearColor((FinalValue.Get<FVector2D>().X == 0.f ? 0.5f : 0.f) + (FinalValue.Get<FVector2D>().Y == 0.f ? 0.5f : 0.f), 0.f, 0.f);
}

//////////////////////////////////////////////////////////////////////
// UIMGInputModifierGamepadSensitivity

FInputActionValue UIMGInputModifierGamepadSensitivity::ModifyRaw_Implementation(const UEnhancedPlayerInput* PlayerInput, FInputActionValue CurrentValue, float DeltaTime)
{
	// You can't scale a boolean action type
	UIMGLocalPlayer* LocalPlayer = IMGInputModifiersHelpers::GetLocalPlayer(PlayerInput);
	if (CurrentValue.GetValueType() == EInputActionValueType::Boolean || !LocalPlayer || !SensitivityLevelTable)
	{
		return CurrentValue;
	}

	UIMGSettingsShared* Settings = LocalPlayer->GetSharedSettings();
	ensure(Settings);

	const EIMGGamepadSensitivity Sensitivity = (TargetingType == EIMGTargetingType::Normal) ? Settings->GetGamepadLookSensitivityPreset() : Settings->GetGamepadTargetingSensitivityPreset();

	const float Scalar = SensitivityLevelTable->SensitivtyEnumToFloat(Sensitivity);

	return CurrentValue.Get<FVector>() * Scalar;
}

//////////////////////////////////////////////////////////////////////
// UIMGInputModifierAimInversion

FInputActionValue UIMGInputModifierAimInversion::ModifyRaw_Implementation(const UEnhancedPlayerInput* PlayerInput, FInputActionValue CurrentValue, float DeltaTime)
{
	UIMGLocalPlayer* LocalPlayer = IMGInputModifiersHelpers::GetLocalPlayer(PlayerInput);
	if (!LocalPlayer)
	{
		return CurrentValue;
	}

	UIMGSettingsShared* Settings = LocalPlayer->GetSharedSettings();
	ensure(Settings);

	FVector NewValue = CurrentValue.Get<FVector>();

	if (Settings->GetInvertVerticalAxis())
	{
		NewValue.Y *= -1.0f;
	}

	if (Settings->GetInvertHorizontalAxis())
	{
		NewValue.X *= -1.0f;
	}

	return NewValue;
}
