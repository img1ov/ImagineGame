#include "Camera/IMGCameraShakeInstance.h"

#include "Camera/CameraTypes.h"
#include "Camera/IMGCameraShakeDefinition.h"
#include "Components/ActorComponent.h"
#include "CoreGlobals.h"
#include "Engine/Canvas.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "IMGLogChannels.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(IMGCameraShakeInstance)

namespace
{
	constexpr double DefaultAspectRatio = 16.0 / 9.0;
	constexpr double MinFieldOfViewDeg = 5.0;
	constexpr double MaxFieldOfViewDeg = 170.0;
	constexpr double MaxVerticalZoomFovDeg = 179.0;
	constexpr double MaxShakePitchDeg = 89.9;

	float ComputeSpatialScale(const UIMGCameraShakeDefinition* Definition, const TOptional<FVector>& SourceLocation,
		const FVector& CameraLocation, const FVector& TargetLocation)
	{
		if (!SourceLocation.IsSet()) { return 1.f; }
		if (!Definition) { return 0.f; }
		const double Distance = FVector::Distance(CameraLocation, *SourceLocation);
		const double Ratio = FMath::Clamp((Definition->OuterRadius - Distance) / (Definition->OuterRadius - Definition->InnerRadius), 0.0, 1.0);
		const double SmoothRatio = 0.5 * (1.0 - FMath::Cos(UE_PI * Ratio));
		const double DistanceScale = 1.0 - FMath::Cos(UE_HALF_PI * SmoothRatio);
		const double TargetDistance = FVector::Distance(CameraLocation, TargetLocation);
		const double TargetScale = Definition->IdealTargetDistance > 0.f && TargetDistance > Definition->IdealTargetDistance
			? FMath::Sqrt(Definition->IdealTargetDistance / TargetDistance) : 1.0;
		return float(DistanceScale * TargetScale);
	}
}

void UIMGCameraShakeInstance::Start(const UIMGCameraShakeDefinition* InDefinition, bool bInContinuous,
	float InAmplitudeScale, float InFrequencyScale, int32 RandomSeed, UObject* InSourceOwner,
	TOptional<FVector> InSourceLocation, double InStartTime, uint64 InStartFrame)
{
	Teardown();
	if (!IsValid(InDefinition))
	{
		return;
	}
	Definition = InDefinition;
	bContinuous = bInContinuous;
	SourceLocation = InSourceLocation;
	AmplitudeScale = InAmplitudeScale;
	FrequencyScale = InFrequencyScale;
	StartTime = InStartTime;
	StartFrame = InStartFrame;
	LastUpdateFrame = MAX_uint64;
	bHasUpdatedView = false;

	ActiveSettings = InDefinition->Settings;
	if (bContinuous)
	{
		ActiveSettings.MakeContinuous();
		BindSourceOwner(InSourceOwner);
	}
	State.Start(ActiveSettings, RandomSeed);
	bActive = State.IsActive();
}

void UIMGCameraShakeInstance::UpdateScales(float InAmplitudeScale, float InFrequencyScale, bool bResume)
{
	AmplitudeScale = InAmplitudeScale;
	FrequencyScale = InFrequencyScale;
	if (bActive && bResume)
	{
		State.AutoStart(ActiveSettings);
	}
}

void UIMGCameraShakeInstance::UpdateAndApply(float DeltaTime, float DynamicScale, FMinimalViewInfo& InOutView)
{
	if (!bActive)
	{
		return;
	}
	const float TotalScale = AmplitudeScale * DynamicScale;
	if (!FMath::IsFinite(AmplitudeScale) || !FMath::IsFinite(DynamicScale) || !FMath::IsFinite(TotalScale)
		|| AmplitudeScale < 0.f || DynamicScale < 0.f)
	{
		Stop(true);
		return;
	}
	// A repeated view query can reapply the sample but cannot advance this instance's clock twice.
	if (LastUpdateFrame != GFrameCounter)
	{
		State.Update(DeltaTime, FrequencyScale, ActiveSettings, Values);
		LastUpdateFrame = GFrameCounter;
	}
	if (!State.IsActive())
	{
		bActive = false;
		Values.Reset();
		return;
	}
	ApplyValues(TotalScale, InOutView);
}

void UIMGCameraShakeInstance::ApplyValues(float TotalScale, FMinimalViewInfo& InOutView) const
{
	if (!FMath::IsFinite(TotalScale) || TotalScale <= 0.f || Values.Num() != ActiveSettings.Components.Num())
	{
		return;
	}
	const FVector OriginalLocation = InOutView.Location;
	const FRotator OriginalRotation = InOutView.Rotation;
	const float OriginalFov = InOutView.FOV;

	for (int32 Index = 0; Index < Values.Num(); ++Index)
	{
		const double Value = Values[Index] * TotalScale;
		if (!FMath::IsFinite(Value))
		{
			continue;
		}
		switch (ActiveSettings.Components[Index].Component)
		{
		case EIMGCameraShakeComponent::WorldLocationX: InOutView.Location.X += Value; break;
		case EIMGCameraShakeComponent::WorldLocationY: InOutView.Location.Y += Value; break;
		case EIMGCameraShakeComponent::WorldLocationZ: InOutView.Location.Z += Value; break;
		case EIMGCameraShakeComponent::CameraLocationX: InOutView.Location += InOutView.Rotation.RotateVector(FVector(Value, 0.0, 0.0)); break;
		case EIMGCameraShakeComponent::CameraLocationY: InOutView.Location += InOutView.Rotation.RotateVector(FVector(0.0, Value, 0.0)); break;
		case EIMGCameraShakeComponent::CameraLocationZ: InOutView.Location += InOutView.Rotation.RotateVector(FVector(0.0, 0.0, Value)); break;
		case EIMGCameraShakeComponent::Pitch:
			InOutView.Rotation = (InOutView.Rotation.Quaternion() * FRotator(Value, 0.0, 0.0).Quaternion()).Rotator();
			break;
		case EIMGCameraShakeComponent::Yaw: InOutView.Rotation.Yaw = FRotator::NormalizeAxis(InOutView.Rotation.Yaw + Value); break;
		case EIMGCameraShakeComponent::Roll: InOutView.Rotation.Roll = FRotator::NormalizeAxis(InOutView.Rotation.Roll + Value); break;
		case EIMGCameraShakeComponent::FieldOfView:
			InOutView.FOV = float(FMath::Clamp(double(InOutView.FOV) + Value, MinFieldOfViewDeg, MaxFieldOfViewDeg));
			break;
		case EIMGCameraShakeComponent::ZoomFactor:
			if (1.0 + Value > UE_SMALL_NUMBER)
			{
				const double Aspect = FMath::IsFinite(InOutView.AspectRatio) && InOutView.AspectRatio > UE_SMALL_NUMBER
					? double(InOutView.AspectRatio) : DefaultAspectRatio;
				const double VerticalFov = 2.0 * FMath::Atan(FMath::Tan(FMath::DegreesToRadians(InOutView.FOV) * 0.5) / Aspect);
				const double ZoomedFov = FMath::Clamp(VerticalFov / (1.0 + Value), 0.0, FMath::DegreesToRadians(MaxVerticalZoomFovDeg));
				InOutView.FOV = float(FMath::Clamp(FMath::RadiansToDegrees(2.0 * FMath::Atan(FMath::Tan(ZoomedFov * 0.5) * Aspect)),
					MinFieldOfViewDeg, MaxFieldOfViewDeg));
			}
			break;
		}
	}
	InOutView.Rotation.Pitch = FMath::ClampAngle(InOutView.Rotation.Pitch, -MaxShakePitchDeg, MaxShakePitchDeg);
	if (InOutView.Location.ContainsNaN() || InOutView.Rotation.ContainsNaN() || !FMath::IsFinite(InOutView.FOV))
	{
		InOutView.Location = OriginalLocation;
		InOutView.Rotation = OriginalRotation;
		InOutView.FOV = OriginalFov;
	}
}

void UIMGCameraShakeInstance::Stop(bool bImmediately)
{
	if (!bActive)
	{
		return;
	}
	if (bImmediately || !ActiveSettings.bUseEnvelope || ActiveSettings.Envelope.ReleaseTime <= 0.f)
	{
		bActive = false;
		State.Reset();
		Values.Reset();
	}
	else
	{
		State.Release();
		if (!State.IsActive())
		{
			bActive = false;
			Values.Reset();
		}
	}
}

void UIMGCameraShakeInstance::Teardown()
{
	UnbindSourceOwner();
	bActive = false;
	State.Reset();
	Values.Reset();
	LastUpdateFrame = MAX_uint64;
}

void UIMGCameraShakeInstance::BindSourceOwner(UObject* Source)
{
	UnbindSourceOwner();
	SourceOwner = Source;
	bSourceEndedPlay = false;
	UActorComponent* Component = Cast<UActorComponent>(Source);
	bSourceComponentHasBegunPlay = Component && Component->HasBegunPlay();
	bSourceComponentWasActive = Component && Component->IsActive();
	AActor* Actor = Component ? Component->GetOwner() : Cast<AActor>(Source);
	if (!Actor && IsValid(Source))
	{
		Actor = Source->GetTypedOuter<AActor>();
	}
	if (IsValid(Actor))
	{
		SourceActor = Actor;
		Actor->OnEndPlay.AddUniqueDynamic(this, &ThisClass::HandleSourceActorEndPlay);
	}
}

void UIMGCameraShakeInstance::UnbindSourceOwner()
{
	if (AActor* Actor = SourceActor.Get())
	{
		Actor->OnEndPlay.RemoveDynamic(this, &ThisClass::HandleSourceActorEndPlay);
	}
	SourceActor.Reset();
}

void UIMGCameraShakeInstance::HandleSourceActorEndPlay(AActor*, EEndPlayReason::Type)
{
	bSourceEndedPlay = true;
	UnbindSourceOwner();
	if (IsActive() && !IsFinished())
	{
		Stop(false);
	}
}

float UIMGCameraShakeInstance::GetSpatialScale(const FVector& CameraLocation, const FVector& TargetLocation) const
{
	return ComputeSpatialScale(Definition, SourceLocation, CameraLocation, TargetLocation);
}

bool FIMGCameraShakePlayer::IsValidSource(UObject* Source, const UWorld* ExpectedWorld, bool* bHasBegunPlay, bool* bWasActive)
{
	if (!IsValid(Source))
	{
		return false;
	}
	if (ExpectedWorld)
	{
		if (const UWorld* SourceWorld = Source->GetWorld(); SourceWorld && SourceWorld != ExpectedWorld)
		{
			return false;
		}
	}
	if (const AActor* Actor = Cast<AActor>(Source))
	{
		return !Actor->IsActorBeingDestroyed();
	}
	const UActorComponent* Component = Cast<UActorComponent>(Source);
	if (!Component)
	{
		// Non-actor/component UObjects (such as instanced abilities or subobjects) still follow their owning Actor's lifetime.
		if (const AActor* OuterActor = Source->GetTypedOuter<AActor>())
		{
			return IsValid(OuterActor) && !OuterActor->IsActorBeingDestroyed();
		}
		return true;
	}
	if (!Component->IsRegistered() || !IsValid(Component->GetOwner()) || Component->GetOwner()->IsActorBeingDestroyed())
	{
		return false;
	}
	if (bHasBegunPlay)
	{
		if (*bHasBegunPlay && !Component->HasBegunPlay())
		{
			return false;
		}
		*bHasBegunPlay |= Component->HasBegunPlay();
	}
	if (bWasActive)
	{
		if (*bWasActive && !Component->IsActive())
		{
			return false;
		}
		*bWasActive |= Component->IsActive();
	}
	return true;
}

bool FIMGCameraShakePlayer::AreValidScales(float Amplitude, float Frequency)
{
	return FMath::IsFinite(Amplitude) && Amplitude >= 0.f && FMath::IsFinite(Frequency) && Frequency >= 0.f;
}

void FIMGCameraShakePlayer::RemoveInstance(UIMGCameraShakeInstance* Shake)
{
	if (!CameraShakes.RemoveSingle(Shake))
	{
		return;
	}
	if (IsValid(Shake))
	{
		Shake->Teardown();
	}
}

UIMGCameraShakeInstance* FIMGCameraShakePlayer::Create(const FIMGCameraShakePlayRequest& Request)
{
	if (!IsValid(Request.Outer) || !Request.World || !IsValid(Request.Definition)
		|| !AreValidScales(Request.AmplitudeScale, Request.FrequencyScale))
	{
		return nullptr;
	}
	if (Request.bContinuous && !IsValidSource(Request.SourceOwner, Request.World))
	{
		return nullptr;
	}
	if (Request.SourceLocation.IsSet() && Request.SourceLocation->ContainsNaN())
	{
		return nullptr;
	}
	if (!Request.Definition->IsValidForPlayback(Request.bContinuous, Request.SourceLocation.IsSet()))
	{
		UE_LOG(LogIMG, Warning, TEXT("Camera shake definition %s has invalid scheduling/pattern settings or no finite one-shot duration."),
			*GetNameSafe(Request.Definition));
		return nullptr;
	}

	const TArray<TObjectPtr<UIMGCameraShakeInstance>, TInlineAllocator<8>> Snapshot(CameraShakes);
	TArray<UIMGCameraShakeInstance*, TInlineAllocator<8>> Existing;
	for (UIMGCameraShakeInstance* Shake : Snapshot)
	{
		if (!IsValid(Shake))
		{
			CameraShakes.RemoveSingle(Shake);
			continue;
		}
		if (!Shake->IsActive() || Shake->IsFinished() || !IsValid(Shake->Definition))
		{
			RemoveInstance(Shake);
			continue;
		}
		if (Shake->Definition == Request.Definition)
		{
			if (Request.bContinuous && Shake->bContinuous && !Shake->bSourceEndedPlay
				&& Shake->SourceOwner.HasSameIndexAndSerialNumber(TWeakObjectPtr<UObject>(Request.SourceOwner)))
			{
				return Update(Request.World, Shake, Request.AmplitudeScale, Request.FrequencyScale, false) ? Shake : nullptr;
			}
			Existing.Add(Shake);
		}
	}

	const double Now = Request.World->GetTimeSeconds();
	for (auto It = LastShakeStartTimes.CreateIterator(); It; ++It)
	{
		if (!It.Key().ResolveObjectPtr())
		{
			It.RemoveCurrent();
		}
	}
	const TObjectKey<const UIMGCameraShakeDefinition> DefinitionKey(Request.Definition);
	if (const double* LastStart = LastShakeStartTimes.Find(DefinitionKey);
		LastStart && Now - *LastStart < Request.Definition->MinTimeBetweenInstances)
	{
		return nullptr;
	}

	const FVector Reference = ReferenceLocation.Get(Request.FallbackReference);
	auto EffectiveStrength = [&](const UIMGCameraShakeInstance* Shake)
	{
		return double(Shake->AmplitudeScale) * Shake->GetSpatialScale(Reference, Request.TargetLocation) * Shake->GetReleaseLevel();
	};
	const double NewStrength = double(Request.AmplitudeScale)
		* ComputeSpatialScale(Request.Definition, Request.SourceLocation, Reference, Request.TargetLocation);
	if (Request.SourceLocation.IsSet() && ReferenceLocation.IsSet() && NewStrength <= UE_SMALL_NUMBER)
	{
		return nullptr;
	}

	TArray<UIMGCameraShakeInstance*, TInlineAllocator<4>> Victims;
	while (Existing.Num() >= Request.Definition->MaxInstances)
	{
		int32 Index = 0;
		if (Request.Definition->Overflow == EIMGCameraShakeOverflow::ReplaceWeakest)
		{
			for (int32 Candidate = 1; Candidate < Existing.Num(); ++Candidate)
			{
				if (EffectiveStrength(Existing[Candidate]) < EffectiveStrength(Existing[Index]))
				{
					Index = Candidate;
				}
			}
			if (EffectiveStrength(Existing[Index]) >= NewStrength)
			{
				return nullptr;
			}
		}
		Victims.Add(Existing[Index]);
		Existing.RemoveAt(Index);
	}

	UIMGCameraShakeInstance* NewShake = NewObject<UIMGCameraShakeInstance>(Request.Outer);
	NewShake->Start(Request.Definition, Request.bContinuous, Request.AmplitudeScale, Request.FrequencyScale,
		FMath::Rand(), Request.SourceOwner, Request.SourceLocation, Now, GFrameCounter);
	if (NewShake->IsFinished()
		|| (Request.bContinuous && (NewShake->bSourceEndedPlay
			|| !IsValidSource(Request.SourceOwner, Request.World, &NewShake->bSourceComponentHasBegunPlay, &NewShake->bSourceComponentWasActive))))
	{
		NewShake->Teardown();
		return nullptr;
	}

	// Commit replacement only after the new instance has successfully initialized.
	for (UIMGCameraShakeInstance* Victim : Victims)
	{
		RemoveInstance(Victim);
	}
	CameraShakes.Add(NewShake);
	if (Request.Definition->MinTimeBetweenInstances > 0.f)
	{
		LastShakeStartTimes.Add(DefinitionKey, Now);
	}
	return NewShake;
}

bool FIMGCameraShakePlayer::Update(const UWorld* World, UIMGCameraShakeInstance* Shake, float AmplitudeScale, float FrequencyScale, bool bAutoStart)
{
	if (!IsValid(Shake) || !CameraShakes.Contains(Shake) || !Shake->IsActive() || Shake->IsFinished())
	{
		return false;
	}
	if (!IsValid(Shake->Definition))
	{
		RemoveInstance(Shake);
		return false;
	}
	if (Shake->bContinuous && !IsValidSource(Shake->SourceOwner.Get(), World,
		&Shake->bSourceComponentHasBegunPlay, &Shake->bSourceComponentWasActive))
	{
		Shake->bSourceEndedPlay = true;
	}
	if (!AreValidScales(AmplitudeScale, FrequencyScale) || (Shake->bContinuous && Shake->bSourceEndedPlay))
	{
		Stop(Shake, false);
		return false;
	}
	Shake->UpdateScales(AmplitudeScale, FrequencyScale, Shake->bContinuous || bAutoStart);
	return true;
}

void FIMGCameraShakePlayer::Stop(UIMGCameraShakeInstance* Shake, bool bImmediately)
{
	if (!IsValid(Shake) || !CameraShakes.Contains(Shake))
	{
		return;
	}
	if (bImmediately || !Shake->IsActive() || Shake->IsFinished())
	{
		RemoveInstance(Shake);
	}
	else
	{
		Shake->Stop(false);
		if (Shake->IsFinished())
		{
			RemoveInstance(Shake);
		}
	}
}

void FIMGCameraShakePlayer::StopFromSource(UObject* SourceOwner, bool bImmediately)
{
	if (!SourceOwner)
	{
		return;
	}
	const TWeakObjectPtr<UObject> SourceKey(SourceOwner);
	const TArray<TObjectPtr<UIMGCameraShakeInstance>, TInlineAllocator<8>> Snapshot(CameraShakes);
	for (UIMGCameraShakeInstance* Shake : Snapshot)
	{
		if (IsValid(Shake) && Shake->SourceOwner.HasSameIndexAndSerialNumber(SourceKey))
		{
			Stop(Shake, bImmediately);
		}
	}
}

void FIMGCameraShakePlayer::StopAll(bool bImmediately)
{
	const TArray<TObjectPtr<UIMGCameraShakeInstance>, TInlineAllocator<8>> Snapshot(CameraShakes);
	for (UIMGCameraShakeInstance* Shake : Snapshot)
	{
		Stop(Shake, bImmediately);
	}
	CameraShakes.RemoveAll([](const TObjectPtr<UIMGCameraShakeInstance>& Shake) { return !IsValid(Shake.Get()); });
	if (bImmediately)
	{
		ReferenceLocation.Reset();
		LastShakeStartTimes.Reset();
	}
}

void FIMGCameraShakePlayer::DiscardBeforeFrame(uint64 FrameCounter)
{
	ReferenceLocation.Reset();
	const TArray<TObjectPtr<UIMGCameraShakeInstance>, TInlineAllocator<8>> Snapshot(CameraShakes);
	for (UIMGCameraShakeInstance* Shake : Snapshot)
	{
		// Preserve requests made for the new frame after the discontinuity.
		if (!IsValid(Shake) || Shake->StartFrame != FrameCounter)
		{
			RemoveInstance(Shake);
		}
	}
}

void FIMGCameraShakePlayer::UpdateAndApply(const UWorld* World, float DeltaTime, const FVector& TargetLocation,
	TFunctionRef<float(const FGameplayTag&)> CategoryScaleResolver, FMinimalViewInfo& InOutView)
{
	if (!World || !FMath::IsFinite(DeltaTime) || DeltaTime < 0.f)
	{
		StopAll(true);
		return;
	}
	const FVector CurrentReference = InOutView.Location;
	ReferenceLocation = CurrentReference;
	if (CameraShakes.IsEmpty())
	{
		return;
	}
	const TArray<TObjectPtr<UIMGCameraShakeInstance>, TInlineAllocator<8>> Snapshot(CameraShakes);
	for (UIMGCameraShakeInstance* Shake : Snapshot)
	{
		if (!IsValid(Shake))
		{
			CameraShakes.RemoveSingle(Shake);
			continue;
		}
		if (!Shake->IsActive() || Shake->IsFinished() || !IsValid(Shake->Definition))
		{
			RemoveInstance(Shake);
			continue;
		}
		if (Shake->bContinuous && (Shake->bSourceEndedPlay
			|| !IsValidSource(Shake->SourceOwner.Get(), World, &Shake->bSourceComponentHasBegunPlay, &Shake->bSourceComponentWasActive)))
		{
			Shake->bSourceEndedPlay = true;
			Shake->Stop(false);
			if (Shake->IsFinished())
			{
				RemoveInstance(Shake);
				continue;
			}
		}
		const float CategoryScale = CategoryScaleResolver(Shake->Definition->ShakeCategory);
		const float Scale = CategoryScale * Shake->GetSpatialScale(CurrentReference, TargetLocation);
		float StepTime = DeltaTime;
		if (!Shake->bHasUpdatedView)
		{
			// Requests can precede the first rendered view; elapsed finite effects must expire instead of replaying late.
			const double Age = FMath::Max(0.0, World->GetTimeSeconds() - Shake->StartTime);
			StepTime = float(FMath::Max(double(DeltaTime), FMath::Min(Age, double(MAX_flt))));
			Shake->bHasUpdatedView = true;
		}
		Shake->UpdateAndApply(StepTime, FMath::IsFinite(Scale) ? FMath::Max(0.f, Scale) : 0.f, InOutView);
		if (Shake->IsFinished())
		{
			RemoveInstance(Shake);
		}
	}
}

void FIMGCameraShakePlayer::DrawDebug(FDisplayDebugManager& DisplayDebugManager, const TCHAR* Header) const
{
	DisplayDebugManager.DrawString(FString::Printf(TEXT("   %s: %d"), Header, CameraShakes.Num()));
	for (const UIMGCameraShakeInstance* Shake : CameraShakes)
	{
		if (IsValid(Shake) && IsValid(Shake->GetDefinition()))
		{
			DisplayDebugManager.DrawString(FString::Printf(TEXT("      %s [%s]: envelope %.3f, scale %.2f, frequency %.2f, %s"),
				*GetNameSafe(Shake->GetDefinition()), *Shake->GetDefinition()->ShakeCategory.ToString(),
				Shake->GetEnvelopeLevel(), Shake->GetAmplitudeScale(), Shake->GetFrequencyScale(),
				Shake->IsReleasing() ? TEXT("releasing") : Shake->IsContinuous() ? TEXT("continuous") : TEXT("one-shot")));
		}
	}
}
