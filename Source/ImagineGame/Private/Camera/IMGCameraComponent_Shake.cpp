#include "Camera/IMGCameraComponent.h"

#include "Camera/IMGCameraMode.h"
#include "Camera/IMGCameraShakeDefinition.h"
#include "Camera/IMGCameraShakeInstance.h"
#include "CoreGlobals.h"
#include "Engine/World.h"
#include "GameplayTagContainer.h"
#include "GameFramework/Pawn.h"
#include "GameFramework/PlayerController.h"

bool UIMGCameraComponent::CanAcceptCameraShakeRequests() const
{
	const AActor* Target = GetTargetActor();
	return !bEndingPlay && !bUnregistering && IsRegistered() && IsActive() && GetWorld()
		&& GetWorld()->GetNetMode() != NM_DedicatedServer && IsValid(Target) && !Target->IsActorBeingDestroyed()
		&& !IsXRHeadTrackedCamera() && IsActiveViewTarget();
}

void UIMGCameraComponent::StopCameraShake(UIMGCameraShakeInstance* Shake, bool bImmediately)
{
	ShakePlayer.Stop(Shake, bImmediately);
}

void UIMGCameraComponent::StopCameraShakesFromSource(UObject* SourceOwner, bool bImmediately)
{
	ShakePlayer.StopFromSource(SourceOwner, bImmediately);
}

void UIMGCameraComponent::StopAllCameraShakes(bool bImmediately)
{
	ShakePlayer.StopAll(bImmediately);
}

void UIMGCameraComponent::ResetShakeContext()
{
	ShakeTarget.Reset();
	ShakeController.Reset();
	ShakeViewerController.Reset();
	LastShakeCutFrame = MAX_uint64;
}

void UIMGCameraComponent::SynchronizeCameraShakeContext()
{
	const AActor* Target = GetTargetActor();
	const APawn* Pawn = Cast<APawn>(Target);
	const AController* CandidateController = Pawn ? Pawn->GetController() : nullptr;
	const AController* Controller = IsValid(CandidateController) && !CandidateController->IsActorBeingDestroyed() ? CandidateController : nullptr;
	const TWeakObjectPtr<const AActor> CurrentTarget(Target);
	const TWeakObjectPtr<const AActor> CurrentController(Controller);
	const TWeakObjectPtr<const AActor> CurrentViewerController(GetViewingPlayerController());
	if (!ShakeTarget.HasSameIndexAndSerialNumber(CurrentTarget)
		|| !ShakeController.HasSameIndexAndSerialNumber(CurrentController)
		|| !ShakeViewerController.HasSameIndexAndSerialNumber(CurrentViewerController))
	{
		StopAllCameraShakes(true);
		ShakeTarget = CurrentTarget;
		ShakeController = CurrentController;
		ShakeViewerController = CurrentViewerController;
	}
	if (IsGameCameraCutThisFrame() && LastShakeCutFrame != GFrameCounter)
	{
		LastShakeCutFrame = GFrameCounter;
		DiscardCameraShakesBeforeCurrentFrame();
	}
	if (LastCameraUpdateFrame != MAX_uint64 && LastCameraUpdateFrame != GFrameCounter && LastCameraUpdateFrame + 1 != GFrameCounter)
	{
		DiscardCameraShakesBeforeCurrentFrame();
	}
}

void UIMGCameraComponent::DiscardCameraShakesBeforeCurrentFrame()
{
	ShakePlayer.DiscardBeforeFrame(GFrameCounter);
}

UIMGCameraShakeInstance* UIMGCameraComponent::PlayCameraShake(const UIMGCameraShakeDefinition* Definition, float AmplitudeScale, float FrequencyScale)
{
	return CreateCameraShake(Definition, nullptr, {}, false, AmplitudeScale, FrequencyScale);
}

UIMGCameraShakeInstance* UIMGCameraComponent::StartCameraShake(const UIMGCameraShakeDefinition* Definition, UObject* SourceOwner, float AmplitudeScale, float FrequencyScale)
{
	if (!FIMGCameraShakePlayer::IsValidSource(SourceOwner, GetWorld())) { return nullptr; }
	return CreateCameraShake(Definition, SourceOwner, {}, true, AmplitudeScale, FrequencyScale);
}

UIMGCameraShakeInstance* UIMGCameraComponent::PlayCameraShakeAtLocation(const UIMGCameraShakeDefinition* Definition, FVector SourceLocation, float AmplitudeScale, float FrequencyScale)
{
	if (SourceLocation.ContainsNaN()) { return nullptr; }
	return CreateCameraShake(Definition, nullptr, TOptional<FVector>(SourceLocation), false, AmplitudeScale, FrequencyScale);
}

UIMGCameraShakeInstance* UIMGCameraComponent::CreateCameraShake(const UIMGCameraShakeDefinition* Definition, UObject* SourceOwner,
	TOptional<FVector> SourceLocation, bool bContinuous, float AmplitudeScale, float FrequencyScale)
{
	AActor* Target = GetTargetActor();
	if (!CanAcceptCameraShakeRequests())
	{
		return nullptr;
	}
	SynchronizeCameraShakeContext();

	FIMGCameraShakePlayRequest Request;
	Request.Outer = this;
	Request.World = GetWorld();
	Request.Definition = Definition;
	Request.SourceOwner = SourceOwner;
	Request.FallbackReference = GetComponentLocation();
	Request.TargetLocation = Target->GetActorLocation();
	Request.SourceLocation = SourceLocation;
	Request.AmplitudeScale = AmplitudeScale;
	Request.FrequencyScale = FrequencyScale;
	Request.bContinuous = bContinuous;
	return ShakePlayer.Create(Request);
}

bool UIMGCameraComponent::UpdateCameraShake(UIMGCameraShakeInstance* Shake, float AmplitudeScale, float FrequencyScale, bool bAutoStart)
{
	if (!CanAcceptCameraShakeRequests())
	{
		StopAllCameraShakes(true);
		return false;
	}
	SynchronizeCameraShakeContext();
	return ShakePlayer.Update(GetWorld(), Shake, AmplitudeScale, FrequencyScale, bAutoStart);
}

void UIMGCameraComponent::UpdateCameraShakes(float DeltaTime, const FIMGCameraModeView& CameraModeView, FMinimalViewInfo& DesiredView)
{
	if (!CanAcceptCameraShakeRequests() || !FMath::IsFinite(DeltaTime) || DeltaTime < 0.f)
	{
		StopAllCameraShakes(true);
		return;
	}
	SynchronizeCameraShakeContext();
	if (ShakePlayer.IsEmpty())
	{
		return;
	}
	const FVector TargetLocation = GetTargetActor()->GetActorLocation();
	auto ResolveCategoryScale = [&CameraModeView](const FGameplayTag& Category)
	{
		const float* CategoryScale = CameraModeView.CameraShakeCategoryScales.Find(Category);
		return CategoryScale ? *CategoryScale : CameraModeView.CameraShakeScale;
	};
	ShakePlayer.UpdateAndApply(GetWorld(), DeltaTime, TargetLocation, ResolveCategoryScale, DesiredView);
}
