#pragma once

#include "Camera/IMGCameraShake.h"
#include "Engine/EngineTypes.h"
#include "Templates/Function.h"
#include "UObject/Object.h"
#include "UObject/ObjectKey.h"
#include "IMGCameraShakeInstance.generated.h"

class AActor;
class UIMGCameraShakeDefinition;
class UWorld;
struct FDisplayDebugManager;
struct FGameplayTag;
struct FMinimalViewInfo;

/** Internal playback handle. Configuration belongs to a definition, never to an instance subclass. */
UCLASS(Transient, NotBlueprintable, BlueprintType, HideDropdown)
class IMAGINEGAME_API UIMGCameraShakeInstance : public UObject
{
	GENERATED_BODY()

public:
	UFUNCTION(BlueprintPure, Category = "Shake")
	bool IsContinuous() const { return bContinuous; }

	UFUNCTION(BlueprintPure, Category = "Shake")
	bool IsPlaying() const { return IsActive() && !IsFinished(); }

	UFUNCTION(BlueprintPure, Category = "Shake")
	bool IsReleasing() const { return bActive && State.IsReleasing(); }

	bool IsActive() const { return bActive; }
	bool IsFinished() const { return !bActive || !State.IsActive(); }

	float GetAmplitudeScale() const { return AmplitudeScale; }
	float GetFrequencyScale() const { return FrequencyScale; }
	double GetEnvelopeLevel() const { return bActive ? State.GetEnvelopeLevel() : 0.0; }
	double GetReleaseLevel() const { return bActive ? State.GetReleaseLevel() : 1.0; }
	float GetSpatialScale(const FVector& CameraLocation, const FVector& TargetLocation) const;
	const UIMGCameraShakeDefinition* GetDefinition() const { return Definition; }

private:
	friend struct FIMGCameraShakePlayer;

	void Start(const UIMGCameraShakeDefinition* InDefinition, bool bInContinuous, float InAmplitudeScale,
		float InFrequencyScale, int32 RandomSeed, UObject* InSourceOwner, TOptional<FVector> InSourceLocation,
		double InStartTime, uint64 InStartFrame);
	void UpdateScales(float InAmplitudeScale, float InFrequencyScale, bool bResume);
	void UpdateAndApply(float DeltaTime, float DynamicScale, FMinimalViewInfo& InOutView);
	void ApplyValues(float TotalScale, FMinimalViewInfo& InOutView) const;
	void Stop(bool bImmediately);
	void Teardown();

	void BindSourceOwner(UObject* Source);
	void UnbindSourceOwner();

	UFUNCTION()
	void HandleSourceActorEndPlay(AActor* Actor, EEndPlayReason::Type EndPlayReason);

	// Configuration and source identity.
	UPROPERTY(Transient)
	TObjectPtr<const UIMGCameraShakeDefinition> Definition;

	TWeakObjectPtr<UObject> SourceOwner;
	TWeakObjectPtr<AActor> SourceActor;
	TOptional<FVector> SourceLocation;
	bool bContinuous = false;
	bool bSourceEndedPlay = false;
	bool bSourceComponentHasBegunPlay = false;
	bool bSourceComponentWasActive = false;

	// Playback control and frame cache.
	float AmplitudeScale = 1.f;
	float FrequencyScale = 1.f;
	double StartTime = 0.0;
	uint64 StartFrame = MAX_uint64;
	uint64 LastUpdateFrame = MAX_uint64;
	bool bActive = false;
	bool bHasUpdatedView = false;

	// Runtime numeric state.
	FIMGCameraShakeSettings ActiveSettings;
	FIMGCameraShakeState State;
	TArray<double> Values;
};

struct IMAGINEGAME_API FIMGCameraShakePlayRequest
{
	UObject* Outer = nullptr;
	const UWorld* World = nullptr;
	const UIMGCameraShakeDefinition* Definition = nullptr;
	UObject* SourceOwner = nullptr;
	FVector FallbackReference = FVector::ZeroVector;
	FVector TargetLocation = FVector::ZeroVector;
	TOptional<FVector> SourceLocation;
	float AmplitudeScale = 1.f;
	float FrequencyScale = 1.f;
	bool bContinuous = false;
};

/** Shared shake scheduler owned by either a target camera component or a player camera manager. */
USTRUCT()
struct IMAGINEGAME_API FIMGCameraShakePlayer
{
	GENERATED_BODY()

	static bool IsValidSource(UObject* Source, const UWorld* ExpectedWorld, bool* bHasBegunPlay = nullptr, bool* bWasActive = nullptr);
	static bool AreValidScales(float Amplitude, float Frequency);

	UIMGCameraShakeInstance* Create(const FIMGCameraShakePlayRequest& Request);
	bool Update(const UWorld* World, UIMGCameraShakeInstance* Shake, float AmplitudeScale, float FrequencyScale, bool bAutoStart);
	void Stop(UIMGCameraShakeInstance* Shake, bool bImmediately);
	void StopFromSource(UObject* SourceOwner, bool bImmediately);
	void StopAll(bool bImmediately);
	void DiscardBeforeFrame(uint64 FrameCounter);
	void UpdateAndApply(const UWorld* World, float DeltaTime, const FVector& TargetLocation,
		TFunctionRef<float(const FGameplayTag&)> CategoryScaleResolver, FMinimalViewInfo& InOutView);
	void DrawDebug(FDisplayDebugManager& DisplayDebugManager, const TCHAR* Header) const;

	bool IsEmpty() const { return CameraShakes.IsEmpty(); }
	int32 Num() const { return CameraShakes.Num(); }

private:
	void RemoveInstance(UIMGCameraShakeInstance* Shake);

	UPROPERTY(Transient)
	TArray<TObjectPtr<UIMGCameraShakeInstance>> CameraShakes;

	// Cooldowns outlive finished instances without retaining their configuration assets.
	TMap<TObjectKey<const UIMGCameraShakeDefinition>, double> LastShakeStartTimes;
	TOptional<FVector> ReferenceLocation;
};
