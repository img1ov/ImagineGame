#include "Character/Ragdoll/IMGRagdollComponent_PhysicsControl.h"

#include "Components/SkeletalMeshComponent.h"
#include "Engine/CollisionProfile.h"
#include "GameFramework/Actor.h"
#include "GameFramework/Character.h"
#include "PhysicsControlAsset.h"
#include "PhysicsControlComponent.h"
#include "PhysicsEngine/BodyInstance.h"
#include "PhysicsEngine/PhysicsAsset.h"
#include "Chaos/Collision/CollisionConstraintFlags.h"
#include "Chaos/Collision/SpatialAccelerationBroadPhase.h"
#include "PBDRigidsSolver.h"
#include "PhysicsProxy/SingleParticlePhysicsProxy.h"
#include "Templates/UnrealTemplate.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(IMGRagdollComponent_PhysicsControl)

namespace IMGRagdollPhysicsControl
{
	const FName PhysicalAnimationProfile = TEXT("PhysicalAnimation");
	const FName RagdollProfile = TEXT("Ragdoll");

	bool IsControlComponentEmpty(const UPhysicsControlComponent& Control)
	{
		return Control.GetAllControlNames().IsEmpty() && Control.GetAllBodyModifierNames().IsEmpty();
	}

	bool SetLegCollisionEnabled(USkeletalMeshComponent& Mesh, FName LeftBone,
		const TArray<FName>& RightBones, bool bEnable)
	{
		const auto ResolveHandle = [&Mesh](FName Bone) -> FPhysicsActorHandle
		{
			const FBodyInstance* Body = Mesh.GetBodyInstance(Bone);
			const FPhysicsActorHandle Handle = Body ? Body->GetPhysicsActor() : nullptr;
			return Handle && Handle->GetParticle_LowLevel() && Handle->GetParticle_LowLevel()->CastToRigidParticle()
				? Handle : nullptr;
		};
		const FPhysicsActorHandle LeftHandle = ResolveHandle(LeftBone);
		Chaos::FPhysicsSolver* Solver = LeftHandle ? LeftHandle->GetSolver<Chaos::FPhysicsSolver>() : nullptr;
		if (!Solver)
		{
			return false;
		}
		TArray<FPhysicsActorHandle> RightHandles;
		RightHandles.Reserve(RightBones.Num());
		for (const FName Bone : RightBones)
		{
			const FPhysicsActorHandle Handle = ResolveHandle(Bone);
			if (!Handle || Handle->GetSolver<Chaos::FPhysicsSolver>() != Solver)
			{
				return false;
			}
			if (Handle != LeftHandle)
			{
				RightHandles.Add(Handle);
			}
		}
		// Balance per-pair ignore counts; the actor-wide removal API would erase other owners' filters.
		Solver->EnqueueCommandImmediate([LeftHandle, RightHandles = MoveTemp(RightHandles), bEnable]()
		{
			Chaos::FGeometryParticleHandle* Left = LeftHandle->GetHandle_LowLevel();
			Chaos::FPhysicsSolver* PhysicsSolver = LeftHandle->GetSolver<Chaos::FPhysicsSolver>();
			if (!Left || !PhysicsSolver)
			{
				return;
			}
			auto& IgnoreManager = PhysicsSolver->GetEvolution()->GetBroadPhase().GetIgnoreCollisionManager();
			for (const FPhysicsActorHandle Handle : RightHandles)
			{
				if (Chaos::FGeometryParticleHandle* Right = Handle->GetHandle_LowLevel())
				{
					if (bEnable)
					{
						IgnoreManager.RemoveIgnoreCollisions(Left, Right);
					}
					else
					{
						IgnoreManager.AddIgnoreCollisions(Left, Right);
					}
				}
			}
		});
		return true;
	}

}

UPhysicsControlComponent* UIMGRagdollComponent_PhysicsControl::GetPhysicsControlComponent() const
{
	return RuntimeControlComponent;
}

bool UIMGRagdollComponent_PhysicsControl::WantsDefaultBodySimulation() const
{
	return ControlAsset && !DefaultProfile.IsNone();
}

bool UIMGRagdollComponent_PhysicsControl::StartDefaultBodySimulation(USkeletalMeshComponent& Mesh)
{
	const ACharacter* OwnerCharacter = Cast<ACharacter>(GetOwner());
	FCollisionResponseTemplate CollisionTemplate;
	if (!OwnerCharacter
		|| !UCollisionProfile::Get()->GetProfileTemplate(BodyCollisionProfile, CollisionTemplate)
		|| !CollisionEnabledHasPhysics(CollisionTemplate.CollisionEnabled)
		|| !ControlAsset || !ControlAsset->Profiles.Contains(DefaultProfile))
	{
		return false;
	}

	TGuardValue<bool> ChangingProfile(bChangingDefaultProfile, true);
	DefaultBodyIdentity.Record(0, Mesh);
	SavedDefaultMeshState.Capture(Mesh, *OwnerCharacter);
	bDefaultProfileApplied = true;
	// Animation targets must stay relative to the capsule, not chase a simulated pelvis moving the mesh.
	Mesh.PhysicsTransformUpdateMode = EPhysicsTransformUpdateMode::ComponentTransformIsKinematic;
	if (Mesh.IsNetMode(NM_DedicatedServer) && !Mesh.bEnablePhysicsOnDedicatedServer)
	{
		if (!bEnableDedicatedServerPhysics)
		{
			return false;
		}
		Mesh.bEnablePhysicsOnDedicatedServer = true;
		Mesh.RecreatePhysicsState();
	}
	Mesh.SetCollisionProfileName(BodyCollisionProfile, false);
	Mesh.VisibilityBasedAnimTickOption = EVisibilityBasedAnimTickOption::AlwaysTickPoseAndRefreshBones;
	Mesh.bEnableUpdateRateOptimizations = false;
	Mesh.bNoSkeletonUpdate = false;
	Mesh.SetComponentTickEnabled(true);
	// Any recreation above belongs to this setup, before controls or pair filters exist.
	bDefaultBodiesInvalidated = false;
	DefaultBodyIdentity.Record(0, Mesh);
	DefaultControlAsset = ControlAsset;
	AppliedDefaultProfile = DefaultProfile;
	AppliedConstraintProfile = PhysicalAnimationConstraintProfile;
	Mesh.UpdateKinematicBonesToAnim(Mesh.GetComponentSpaceTransforms(), ETeleportType::TeleportPhysics,
		/*bNeedsSkinning=*/false, EAllowKinematicDeferral::DisallowDeferral);

	if (DefaultProfile == IMGRagdollPhysicsControl::PhysicalAnimationProfile && !ApplyPhysicalAnimationMesh(Mesh))
	{
		return false;
	}
	if (!CreateControls(Mesh, DefaultProfile))
	{
		return false;
	}
	UpdateBodySimulation(0.f);
	FSavedMeshBodyState::RefreshPhysicsBlending(Mesh);
	return !bDefaultBodiesInvalidated && HasValidControls();
}

void UIMGRagdollComponent_PhysicsControl::UpdateDefaultBodySimulation(float DeltaTime)
{
	const ACharacter* OwnerCharacter = Cast<ACharacter>(GetOwner());
	USkeletalMeshComponent* Mesh = OwnerCharacter ? OwnerCharacter->GetMesh() : nullptr;
	if (!IsValid(Mesh) || !Mesh->IsRegistered() || Mesh->IsBeingDestroyed()
		|| !Mesh->GetSkeletalMeshAsset() || !Mesh->GetPhysicsAsset()
		|| Mesh->GetPhysicsAsset()->FindBodyIndex(PelvisBone) == INDEX_NONE)
	{
		StopDefaultBodySimulation();
		return;
	}

	const bool bSameSetup = DefaultBodyIdentity.Matches(0, *Mesh)
		&& DefaultControlAsset.Get() == ControlAsset.Get()
		&& AppliedDefaultProfile == DefaultProfile
		&& AppliedConstraintProfile == PhysicalAnimationConstraintProfile;
	if (bSameSetup && !bDefaultBodiesInvalidated)
	{
		if (bDefaultSetupFailed)
		{
			return;
		}
		if (bDefaultProfileApplied && HasValidControls())
		{
			UpdateBodySimulation(DeltaTime);
			return;
		}
	}

	StopDefaultBodySimulation();
	Mesh->HandleExistingParallelEvaluationTask(true, true);
	if (!ShouldRunDefaultBodySimulation())
	{
		return;
	}
	if (!StartDefaultBodySimulation(*Mesh))
	{
		StopDefaultBodySimulation();
		DefaultBodyIdentity.Record(0, *Mesh);
		DefaultControlAsset = ControlAsset;
		AppliedDefaultProfile = DefaultProfile;
		AppliedConstraintProfile = PhysicalAnimationConstraintProfile;
		bDefaultSetupFailed = true;
		SetBodyIssue(EIMGRagdollBodyIssue::PhysicsControlSetupFailed);
	}
}

bool UIMGRagdollComponent_PhysicsControl::ApplyPhysicalAnimationMesh(USkeletalMeshComponent& Mesh)
{
	const UPhysicsAsset* PhysicsAsset = Mesh.GetPhysicsAsset();
	// PhysicsControl can widen these limits while following animation, even without a profile override.
	for (int32 Index = 0; Index < Mesh.Constraints.Num(); ++Index)
	{
		if (const FConstraintInstance* Constraint = Mesh.Constraints[Index])
		{
			SavedDefaultConstraintProfiles.Add(Index, Constraint->ProfileInstance);
		}
	}
	if (!PhysicalAnimationConstraintProfile.IsNone())
	{
		Mesh.SetConstraintProfileForAll(PhysicalAnimationConstraintProfile, false);
	}

	// Validate the complete bone configuration before adding any pair filters.
	for (const TArray<FName>* Bones : { &LeftLegBones, &RightLegBones })
	{
		for (const FName Bone : *Bones)
		{
			const FBodyInstance* Body = Bone.IsNone() ? nullptr : Mesh.GetBodyInstance(Bone);
			if (!Body || !Body->IsValidBodyInstance())
			{
				return false;
			}
		}
	}
	for (const FName LeftBone : LeftLegBones)
	{
		if (DefaultLegCollisionPairs.Contains(LeftBone))
		{
			continue;
		}
		TArray<FName> RightBones;
		const int32 LeftIndex = PhysicsAsset->FindBodyIndex(LeftBone);
		for (const FName RightBone : RightLegBones)
		{
			const int32 RightIndex = PhysicsAsset->FindBodyIndex(RightBone);
			if (LeftIndex != INDEX_NONE && RightIndex != INDEX_NONE
				&& LeftIndex != RightIndex && PhysicsAsset->IsCollisionEnabled(LeftIndex, RightIndex))
			{
				RightBones.AddUnique(RightBone);
			}
		}
		if (!RightBones.IsEmpty())
		{
			if (!IMGRagdollPhysicsControl::SetLegCollisionEnabled(Mesh, LeftBone, RightBones, false))
			{
				return false;
			}
			DefaultLegCollisionPairs.Add(LeftBone, MoveTemp(RightBones));
		}
	}
	return true;
}

void UIMGRagdollComponent_PhysicsControl::RestoreDefaultMesh(USkeletalMeshComponent& Mesh, bool bRestoreBodies)
{
	if (bRestoreBodies)
	{
		for (const auto& Pair : DefaultLegCollisionPairs)
		{
			IMGRagdollPhysicsControl::SetLegCollisionEnabled(Mesh, Pair.Key, Pair.Value, true);
		}
		for (const auto& Pair : SavedDefaultConstraintProfiles)
		{
			if (Mesh.Constraints.IsValidIndex(Pair.Key) && Mesh.Constraints[Pair.Key])
			{
				Mesh.Constraints[Pair.Key]->CopyProfilePropertiesFrom(Pair.Value);
			}
		}
	}
	SavedDefaultMeshState.Restore(Mesh, Cast<ACharacter>(GetOwner()), BodyCollisionProfile, bRestoreBodies);
}

void UIMGRagdollComponent_PhysicsControl::StopDefaultBodySimulation(bool bRestoreBodies)
{
	if (bChangingDefaultProfile)
	{
		bDefaultBodiesInvalidated |= !bRestoreBodies;
		return;
	}
	TGuardValue<bool> ChangingProfile(bChangingDefaultProfile, true);
	if (bDefaultProfileApplied)
	{
		USkeletalMeshComponent* Mesh = DefaultBodyIdentity.Mesh.Get();
		bool bRestoreCurrentBodies = bRestoreBodies && !bDefaultBodiesInvalidated
			&& IsValid(Mesh) && !Mesh->IsBeingDestroyed() && DefaultBodyIdentity.Matches(0, *Mesh);
		if (bRestoreCurrentBodies && GetRagdollPhase() == EIMGRagdollPhase::Simulating
			&& Mesh->IsSimulatingPhysics(PelvisBone))
		{
			Mesh->HandleExistingParallelEvaluationTask(true, true);
			bRestoreCurrentBodies = !bDefaultBodiesInvalidated && IsValid(Mesh)
				&& !Mesh->IsBeingDestroyed() && DefaultBodyIdentity.Matches(0, *Mesh);
			if (bRestoreCurrentBodies && IsActive() && GetRagdollPhase() == EIMGRagdollPhase::Simulating)
			{
				CaptureRestartPose(Mesh);
			}
		}
		bDefaultProfileApplied = false;
		ClearControls();
		if (IsValid(Mesh) && !Mesh->IsBeingDestroyed())
		{
			RestoreDefaultMesh(*Mesh, bRestoreCurrentBodies);
		}
	}
	DefaultBodyIdentity.Reset();
	SavedDefaultMeshState.Reset();
	SavedDefaultConstraintProfiles.Reset();
	DefaultLegCollisionPairs.Reset();
	DefaultControlAsset.Reset();
	AppliedDefaultProfile = NAME_None;
	AppliedConstraintProfile = NAME_None;
	bDefaultSetupFailed = false;
	bDefaultBodiesInvalidated = false;
}

bool UIMGRagdollComponent_PhysicsControl::HasExplicitControlComponent() const
{
	return !ControlComponent.ComponentProperty.IsNone()
		|| !ControlComponent.PathToComponent.IsEmpty()
		|| ControlComponent.OverrideComponent.IsValid()
		|| ControlComponent.OtherActor.IsValid();
}

bool UIMGRagdollComponent_PhysicsControl::CanExecuteBody(USkeletalMeshComponent& Mesh) const
{
	if (!Super::CanExecuteBody(Mesh)
		|| !ControlAsset
		|| SimulatedBodyModifierSet.IsNone()
		|| (!RagdollProfile.IsNone() && !ControlAsset->Profiles.Contains(RagdollProfile)))
	{
		return false;
	}

	if (bOwnsControlSetup && HasValidControls())
	{
		return true;
	}

	if (HasExplicitControlComponent())
	{
		const UPhysicsControlComponent* Control = Cast<UPhysicsControlComponent>(ControlComponent.GetComponent(GetOwner()));
		return IsValid(Control)
			&& Control->GetOwner() == GetOwner()
			&& Control->IsRegistered()
			&& !Control->IsBeingDestroyed()
			&& IMGRagdollPhysicsControl::IsControlComponentEmpty(*Control);
	}

	if (bAutoCreateControlComponent)
	{
		return true;
	}

	TArray<UPhysicsControlComponent*> Candidates;
	GetOwner()->GetComponents(Candidates);
	int32 AvailableCount = 0;
	for (const UPhysicsControlComponent* Control : Candidates)
	{
		if (IsValid(Control)
			&& Control->IsRegistered()
			&& !Control->IsBeingDestroyed()
			&& IMGRagdollPhysicsControl::IsControlComponentEmpty(*Control))
		{
			++AvailableCount;
		}
	}
	return AvailableCount == 1;
}

bool UIMGRagdollComponent_PhysicsControl::ResolveControlComponent()
{
	if (IsValid(RuntimeControlComponent)
		&& RuntimeControlComponent->IsRegistered()
		&& !RuntimeControlComponent->IsBeingDestroyed())
	{
		return true;
	}

	if (bCreatedControlComponent
		&& IsValid(RuntimeControlComponent)
		&& IMGRagdollPhysicsControl::IsControlComponentEmpty(*RuntimeControlComponent))
	{
		GetOwner()->RemoveInstanceComponent(RuntimeControlComponent);
		RuntimeControlComponent->DestroyComponent();
	}
	RuntimeControlComponent = nullptr;
	bCreatedControlComponent = false;

	if (HasExplicitControlComponent())
	{
		RuntimeControlComponent = Cast<UPhysicsControlComponent>(ControlComponent.GetComponent(GetOwner()));
		if (!IsValid(RuntimeControlComponent)
			|| RuntimeControlComponent->GetOwner() != GetOwner()
			|| !RuntimeControlComponent->IsRegistered()
			|| RuntimeControlComponent->IsBeingDestroyed())
		{
			RuntimeControlComponent = nullptr;
			SetBodyIssue(EIMGRagdollBodyIssue::InvalidPhysicsControlComponent);
			return false;
		}
	}
	else
	{
		TArray<UPhysicsControlComponent*> Candidates;
		GetOwner()->GetComponents(Candidates);
		for (UPhysicsControlComponent* Candidate : Candidates)
		{
			if (!IsValid(Candidate)
				|| !Candidate->IsRegistered()
				|| Candidate->IsBeingDestroyed()
				|| !IMGRagdollPhysicsControl::IsControlComponentEmpty(*Candidate))
			{
				continue;
			}
			if (RuntimeControlComponent)
			{
				RuntimeControlComponent = nullptr;
				break;
			}
			RuntimeControlComponent = Candidate;
		}
	}

	if (!RuntimeControlComponent && bAutoCreateControlComponent)
	{
		RuntimeControlComponent = NewObject<UPhysicsControlComponent>(GetOwner(), NAME_None, RF_Transient);
		RuntimeControlComponent->SetIsReplicated(false);
		RuntimeControlComponent->PrimaryComponentTick.bStartWithTickEnabled = false;
		GetOwner()->AddInstanceComponent(RuntimeControlComponent);
		RuntimeControlComponent->RegisterComponent();
		RuntimeControlComponent->SetComponentTickEnabled(false);
		bCreatedControlComponent = true;
	}

	if (!IsValid(RuntimeControlComponent) || !RuntimeControlComponent->IsRegistered())
	{
		SetBodyIssue(EIMGRagdollBodyIssue::MissingPhysicsControlComponent);
		return false;
	}
	return true;
}

bool UIMGRagdollComponent_PhysicsControl::ValidateCreatedControls() const
{
	if (!RuntimeControlComponent
		|| OwnedModifiers.IsEmpty()
		|| RuntimeControlComponent->GetBodyModifierNamesInSet(SimulatedBodyModifierSet).IsEmpty())
	{
		return false;
	}

	for (const FName Set : RequiredControlSets)
	{
		if (RuntimeControlComponent->GetControlNamesInSet(Set).IsEmpty())
		{
			return false;
		}
	}

	for (const FName Set : RequiredBodyModifierSets)
	{
		if (RuntimeControlComponent->GetBodyModifierNamesInSet(Set).IsEmpty())
		{
			return false;
		}
	}

	for (const auto& Control : ControlAsset->AdditionalControlsAndModifiers.Controls)
	{
		if (!RuntimeControlComponent->GetControlExists(Control.Key))
		{
			return false;
		}
	}

	for (const auto& Modifier : ControlAsset->AdditionalControlsAndModifiers.Modifiers)
	{
		if (!RuntimeControlComponent->GetBodyModifierExists(Modifier.Key))
		{
			return false;
		}
	}

	return DisabledControlSet.IsNone() || !RuntimeControlComponent->GetControlNamesInSet(DisabledControlSet).IsEmpty();
}

bool UIMGRagdollComponent_PhysicsControl::CreateControls(USkeletalMeshComponent& Mesh, FName Profile)
{
	if (!ControlAsset || !ResolveControlComponent())
	{
		return false;
	}

	UPhysicsControlComponent& Control = *RuntimeControlComponent;
	if (!IMGRagdollPhysicsControl::IsControlComponentEmpty(Control))
	{
		SetBodyIssue(EIMGRagdollBodyIssue::PhysicsControlComponentBusy);
		return false;
	}

	PreviousControlAsset = Control.PhysicsControlAsset;
	bPreviousTickEnabled = Control.IsComponentTickEnabled();
	bOwnsControlSetup = true;
	Control.SetComponentTickEnabled(false);
	Control.PhysicsControlAsset = ControlAsset.Get();
	ActiveControlAsset = ControlAsset.Get();

	const bool bCreated = Control.CreateControlsAndBodyModifiersFromPhysicsControlAsset(&Mesh, nullptr, NAME_None);
	OwnedControls = Control.GetAllControlNames();
	OwnedModifiers = Control.GetAllBodyModifierNames();
	if (!bCreated
		|| !ValidateCreatedControls()
		|| (!Profile.IsNone() && !Control.InvokeControlProfile(Profile)))
	{
		ClearControls();
		SetBodyIssue(EIMGRagdollBodyIssue::PhysicsControlSetupFailed);
		return false;
	}
	return true;
}

bool UIMGRagdollComponent_PhysicsControl::StartBodySimulation(USkeletalMeshComponent& Mesh)
{
	if (!CreateControls(Mesh, RagdollProfile))
	{
		return false;
	}
	if (RagdollProfile == IMGRagdollPhysicsControl::RagdollProfile)
	{
		Mesh.SetConstraintProfileForAll(NAME_None, true);
	}
	UPhysicsControlComponent& Control = *RuntimeControlComponent;

	if (!DisabledControlSet.IsNone())
	{
		Control.SetControlsInSetEnabled(DisabledControlSet, false);
	}

	if (!Control.SetBodyModifiersInSetMovementType(SimulatedBodyModifierSet, EPhysicsMovementType::Simulated)
		|| !Control.SetBodyModifiersInSetPhysicsBlendWeight(SimulatedBodyModifierSet, 1.f))
	{
		ClearControls();
		return false;
	}

	Control.UpdateTargetCaches(0.f);
	Control.UpdateControls(0.f);
	// Body modifiers bypass the mesh simulation API, which normally refreshes this pose-dependent frame.
	Mesh.SetRootBodyIndex(Mesh.RootBodyData.BodyIndex);
	// The component API also updates the mesh's EndPhysics tick registration after per-body modifier writes.
	Mesh.SetAllBodiesPhysicsBlendWeight(1.f);
	return Mesh.IsSimulatingPhysics(PelvisBone);
}

bool UIMGRagdollComponent_PhysicsControl::IsBodySimulationValid() const
{
	return Super::IsBodySimulationValid() && HasValidControls();
}

bool UIMGRagdollComponent_PhysicsControl::HasValidControls() const
{
	if (!bOwnsControlSetup
		|| ActiveControlAsset.Get() != ControlAsset.Get()
		|| !IsValid(RuntimeControlComponent)
		|| !RuntimeControlComponent->IsRegistered()
		|| RuntimeControlComponent->IsBeingDestroyed())
	{
		return false;
	}

	// O(1) hash lookups via GetControlExists/GetBodyModifierExists instead of O(N^2) linear scans.
	for (const FName Name : OwnedControls)
	{
		if (!RuntimeControlComponent->GetControlExists(Name))
		{
			return false;
		}
	}
	for (const FName Name : OwnedModifiers)
	{
		if (!RuntimeControlComponent->GetBodyModifierExists(Name))
		{
			return false;
		}
	}
	return true;
}

void UIMGRagdollComponent_PhysicsControl::UpdateBodySimulation(float DeltaTime)
{
	if (!bOwnsControlSetup
		|| !IsValid(RuntimeControlComponent)
		|| !RuntimeControlComponent->IsRegistered()
		|| RuntimeControlComponent->IsBeingDestroyed())
	{
		SetBodyIssue(EIMGRagdollBodyIssue::PhysicsControlResourceLost);
		return;
	}

	// Base PrePhysics tick is ordered after movement and mesh animation; never tick these controls a second time.
	RuntimeControlComponent->SetComponentTickEnabled(false);
	RuntimeControlComponent->UpdateTargetCaches(DeltaTime);
	RuntimeControlComponent->UpdateControls(DeltaTime);
}

void UIMGRagdollComponent_PhysicsControl::StopBodySimulation(USkeletalMeshComponent&)
{
	ClearControls();
}

void UIMGRagdollComponent_PhysicsControl::ClearControls()
{
	if (!bOwnsControlSetup)
	{
		return;
	}

	bOwnsControlSetup = false;
	if (IsValid(RuntimeControlComponent) && !RuntimeControlComponent->IsBeingDestroyed())
	{
		for (const FName Name : OwnedControls)
		{
			RuntimeControlComponent->DestroyControl(Name, true, false);
		}
		for (const FName Name : OwnedModifiers)
		{
			RuntimeControlComponent->DestroyBodyModifier(Name, true, false);
		}
		if (RuntimeControlComponent->PhysicsControlAsset == ActiveControlAsset)
		{
			RuntimeControlComponent->PhysicsControlAsset = PreviousControlAsset;
		}
		if (!RuntimeControlComponent->IsComponentTickEnabled())
		{
			RuntimeControlComponent->SetComponentTickEnabled(bPreviousTickEnabled);
		}
	}

	OwnedControls.Reset();
	OwnedModifiers.Reset();
	PreviousControlAsset.Reset();
	ActiveControlAsset.Reset();
}

void UIMGRagdollComponent_PhysicsControl::ReleaseBodyResources()
{
	StopDefaultBodySimulation();
	ClearControls();
	if (bCreatedControlComponent
		&& IsValid(RuntimeControlComponent)
		&& IMGRagdollPhysicsControl::IsControlComponentEmpty(*RuntimeControlComponent))
	{
		GetOwner()->RemoveInstanceComponent(RuntimeControlComponent);
		RuntimeControlComponent->DestroyComponent();
	}
	RuntimeControlComponent = nullptr;
	bCreatedControlComponent = false;
	Super::ReleaseBodyResources();
}
