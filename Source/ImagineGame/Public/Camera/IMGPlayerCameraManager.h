
#pragma once

#include "Camera/IMGCameraShakeInstance.h"
#include "Camera/PlayerCameraManager.h"

#include "IMGPlayerCameraManager.generated.h"

class FDebugDisplayInfo;
class UCanvas;
class UIMGCameraComponent;
class UIMGCameraShakeDefinition;
class UObject;


#define IMG_CAMERA_DEFAULT_FOV			(80.0f)
#define IMG_CAMERA_DEFAULT_PITCH_MIN	(-89.0f)
#define IMG_CAMERA_DEFAULT_PITCH_MAX	(89.0f)

class UIMGUICameraManagerComponent;

/**
 * AIMGPlayerCameraManager
 *
 *	The base player camera manager class used by this project.
 */
UCLASS(notplaceable)
class IMAGINEGAME_API AIMGPlayerCameraManager : public APlayerCameraManager
{
	GENERATED_BODY()

public:

	AIMGPlayerCameraManager(const FObjectInitializer& ObjectInitializer);

	UIMGUICameraManagerComponent* GetUICameraComponent() const;

	virtual void SetViewTarget(AActor* NewViewTarget, FViewTargetTransitionParams TransitionParams = FViewTargetTransitionParams()) override;
	virtual void ApplyCameraModifiers(float DeltaTime, FMinimalViewInfo& InOutPOV) override;

	/** Plays a viewer-global finite shake (e.g. explosion/collapse shockwave) that persists across ViewTarget switches. */
	UFUNCTION(BlueprintCallable, Category = "IMG|Camera|Shake")
	UIMGCameraShakeInstance* PlayGlobalCameraShake(const UIMGCameraShakeDefinition* Definition, float AmplitudeScale = 1.f, float FrequencyScale = 1.f);

	/** Starts or resumes a viewer-global continuous shake (e.g. earthquake) that persists across ViewTarget switches. */
	UFUNCTION(BlueprintCallable, Category = "IMG|Camera|Shake")
	UIMGCameraShakeInstance* StartGlobalCameraShake(const UIMGCameraShakeDefinition* Definition, UObject* SourceOwner, float AmplitudeScale = 1.f, float FrequencyScale = 1.f);

	/** Spatial viewer-global shake with distance attenuation relative to the active camera view. */
	UFUNCTION(BlueprintCallable, Category = "IMG|Camera|Shake")
	UIMGCameraShakeInstance* PlayGlobalCameraShakeAtLocation(const UIMGCameraShakeDefinition* Definition, FVector SourceLocation, float AmplitudeScale = 1.f, float FrequencyScale = 1.f);

	UFUNCTION(BlueprintCallable, Category = "IMG|Camera|Shake")
	bool UpdateGlobalCameraShake(UIMGCameraShakeInstance* Shake, float AmplitudeScale, float FrequencyScale = 1.f, bool bAutoStart = false);

	UFUNCTION(BlueprintCallable, Category = "IMG|Camera|Shake")
	void StopGlobalCameraShake(UIMGCameraShakeInstance* Shake, bool bImmediately = false);

	UFUNCTION(BlueprintCallable, Category = "IMG|Camera|Shake")
	void StopGlobalCameraShakesFromSource(UObject* SourceOwner, bool bImmediately = false);

	UFUNCTION(BlueprintCallable, Category = "IMG|Camera|Shake")
	void StopAllGlobalCameraShakes(bool bImmediately = false);

protected:

	virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;
	virtual void DoUpdateCamera(float DeltaTime) override;
	virtual void UpdateViewTarget(FTViewTarget& OutVT, float DeltaTime) override;
	virtual void DisplayDebug(UCanvas* Canvas, const FDebugDisplayInfo& DebugDisplay, float& YL, float& YPos) override;

private:
	void SyncViewTargetCameras(bool bIsHardCut);
	bool CanAcceptGlobalCameraShakeRequests() const;
	UIMGCameraShakeInstance* CreateGlobalCameraShake(const UIMGCameraShakeDefinition* Definition, UObject* SourceOwner,
		TOptional<FVector> SourceLocation, bool bContinuous, float AmplitudeScale, float FrequencyScale);

	/** Explicit UI requests are forwarded through the native view-target transition path. */
	UPROPERTY(Transient)
	TObjectPtr<UIMGUICameraManagerComponent> UICamera;

	UPROPERTY(Transient)
	FIMGCameraShakePlayer GlobalShakePlayer;

	TWeakObjectPtr<UIMGCameraComponent> ActiveViewCamera;
	TWeakObjectPtr<UIMGCameraComponent> PendingViewCamera;
	bool bEndingPlay = false;
};
