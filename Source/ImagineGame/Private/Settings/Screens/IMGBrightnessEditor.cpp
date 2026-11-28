
#include "Settings/Screens/IMGBrightnessEditor.h"

#include "CommonButtonBase.h"
#include "CommonRichTextBlock.h"
#include "Components/WidgetSwitcher.h"
#include "GameSettingValueScalar.h"
#include "Settings/IMGSettingsLocal.h"


#include UE_INLINE_GENERATED_CPP_BY_NAME(IMGBrightnessEditor)

struct FGeometry;

#define LOCTEXT_NAMESPACE "IMG"

namespace BrightnessEditor
{
	const float JoystickDeadZone = 0.2f;
	const float GammaChangeSpeed = 0.1f;
}

UIMGBrightnessEditor::UIMGBrightnessEditor(const FObjectInitializer& Initializer)
	: Super(Initializer)
{
	SetVisibility(ESlateVisibility::Visible);
	SetIsFocusable(true);
}

void UIMGBrightnessEditor::NativeOnInitialized()
{
	Super::NativeOnInitialized();
	Switcher_SafeZoneMessage->SetActiveWidget(RichText_Default);
}

void UIMGBrightnessEditor::NativeOnActivated()
{
	InitialDisplayGamma = UIMGSettingsLocal::Get()->GetDisplayGamma();
	bCommitted = false;
	Super::NativeOnActivated();

	Button_Done->OnClicked().RemoveAll(this);
	Button_Back->OnClicked().RemoveAll(this);
	Button_Done->OnClicked().AddUObject(this, &ThisClass::HandleDoneClicked);

	Button_Back->SetVisibility((bCanCancel)? ESlateVisibility::Visible : ESlateVisibility::Collapsed);
	if (bCanCancel)
	{
		Button_Back->OnClicked().AddUObject(this, &ThisClass::HandleBackClicked);
	}
}

bool UIMGBrightnessEditor::ExecuteActionForSetting_Implementation(FGameplayTag ActionTag, UGameSetting* InSetting)
{
	ValueSetting.Reset();
	TArray<UGameSetting*> ChildSettings = InSetting ? InSetting->GetChildSettings() : TArray<UGameSetting*>();
	if (ChildSettings.Num() > 0 && ChildSettings[0])
	{
		ValueSetting = Cast<UGameSettingValueScalar>(ChildSettings[0]);
	}

	return true;
}

FReply UIMGBrightnessEditor::NativeOnAnalogValueChanged(const FGeometry& InGeometry, const FAnalogInputEvent& InAnalogEvent)
{
	if (InAnalogEvent.GetKey() == EKeys::Gamepad_LeftY && FMath::Abs(InAnalogEvent.GetAnalogValue()) >= BrightnessEditor::JoystickDeadZone)
	{
		const float Gamma = FMath::Clamp(UIMGSettingsLocal::Get()->GetDisplayGamma() + InAnalogEvent.GetAnalogValue() * BrightnessEditor::GammaChangeSpeed, 1.7f, 2.7f);
		UIMGSettingsLocal::Get()->SetDisplayGamma(Gamma);

		return FReply::Handled();
	}
	return Super::NativeOnAnalogValueChanged(InGeometry, InAnalogEvent);
}

FReply UIMGBrightnessEditor::NativeOnMouseWheel(const FGeometry& InGeometry, const FPointerEvent& InMouseEvent)
{
	const float Gamma = FMath::Clamp(UIMGSettingsLocal::Get()->GetDisplayGamma() + InMouseEvent.GetWheelDelta() * BrightnessEditor::GammaChangeSpeed, 1.7f, 2.7f);
	UIMGSettingsLocal::Get()->SetDisplayGamma(Gamma);

	return FReply::Handled();
}

void UIMGBrightnessEditor::HandleInputModeChanged(ECommonInputType InInputType)
{
	const FText KeyName = InInputType == ECommonInputType::Gamepad ? LOCTEXT("SafeZone_KeyToPress_Gamepad", "Left Stick") : LOCTEXT("SafeZone_KeyToPress_Mouse", "Mouse Wheel");
	RichText_Default->SetText(FText::Format(LOCTEXT("BrightnessAdjustInstructions", "Use <text color=\"FFFFFFFF\" fontface=\"black\">{0}</> to adjust the brightness"), KeyName));
}

void UIMGBrightnessEditor::HandleBackClicked()
{
	DeactivateWidget();
}

void UIMGBrightnessEditor::HandleDoneClicked()
{
	bCommitted = true;
	if (ValueSetting.IsValid())
	{
		ValueSetting.Get()->SetValue(UIMGSettingsLocal::Get()->GetDisplayGamma());
	}
	OnSafeZoneSet.Broadcast();
	DeactivateWidget();
}

void UIMGBrightnessEditor::NativeOnDeactivated()
{
	Button_Done->OnClicked().RemoveAll(this);
	Button_Back->OnClicked().RemoveAll(this);
	if (!bCommitted)
	{
		UIMGSettingsLocal::Get()->SetDisplayGamma(InitialDisplayGamma);
	}
	Super::NativeOnDeactivated();
}

#undef LOCTEXT_NAMESPACE
