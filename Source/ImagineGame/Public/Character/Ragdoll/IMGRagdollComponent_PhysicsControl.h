#pragma once

#include "Character/Ragdoll/IMGRagdollComponent.h"
#include "IMGRagdollComponent_PhysicsControl.generated.h"

class UPhysicsControlAsset;
class UPhysicsControlComponent;

/** PhysicsControl binding only. Session, sampling, correction and resource sequencing stay in the base executor. */
UCLASS(BlueprintType, Blueprintable, ClassGroup = (Movement), meta = (BlueprintSpawnableComponent))
class IMAGINEGAME_API UIMGRagdollComponent_PhysicsControl : public UIMGRagdollComponent
{
	GENERATED_BODY()

public:
	UIMGRagdollComponent_PhysicsControl(const FObjectInitializer& ObjectInitializer);
	virtual ~UIMGRagdollComponent_PhysicsControl() override;
	/** Local execution resource; neither this component nor its controls are a second network authority. */
	UFUNCTION(BlueprintPure, Category = "IMG|Ragdoll|PhysicsControl")
	UPhysicsControlComponent* GetPhysicsControlComponent() const;

protected:
	/** A hard reference makes the setup available with the component class, before the entry frame. */
	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "IMG|Ragdoll|PhysicsControl")
	TObjectPtr<UPhysicsControlAsset> ControlAsset;

	UPROPERTY(EditAnywhere, Category = "IMG|Ragdoll|PhysicsControl", meta = (UseComponentPicker, AllowedClasses = "/Script/PhysicsControl.PhysicsControlComponent"))
	FComponentReference ControlComponent;

	/** Reuse the sole empty control component when unassigned; otherwise create a dedicated local one. */
	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "IMG|Ragdoll|PhysicsControl")
	bool bAutoCreateControlComponent = true;

	/** PCA profile used while active and outside a ragdoll session. None leaves the normal mesh untouched. */
	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "IMG|Ragdoll|PhysicsControl")
	FName DefaultProfile = TEXT("PhysicalAnimation");

	/** Optional runtime joint profile. None preserves the PA's authored constraints. */
	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "IMG|Ragdoll|PhysicsControl")
	FName PhysicalAnimationConstraintProfile;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "IMG|Ragdoll|PhysicsControl")
	TArray<FName> LeftLegBones = { TEXT("thigh_l"), TEXT("calf_l"), TEXT("foot_l") };

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "IMG|Ragdoll|PhysicsControl")
	TArray<FName> RightLegBones = { TEXT("thigh_r"), TEXT("calf_r"), TEXT("foot_r") };

	/** None uses the PCA's initial configuration. This profile is applied before the simulation override below. */
	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "IMG|Ragdoll|PhysicsControl")
	FName RagdollProfile;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "IMG|Ragdoll|PhysicsControl")
	FName SimulatedBodyModifierSet = TEXT("All");

	/** Free the body from world pose pins; parent-space controls can retain configured active strength. */
	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "IMG|Ragdoll|PhysicsControl")
	FName DisabledControlSet = TEXT("WorldSpace");

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "IMG|Ragdoll|PhysicsControl")
	TArray<FName> RequiredControlSets;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "IMG|Ragdoll|PhysicsControl")
	TArray<FName> RequiredBodyModifierSets;

	virtual bool WantsDefaultBodySimulation() const override;
	virtual void UpdateDefaultBodySimulation(float DeltaTime) override;
	virtual void StopDefaultBodySimulation(bool bRestoreBodies = true) override;
	virtual bool CanExecuteBody(USkeletalMeshComponent& Mesh) const override;
	virtual bool StartBodySimulation(USkeletalMeshComponent& Mesh) override;
	virtual bool IsBodySimulationValid() const override;
	virtual void UpdateBodySimulation(float DeltaTime) override;
	virtual void StopBodySimulation(USkeletalMeshComponent& Mesh) override;
	virtual void ReleaseBodyResources() override;

private:
	bool HasExplicitControlComponent() const;
	bool ResolveControlComponent();
	bool CreateControls(USkeletalMeshComponent& Mesh, FName Profile);
	bool UpdateControlSimulation(USkeletalMeshComponent& Mesh, float DeltaTime);
	bool HasValidControls() const;
	bool StartDefaultBodySimulation(USkeletalMeshComponent& Mesh);
	bool ApplyPhysicalAnimationMesh(USkeletalMeshComponent& Mesh);
	void RestoreDefaultMesh(USkeletalMeshComponent& Mesh, bool bRestoreBodies);
	void ClearControls();
	bool ValidateCreatedControls() const;

	struct FControlSetupState
	{
		TSoftObjectPtr<UPhysicsControlAsset> PreviousControlAsset;
		TSoftObjectPtr<UPhysicsControlAsset> ActiveControlAsset;
		TArray<FName> OwnedControls;
		TArray<FName> OwnedModifiers;
		bool bCreatedControlComponent = false;
		bool bOwnsControlSetup = false;
		bool bControlsVerified = false;
		bool bPreviousTickEnabled = false;
	};

	struct FDefaultPhysicalAnimationState
	{
		FBodyStartFailureRecord Identity;
		TSharedPtr<FSavedMeshBodyState> SavedMeshState;
		TArray<TPair<FName, FName>> LegCollisionPairs;
		TWeakObjectPtr<UPhysicsControlAsset> ControlAsset;
		FName AppliedProfile;
		FName AppliedConstraintProfile;
		bool bProfileApplied = false;
		bool bSetupFailed = false;
		bool bChangingProfile = false;
		bool bBodiesInvalidated = false;

		bool MatchesSetup(const USkeletalMeshComponent& Mesh, const UPhysicsControlAsset* Asset,
			FName Profile, FName ConstraintProfile) const;
		void ResetMetadata();
	};

	UPROPERTY(Transient)
	TObjectPtr<UPhysicsControlComponent> RuntimeControlComponent;

	FControlSetupState ControlSetup;
	// Ambient PhysicalAnimation runs outside ragdoll sessions and restores cleanly before ragdoll capture.
	FDefaultPhysicalAnimationState DefaultState;
};
