
#include "Camera/IMGPlayerCameraManager.h"

#include "Engine/Canvas.h"
#include "Engine/Engine.h"
#include "GameFramework/PlayerController.h"
#include "Camera/CameraComponent.h"
#include "Camera/IMGCameraComponent.h"
#include "Camera/IMGCameraShakeDefinition.h"
#include "Camera/IMGUICameraManagerComponent.h"
#include "Engine/World.h"
#include "GameplayTagContainer.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(IMGPlayerCameraManager)

namespace
{
	// Match AActor::CalcCamera selection so an inactive or secondary IMGCameraComponent is not tracked as active.
	UIMGCameraComponent* FindActiveIMGCameraComponent(const AActor* TargetActor)
	{
		if (!IsValid(TargetActor) || TargetActor->IsActorBeingDestroyed())
		{
			return nullptr;
		}
		TInlineComponentArray<UCameraComponent*> Cameras;
		TargetActor->GetComponents<UCameraComponent>(Cameras);
		for (UCameraComponent* Camera : Cameras)
		{
			if (IsValid(Camera) && Camera->IsRegistered() && Camera->IsActive())
			{
				return Cast<UIMGCameraComponent>(Camera);
			}
		}
		return nullptr;
	}
}

static FName UICameraComponentName(TEXT("UICamera"));

AIMGPlayerCameraManager::AIMGPlayerCameraManager(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	DefaultFOV = IMG_CAMERA_DEFAULT_FOV;
	ViewPitchMin = IMG_CAMERA_DEFAULT_PITCH_MIN;
	ViewPitchMax = IMG_CAMERA_DEFAULT_PITCH_MAX;

	UICamera = CreateDefaultSubobject<UIMGUICameraManagerComponent>(UICameraComponentName);
}

UIMGUICameraManagerComponent* AIMGPlayerCameraManager::GetUICameraComponent() const
{
	return UICamera;
}

void AIMGPlayerCameraManager::SetViewTarget(AActor* NewViewTarget, FViewTargetTransitionParams TransitionParams)
{
	Super::SetViewTarget(NewViewTarget, TransitionParams);
	SyncViewTargetCameras(TransitionParams.BlendTime <= 0.f);
}

void AIMGPlayerCameraManager::ApplyCameraModifiers(float DeltaTime, FMinimalViewInfo& InOutPOV)
{
	Super::ApplyCameraModifiers(DeltaTime, InOutPOV);
	if (!CanAcceptGlobalCameraShakeRequests())
	{
		GlobalShakePlayer.StopAll(true);
		return;
	}
	if (GlobalShakePlayer.IsEmpty())
	{
		return;
	}
	const AActor* CurrentTarget = GetViewTarget();
	const FVector TargetLocation = IsValid(CurrentTarget) ? CurrentTarget->GetActorLocation() : InOutPOV.Location;
	GlobalShakePlayer.UpdateAndApply(GetWorld(), DeltaTime, TargetLocation, [](const FGameplayTag&) { return 1.f; }, InOutPOV);
}

bool AIMGPlayerCameraManager::CanAcceptGlobalCameraShakeRequests() const
{
	return !bEndingPlay && !IsActorBeingDestroyed() && GetWorld() && GetWorld()->GetNetMode() != NM_DedicatedServer
		&& IsValid(PCOwner) && !PCOwner->IsActorBeingDestroyed() && PCOwner->IsLocalPlayerController();
}

UIMGCameraShakeInstance* AIMGPlayerCameraManager::PlayGlobalCameraShake(const UIMGCameraShakeDefinition* Definition, float AmplitudeScale, float FrequencyScale)
{
	return CreateGlobalCameraShake(Definition, nullptr, {}, false, AmplitudeScale, FrequencyScale);
}

UIMGCameraShakeInstance* AIMGPlayerCameraManager::StartGlobalCameraShake(const UIMGCameraShakeDefinition* Definition, UObject* SourceOwner, float AmplitudeScale, float FrequencyScale)
{
	if (!FIMGCameraShakePlayer::IsValidSource(SourceOwner, GetWorld())) { return nullptr; }
	return CreateGlobalCameraShake(Definition, SourceOwner, {}, true, AmplitudeScale, FrequencyScale);
}

UIMGCameraShakeInstance* AIMGPlayerCameraManager::PlayGlobalCameraShakeAtLocation(const UIMGCameraShakeDefinition* Definition, FVector SourceLocation, float AmplitudeScale, float FrequencyScale)
{
	if (SourceLocation.ContainsNaN()) { return nullptr; }
	return CreateGlobalCameraShake(Definition, nullptr, TOptional<FVector>(SourceLocation), false, AmplitudeScale, FrequencyScale);
}

UIMGCameraShakeInstance* AIMGPlayerCameraManager::CreateGlobalCameraShake(const UIMGCameraShakeDefinition* Definition, UObject* SourceOwner,
	TOptional<FVector> SourceLocation, bool bContinuous, float AmplitudeScale, float FrequencyScale)
{
	if (!CanAcceptGlobalCameraShakeRequests())
	{
		return nullptr;
	}
	const FVector CameraLoc = GetCameraLocation();
	const AActor* CurrentTarget = GetViewTarget();

	FIMGCameraShakePlayRequest Request;
	Request.Outer = this;
	Request.World = GetWorld();
	Request.Definition = Definition;
	Request.SourceOwner = SourceOwner;
	Request.FallbackReference = CameraLoc;
	Request.TargetLocation = IsValid(CurrentTarget) ? CurrentTarget->GetActorLocation() : CameraLoc;
	Request.SourceLocation = SourceLocation;
	Request.AmplitudeScale = AmplitudeScale;
	Request.FrequencyScale = FrequencyScale;
	Request.bContinuous = bContinuous;
	return GlobalShakePlayer.Create(Request);
}

bool AIMGPlayerCameraManager::UpdateGlobalCameraShake(UIMGCameraShakeInstance* Shake, float AmplitudeScale, float FrequencyScale, bool bAutoStart)
{
	if (!CanAcceptGlobalCameraShakeRequests())
	{
		GlobalShakePlayer.StopAll(true);
		return false;
	}
	return GlobalShakePlayer.Update(GetWorld(), Shake, AmplitudeScale, FrequencyScale, bAutoStart);
}

void AIMGPlayerCameraManager::StopGlobalCameraShake(UIMGCameraShakeInstance* Shake, bool bImmediately)
{
	GlobalShakePlayer.Stop(Shake, bImmediately);
}

void AIMGPlayerCameraManager::StopGlobalCameraShakesFromSource(UObject* SourceOwner, bool bImmediately)
{
	GlobalShakePlayer.StopFromSource(SourceOwner, bImmediately);
}

void AIMGPlayerCameraManager::StopAllGlobalCameraShakes(bool bImmediately)
{
	GlobalShakePlayer.StopAll(bImmediately);
}

void AIMGPlayerCameraManager::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
	bEndingPlay = true;
	GlobalShakePlayer.StopAll(true);
	SyncViewTargetCameras(false);
	Super::EndPlay(EndPlayReason);
}

void AIMGPlayerCameraManager::DoUpdateCamera(float DeltaTime)
{
	SyncViewTargetCameras(false);
	Super::DoUpdateCamera(DeltaTime);
	SyncViewTargetCameras(false);
}

void AIMGPlayerCameraManager::UpdateViewTarget(FTViewTarget& OutVT, float DeltaTime)
{
	UIMGCameraComponent* CameraComponent = nullptr;
	if (!bEndingPlay && IsValid(PCOwner) && PCOwner->IsLocalPlayerController())
	{
		const bool bOutgoingLocked = PendingViewTarget.Target != nullptr && BlendParams.bLockOutgoing && OutVT.Equal(ViewTarget);
		if (!bOutgoingLocked)
		{
			CameraComponent = FindActiveIMGCameraComponent(OutVT.Target);
		}
	}

	if (CameraComponent)
	{
		UIMGCameraComponent::FScopedViewCameraManager ScopedManager(*CameraComponent, this);
		Super::UpdateViewTarget(OutVT, DeltaTime);
		return;
	}

	Super::UpdateViewTarget(OutVT, DeltaTime);
}

void AIMGPlayerCameraManager::SyncViewTargetCameras(bool bIsHardCut)
{
	AActor* DesiredActiveActor = nullptr;
	AActor* DesiredPendingActor = nullptr;
	if (!bEndingPlay && IsValid(PCOwner) && !PCOwner->IsActorBeingDestroyed() && PCOwner->IsLocalPlayerController())
	{
		DesiredPendingActor = IsValid(PendingViewTarget.Target) ? PendingViewTarget.Target.Get() : nullptr;
		const bool bOutgoingLocked = DesiredPendingActor != nullptr && BlendParams.bLockOutgoing;
		DesiredActiveActor = (!bOutgoingLocked && IsValid(ViewTarget.Target)) ? ViewTarget.Target.Get() : nullptr;
	}

	UIMGCameraComponent* const OldActiveCamera = ActiveViewCamera.Get();
	UIMGCameraComponent* const OldPendingCamera = PendingViewCamera.Get();
	UIMGCameraComponent* const NewActiveCamera = FindActiveIMGCameraComponent(DesiredActiveActor);
	UIMGCameraComponent* const NewPendingCamera = FindActiveIMGCameraComponent(DesiredPendingActor);

	// Commit tracked state before notifying so any re-entrant view-target change sees the latest ownership.
	ActiveViewCamera = NewActiveCamera;
	PendingViewCamera = NewPendingCamera;

	auto NotifyEnded = [this, NewActiveCamera, NewPendingCamera](UIMGCameraComponent* Candidate)
	{
		if (IsValid(Candidate) && Candidate != NewActiveCamera && Candidate != NewPendingCamera)
		{
			Candidate->NotifyViewTargetEnded(this);
		}
	};
	NotifyEnded(OldActiveCamera);
	if (OldPendingCamera != OldActiveCamera)
	{
		NotifyEnded(OldPendingCamera);
	}

	auto NotifyActivated = [this, bIsHardCut, OldActiveCamera, OldPendingCamera](UIMGCameraComponent* Candidate)
	{
		if (IsValid(Candidate) && Candidate != OldActiveCamera && Candidate != OldPendingCamera)
		{
			Candidate->NotifyViewTargetActivated(this, bIsHardCut);
		}
	};
	NotifyActivated(NewActiveCamera);
	if (NewPendingCamera != NewActiveCamera)
	{
		NotifyActivated(NewPendingCamera);
	}
}

void AIMGPlayerCameraManager::DisplayDebug(UCanvas* Canvas, const FDebugDisplayInfo& DebugDisplay, float& YL, float& YPos)
{
	check(Canvas);

	FDisplayDebugManager& DisplayDebugManager = Canvas->DisplayDebugManager;

	DisplayDebugManager.SetFont(GEngine->GetSmallFont());
	DisplayDebugManager.SetDrawColor(FColor::Yellow);
	DisplayDebugManager.DrawString(FString::Printf(TEXT("IMGPlayerCameraManager: %s"), *GetNameSafe(this)));

	Super::DisplayDebug(Canvas, DebugDisplay, YL, YPos);

	DisplayDebugManager.SetFont(GEngine->GetSmallFont());
	DisplayDebugManager.SetDrawColor(FColor::White);
	GlobalShakePlayer.DrawDebug(DisplayDebugManager, TEXT("Global shakes"));

	const AActor* Target = GetViewTarget();

	if (const UIMGCameraComponent* CameraComponent = FindActiveIMGCameraComponent(Target))
	{
		CameraComponent->DrawDebug(Canvas);
	}
}
