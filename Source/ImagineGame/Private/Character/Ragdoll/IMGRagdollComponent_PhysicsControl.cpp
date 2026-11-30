#include "Character/Ragdoll/IMGRagdollComponent_PhysicsControl.h"
#include "Character/Ragdoll/IMGRagdollMeshState.h"

#include "Components/SkeletalMeshComponent.h"
#include "Engine/CollisionProfile.h"
#include "Engine/SkeletalMesh.h"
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

	bool HasCompleteTargetPose(const USkeletalMeshComponent& Mesh)
	{
		const USkeletalMesh* MeshAsset = Mesh.GetSkeletalMeshAsset();
		const int32 NumBones = MeshAsset ? MeshAsset->GetRefSkeleton().GetNum() : 0;
		// PhysicsControl reads the editable buffer, which can be exchanged out during animation completion.
		return NumBones > 0 && Mesh.GetNumComponentSpaceTransforms() == NumBones
			&& Mesh.GetEditableComponentSpaceTransforms().Num() == NumBones;
	}

	bool IsControlComponentEmpty(const UPhysicsControlComponent& Control)
	{
		return Control.GetAllControlNames().IsEmpty() && Control.GetAllBodyModifierNames().IsEmpty();
	}

	bool SetLegCollisionPairsEnabled(USkeletalMeshComponent& Mesh,
		const TArray<TPair<FName, FName>>& Pairs, bool bEnable)
	{
		if (Pairs.IsEmpty())
		{
			return true;
		}
		const auto ResolveHandle = [&Mesh](FName Bone) -> FPhysicsActorHandle
		{
			const FBodyInstance* Body = Mesh.GetBodyInstance(Bone);
			const FPhysicsActorHandle Handle = Body ? Body->GetPhysicsActor() : nullptr;
			return Handle && Handle->GetParticle_LowLevel() && Handle->GetParticle_LowLevel()->CastToRigidParticle()
				? Handle : nullptr;
		};

		Chaos::FPhysicsSolver* Solver = nullptr;
		TArray<TPair<FPhysicsActorHandle, FPhysicsActorHandle>, TInlineAllocator<16>> HandlePairs;
		HandlePairs.Reserve(Pairs.Num());
		for (const TPair<FName, FName>& Pair : Pairs)
		{
			const FPhysicsActorHandle LeftHandle = ResolveHandle(Pair.Key);
			const FPhysicsActorHandle RightHandle = ResolveHandle(Pair.Value);
			if (!LeftHandle || !RightHandle)
			{
				return false;
			}
			Chaos::FPhysicsSolver* LeftSolver = LeftHandle->GetSolver<Chaos::FPhysicsSolver>();
			Chaos::FPhysicsSolver* RightSolver = RightHandle->GetSolver<Chaos::FPhysicsSolver>();
			if (!LeftSolver || LeftSolver != RightSolver)
			{
				return false;
			}
			if (!Solver)
			{
				Solver = LeftSolver;
			}
			else if (Solver != LeftSolver)
			{
				return false;
			}
			if (LeftHandle != RightHandle)
			{
				HandlePairs.Emplace(LeftHandle, RightHandle);
			}
		}
		if (!Solver || HandlePairs.IsEmpty())
		{
			return true;
		}
		// Batch all pairs into a single FIFO solver command; balance per-pair counts without clearing other owners.
		Solver->EnqueueCommandImmediate([Solver, HandlePairs = MoveTemp(HandlePairs), bEnable]()
		{
			auto* Evolution = Solver ? Solver->GetEvolution() : nullptr;
			if (!Evolution)
			{
				return;
			}
			auto& IgnoreManager = Evolution->GetBroadPhase().GetIgnoreCollisionManager();
			for (const TPair<FPhysicsActorHandle, FPhysicsActorHandle>& Pair : HandlePairs)
			{
				if (!Pair.Key || !Pair.Value
					|| Pair.Key->GetSolver<Chaos::FPhysicsSolver>() != Solver
					|| Pair.Value->GetSolver<Chaos::FPhysicsSolver>() != Solver)
				{
					continue;
				}
				Chaos::FGeometryParticleHandle* Left = Pair.Key->GetHandle_LowLevel();
				Chaos::FGeometryParticleHandle* Right = Pair.Value->GetHandle_LowLevel();
				if (Left && Right)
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

bool UIMGRagdollComponent_PhysicsControl::FDefaultPhysicalAnimationState::MatchesSetup(
	const USkeletalMeshComponent& Mesh, const UPhysicsControlAsset* Asset,
	FName Profile, FName ConstraintProfile) const
{
	return Identity.Matches(0, Mesh)
		&& ControlAsset.Get() == Asset
		&& AppliedProfile == Profile
		&& AppliedConstraintProfile == ConstraintProfile;
}

void UIMGRagdollComponent_PhysicsControl::FDefaultPhysicalAnimationState::ResetMetadata()
{
	Identity.Reset();
	if (SavedMeshState)
	{
		SavedMeshState->Reset();
	}
	LegCollisionPairs.Reset();
	ControlAsset.Reset();
	AppliedProfile = NAME_None;
	AppliedConstraintProfile = NAME_None;
	bSetupFailed = false;
	bBodiesInvalidated = false;
}

UIMGRagdollComponent_PhysicsControl::UIMGRagdollComponent_PhysicsControl(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
}

UIMGRagdollComponent_PhysicsControl::~UIMGRagdollComponent_PhysicsControl() = default;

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

	TGuardValue<bool> ChangingProfile(DefaultState.bChangingProfile, true);
	DefaultState.Identity.Record(0, Mesh);
	if (!DefaultState.SavedMeshState)
	{
		DefaultState.SavedMeshState = MakeShared<FSavedMeshBodyState>();
	}
	DefaultState.SavedMeshState->Capture(Mesh, *OwnerCharacter);
	DefaultState.bProfileApplied = true;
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
	DefaultState.bBodiesInvalidated = false;
	DefaultState.Identity.Record(0, Mesh);
	DefaultState.ControlAsset = ControlAsset;
	DefaultState.AppliedProfile = DefaultProfile;
	DefaultState.AppliedConstraintProfile = PhysicalAnimationConstraintProfile;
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
	if (!IMGRagdollPhysicsControl::HasCompleteTargetPose(Mesh))
	{
		// Unrendered or dedicated-server meshes may not have populated the editable pose buffer before entry.
		Mesh.RefreshBoneTransforms();
	}
	if (!UpdateControlSimulation(Mesh, 0.f))
	{
		ClearControls();
		return false;
	}
	FSavedMeshBodyState::RefreshPhysicsBlending(Mesh);
	return !DefaultState.bBodiesInvalidated && HasValidControls();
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

	const bool bSameSetup = DefaultState.MatchesSetup(
		*Mesh, ControlAsset.Get(), DefaultProfile, PhysicalAnimationConstraintProfile);
	if (bSameSetup && !DefaultState.bBodiesInvalidated)
	{
		if (DefaultState.bSetupFailed)
		{
			return;
		}
		if (DefaultState.bProfileApplied && HasValidControls())
		{
			UpdateBodySimulation(DeltaTime);
			return;
		}
	}

	Mesh->HandleExistingParallelEvaluationTask(true, true);
	if (!ShouldRunDefaultBodySimulation() || !IsValid(OwnerCharacter) || !IsValid(Mesh) || Mesh->IsBeingDestroyed()
		|| !Mesh->IsRegistered() || OwnerCharacter->GetMesh() != Mesh
		|| !IMGRagdollPhysicsControl::HasCompleteTargetPose(*Mesh))
	{
		return;
	}
	StopDefaultBodySimulation();
	if (!StartDefaultBodySimulation(*Mesh))
	{
		StopDefaultBodySimulation();
		DefaultState.Identity.Record(0, *Mesh);
		DefaultState.ControlAsset = ControlAsset;
		DefaultState.AppliedProfile = DefaultProfile;
		DefaultState.AppliedConstraintProfile = PhysicalAnimationConstraintProfile;
		DefaultState.bSetupFailed = true;
		SetBodyIssue(ERagdollBodyIssue::PhysicsControlSetupFailed);
	}
}

bool UIMGRagdollComponent_PhysicsControl::ApplyPhysicalAnimationMesh(USkeletalMeshComponent& Mesh)
{
	const UPhysicsAsset* PhysicsAsset = Mesh.GetPhysicsAsset();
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
	TArray<TPair<FName, FName>> PendingPairs;
	PendingPairs.Reserve(LeftLegBones.Num() * RightLegBones.Num());
	for (const FName LeftBone : LeftLegBones)
	{
		const int32 LeftIndex = PhysicsAsset->FindBodyIndex(LeftBone);
		for (const FName RightBone : RightLegBones)
		{
			const int32 RightIndex = PhysicsAsset->FindBodyIndex(RightBone);
			if (LeftIndex != INDEX_NONE && RightIndex != INDEX_NONE
				&& LeftIndex != RightIndex && PhysicsAsset->IsCollisionEnabled(LeftIndex, RightIndex))
			{
				PendingPairs.AddUnique(TPair<FName, FName>(LeftBone, RightBone));
			}
		}
	}
	if (!PendingPairs.IsEmpty())
	{
		if (!IMGRagdollPhysicsControl::SetLegCollisionPairsEnabled(Mesh, PendingPairs, false))
		{
			return false;
		}
		DefaultState.LegCollisionPairs = MoveTemp(PendingPairs);
	}
	return true;
}

void UIMGRagdollComponent_PhysicsControl::RestoreDefaultMesh(USkeletalMeshComponent& Mesh, bool bRestoreBodies)
{
	if (bRestoreBodies && !DefaultState.LegCollisionPairs.IsEmpty())
	{
		IMGRagdollPhysicsControl::SetLegCollisionPairsEnabled(Mesh, DefaultState.LegCollisionPairs, true);
	}
	if (DefaultState.SavedMeshState)
	{
		DefaultState.SavedMeshState->Restore(Mesh, Cast<ACharacter>(GetOwner()), BodyCollisionProfile, bRestoreBodies);
	}
}

void UIMGRagdollComponent_PhysicsControl::StopDefaultBodySimulation(bool bRestoreBodies)
{
	if (DefaultState.bChangingProfile)
	{
		DefaultState.bBodiesInvalidated |= !bRestoreBodies;
		return;
	}
	TGuardValue<bool> ChangingProfile(DefaultState.bChangingProfile, true);
	if (DefaultState.bProfileApplied)
	{
		USkeletalMeshComponent* Mesh = DefaultState.Identity.Mesh.Get();
		bool bRestoreCurrentBodies = bRestoreBodies && !DefaultState.bBodiesInvalidated
			&& IsValid(Mesh) && !Mesh->IsBeingDestroyed() && DefaultState.Identity.Matches(0, *Mesh);
		if (bRestoreCurrentBodies && GetRagdollPhase() == ERagdollPhase::Simulating
			&& Mesh->IsSimulatingPhysics(PelvisBone))
		{
			Mesh->HandleExistingParallelEvaluationTask(true, true);
			bRestoreCurrentBodies = !DefaultState.bBodiesInvalidated && IsValid(Mesh)
				&& !Mesh->IsBeingDestroyed() && DefaultState.Identity.Matches(0, *Mesh);
			if (bRestoreCurrentBodies && IsActive() && GetRagdollPhase() == ERagdollPhase::Simulating)
			{
				CaptureRestartPose(Mesh);
			}
		}
		DefaultState.bProfileApplied = false;
		ClearControls();
		if (IsValid(Mesh) && !Mesh->IsBeingDestroyed())
		{
			RestoreDefaultMesh(*Mesh, bRestoreCurrentBodies);
		}
	}
	DefaultState.ResetMetadata();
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

	if (ControlSetup.bOwnsControlSetup && HasValidControls())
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

	TInlineComponentArray<UPhysicsControlComponent*, 4> Candidates;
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

	if (ControlSetup.bCreatedControlComponent
		&& IsValid(RuntimeControlComponent)
		&& IMGRagdollPhysicsControl::IsControlComponentEmpty(*RuntimeControlComponent))
	{
		GetOwner()->RemoveInstanceComponent(RuntimeControlComponent);
		RuntimeControlComponent->DestroyComponent();
	}
	RuntimeControlComponent = nullptr;
	ControlSetup.bCreatedControlComponent = false;

	if (HasExplicitControlComponent())
	{
		RuntimeControlComponent = Cast<UPhysicsControlComponent>(ControlComponent.GetComponent(GetOwner()));
		if (!IsValid(RuntimeControlComponent)
			|| RuntimeControlComponent->GetOwner() != GetOwner()
			|| !RuntimeControlComponent->IsRegistered()
			|| RuntimeControlComponent->IsBeingDestroyed())
		{
			RuntimeControlComponent = nullptr;
			SetBodyIssue(ERagdollBodyIssue::InvalidPhysicsControlComponent);
			return false;
		}
	}
	else
	{
		TInlineComponentArray<UPhysicsControlComponent*, 4> Candidates;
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
		ControlSetup.bCreatedControlComponent = true;
	}

	if (!IsValid(RuntimeControlComponent) || !RuntimeControlComponent->IsRegistered())
	{
		SetBodyIssue(ERagdollBodyIssue::MissingPhysicsControlComponent);
		return false;
	}
	return true;
}

bool UIMGRagdollComponent_PhysicsControl::ValidateCreatedControls() const
{
	if (!RuntimeControlComponent
		|| ControlSetup.OwnedModifiers.IsEmpty()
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
		SetBodyIssue(ERagdollBodyIssue::PhysicsControlComponentBusy);
		return false;
	}

	ControlSetup.PreviousControlAsset = Control.PhysicsControlAsset;
	ControlSetup.bPreviousTickEnabled = Control.IsComponentTickEnabled();
	ControlSetup.bOwnsControlSetup = true;
	Control.SetComponentTickEnabled(false);
	Control.PhysicsControlAsset = ControlAsset.Get();
	ControlSetup.ActiveControlAsset = ControlAsset.Get();

	const bool bCreated = Control.CreateControlsAndBodyModifiersFromPhysicsControlAsset(&Mesh, nullptr, NAME_None);
	ControlSetup.OwnedControls = Control.GetAllControlNames();
	ControlSetup.OwnedModifiers = Control.GetAllBodyModifierNames();
	if (!bCreated
		|| !ValidateCreatedControls()
		|| (!Profile.IsNone() && !Control.InvokeControlProfile(Profile)))
	{
		ClearControls();
		SetBodyIssue(ERagdollBodyIssue::PhysicsControlSetupFailed);
		return false;
	}
	ControlSetup.bControlsVerified = true;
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

	if (!IMGRagdollPhysicsControl::HasCompleteTargetPose(Mesh))
	{
		// Unrendered or dedicated-server meshes may not have populated the editable pose buffer before entry.
		Mesh.RefreshBoneTransforms();
	}
	if (!UpdateControlSimulation(Mesh, 0.f))
	{
		ClearControls();
		return false;
	}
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
	if (!ControlSetup.bOwnsControlSetup
		|| ControlSetup.ActiveControlAsset.Get() != ControlAsset.Get()
		|| !IsValid(RuntimeControlComponent)
		|| !RuntimeControlComponent->IsRegistered()
		|| RuntimeControlComponent->IsBeingDestroyed())
	{
		return false;
	}
	// Our private transient control component cannot be mutated externally; skip ~80 per-frame map lookups.
	if (ControlSetup.bCreatedControlComponent && ControlSetup.bControlsVerified)
	{
		return true;
	}

	// O(1) hash lookups via GetControlExists/GetBodyModifierExists instead of O(N^2) linear scans.
	for (const FName Name : ControlSetup.OwnedControls)
	{
		if (!RuntimeControlComponent->GetControlExists(Name))
		{
			return false;
		}
	}
	for (const FName Name : ControlSetup.OwnedModifiers)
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
	if (!ControlSetup.bOwnsControlSetup
		|| !IsValid(RuntimeControlComponent)
		|| !RuntimeControlComponent->IsRegistered()
		|| RuntimeControlComponent->IsBeingDestroyed())
	{
		SetBodyIssue(ERagdollBodyIssue::PhysicsControlResourceLost);
		return;
	}

	USkeletalMeshComponent* Mesh = DefaultState.bProfileApplied ? DefaultState.Identity.Mesh.Get() : GetExecutionMesh();
	if (IsValid(Mesh))
	{
		UpdateControlSimulation(*Mesh, DeltaTime);
	}
}

bool UIMGRagdollComponent_PhysicsControl::UpdateControlSimulation(USkeletalMeshComponent& Mesh, float DeltaTime)
{
	if (!FMath::IsFinite(DeltaTime) || DeltaTime < 0.f)
	{
		return false;
	}
	const TWeakObjectPtr<UPhysicsControlComponent> Control = RuntimeControlComponent.Get();
	const TWeakObjectPtr<USkeletalMesh> MeshAsset = Mesh.GetSkeletalMeshAsset();
	const TWeakObjectPtr<UPhysicsAsset> PhysicsAsset = Mesh.GetPhysicsAsset();
	const int32 Session = GetRagdollSession();
	const ERagdollPhase Phase = GetRagdollPhase();
	const bool bWasDefaultProfile = DefaultState.bProfileApplied;
	Mesh.HandleExistingParallelEvaluationTask(true, true);
	// Completing animation can invoke gameplay callbacks that retire or replace this setup.
	if (!ControlSetup.bOwnsControlSetup || !Control.IsValid() || RuntimeControlComponent != Control.Get()
		|| !IsRegistered() || !IsActive() || IsBeingDestroyed()
		|| !Control->IsRegistered() || Control->IsBeingDestroyed()
		|| !IsValid(&Mesh) || !Mesh.IsRegistered() || Mesh.IsBeingDestroyed()
		|| Mesh.GetSkeletalMeshAsset() != MeshAsset.Get() || Mesh.GetPhysicsAsset() != PhysicsAsset.Get()
		|| GetRagdollSession() != Session || GetRagdollPhase() != Phase || DefaultState.bProfileApplied != bWasDefaultProfile
		|| (bWasDefaultProfile ? DefaultState.Identity.Mesh.Get() : GetExecutionMesh()) != &Mesh
		|| (bWasDefaultProfile && DefaultState.bBodiesInvalidated)
		|| !IMGRagdollPhysicsControl::HasCompleteTargetPose(Mesh))
	{
		return false;
	}
	// Never feed empty pose data into controls or run the backend's independent tick as well.
	Control->SetComponentTickEnabled(false);
	Control->UpdateTargetCaches(DeltaTime);
	Control->UpdateControls(DeltaTime);
	return true;
}

void UIMGRagdollComponent_PhysicsControl::StopBodySimulation(USkeletalMeshComponent&)
{
	ClearControls();
}

void UIMGRagdollComponent_PhysicsControl::ClearControls()
{
	if (!ControlSetup.bOwnsControlSetup)
	{
		return;
	}

	ControlSetup.bOwnsControlSetup = false;
	ControlSetup.bControlsVerified = false;
	if (IsValid(RuntimeControlComponent) && !RuntimeControlComponent->IsBeingDestroyed())
	{
		for (const FName Name : ControlSetup.OwnedControls)
		{
			RuntimeControlComponent->DestroyControl(Name, true, false);
		}
		for (const FName Name : ControlSetup.OwnedModifiers)
		{
			RuntimeControlComponent->DestroyBodyModifier(Name, true, false);
		}
		if (RuntimeControlComponent->PhysicsControlAsset == ControlSetup.ActiveControlAsset)
		{
			RuntimeControlComponent->PhysicsControlAsset = ControlSetup.PreviousControlAsset;
		}
		if (!RuntimeControlComponent->IsComponentTickEnabled())
		{
			RuntimeControlComponent->SetComponentTickEnabled(ControlSetup.bPreviousTickEnabled);
		}
	}

	ControlSetup.OwnedControls.Reset();
	ControlSetup.OwnedModifiers.Reset();
	ControlSetup.PreviousControlAsset.Reset();
	ControlSetup.ActiveControlAsset.Reset();
}

void UIMGRagdollComponent_PhysicsControl::ReleaseBodyResources()
{
	StopDefaultBodySimulation();
	ClearControls();
	if (ControlSetup.bCreatedControlComponent
		&& IsValid(RuntimeControlComponent)
		&& IMGRagdollPhysicsControl::IsControlComponentEmpty(*RuntimeControlComponent))
	{
		GetOwner()->RemoveInstanceComponent(RuntimeControlComponent);
		RuntimeControlComponent->DestroyComponent();
	}
	RuntimeControlComponent = nullptr;
	ControlSetup.bCreatedControlComponent = false;
	Super::ReleaseBodyResources();
}
