#include "Weapons/IMGWeaponStateComponent.h"

#include "Abilities/GameplayAbilityTargetTypes.h"
#include "Equipment/IMGEquipmentManagerComponent.h"
#include "GameFramework/Pawn.h"
#include "GameplayEffectTypes.h"
#include "Kismet/GameplayStatics.h"
#include "NativeGameplayTags.h"
#include "Physics/PhysicalMaterialWithTags.h"
#include "Teams/IMGTeamSubsystem.h"
#include "Weapons/IMGRangedWeaponInstance.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(IMGWeaponStateComponent)

UE_DEFINE_GAMEPLAY_TAG_STATIC(TAG_Gameplay_Zone, "Gameplay.Zone");

UIMGWeaponStateComponent::UIMGWeaponStateComponent(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	SetIsReplicatedByDefault(true);

	PrimaryComponentTick.bStartWithTickEnabled = true;
	PrimaryComponentTick.bCanEverTick = true;
}

void UIMGWeaponStateComponent::TickComponent(float DeltaTime, enum ELevelTick TickType, FActorComponentTickFunction* ThisTickFunction)
{
	Super::TickComponent(DeltaTime, TickType, ThisTickFunction);
	RefreshPawn();
	if (const UWorld* World = GetWorld())
	{
		UnconfirmedServerSideHitMarkers.RemoveAll([World](const FIMGServerSideHitMarkerBatch& Batch)
		{
			return World->GetTimeSeconds() - Batch.CreatedTime > 5.0;
		});
	}

	if (APawn* Pawn = GetPawn<APawn>())
	{
		if (!Pawn->HasAuthority() && !Pawn->IsLocallyControlled())
		{
			return;
		}
		if (!CachedEquipmentManager.IsValid())
		{
			CachedEquipmentManager = Pawn->FindComponentByClass<UIMGEquipmentManagerComponent>();
		}
		if (UIMGEquipmentManagerComponent* EquipmentManager = CachedEquipmentManager.Get())
		{
			if (UIMGRangedWeaponInstance* CurrentWeapon = Cast<UIMGRangedWeaponInstance>(EquipmentManager->GetFirstInstanceOfType(UIMGRangedWeaponInstance::StaticClass())))
			{
				CurrentWeapon->Tick(DeltaTime);
			}
		}
	}
}

void UIMGWeaponStateComponent::RefreshPawn()
{
	const TWeakObjectPtr<APawn> Pawn = GetPawn<APawn>();
	if (!ObservedPawn.HasSameIndexAndSerialNumber(Pawn))
	{
		ObservedPawn = Pawn;
		CachedEquipmentManager.Reset();
		UnconfirmedServerSideHitMarkers.Reset();
		LastWeaponDamageScreenLocations.Reset();
		LastWeaponDamageInstigatedTime = -1.0e10;
	}
}

int32 UIMGWeaponStateComponent::AllocateHitMarkerBatchId()
{
	RefreshPawn();
	const int32 BatchId = NextHitMarkerBatchId;
	NextHitMarkerBatchId = NextHitMarkerBatchId == MAX_int32 ? 0 : NextHitMarkerBatchId + 1;
	return BatchId;
}

bool UIMGWeaponStateComponent::ShouldShowHitAsSuccess(const FHitResult& Hit) const
{
	AActor* HitActor = Hit.GetActor();

	//@TODO: Don't treat a hit that dealt no damage (due to invulnerability or similar) as a success
	UWorld* World = GetWorld();
	if (UIMGTeamSubsystem* TeamSubsystem = UWorld::GetSubsystem<UIMGTeamSubsystem>(GetWorld()))
	{
		return TeamSubsystem->CanCauseDamage(GetController<APlayerController>(), Hit.GetActor());
	}

	return false;
}

bool UIMGWeaponStateComponent::ShouldUpdateDamageInstigatedTime(const FGameplayEffectContextHandle& EffectContext) const
{
	//@TODO: Implement me, for the purposes of this component we really only care about damage caused by a weapon
	// or projectile fired from a weapon, and should filter to that
	// (or perhaps see if the causer is also the source of our active reticle config)
	return EffectContext.GetEffectCauser() != nullptr;
}

void UIMGWeaponStateComponent::ClientConfirmTargetData_Implementation(int32 UniqueId, bool bSuccess, const TArray<uint8>& HitReplaces)
{
	for (int i = 0; i < UnconfirmedServerSideHitMarkers.Num(); i++)
	{
		FIMGServerSideHitMarkerBatch& Batch = UnconfirmedServerSideHitMarkers[i];
		if (Batch.UniqueId == UniqueId)
		{
			if (bSuccess)
			{
				UWorld* World = GetWorld();
				bool bFoundShowAsSuccessHit = false;

				for (const FIMGScreenSpaceHitLocation& Entry : Batch.Markers)
				{
					if (!HitReplaces.Contains(Entry.TargetDataIndex) && Entry.bShowAsSuccess)
					{
						// Only need to do this once
						if (!bFoundShowAsSuccessHit)
						{
							ActuallyUpdateDamageInstigatedTime();
						}

						bFoundShowAsSuccessHit = true;

						LastWeaponDamageScreenLocations.Add(Entry);
					}
				}
			}

			UnconfirmedServerSideHitMarkers.RemoveAt(i);
			break;
		}
	}
}

void UIMGWeaponStateComponent::AddUnconfirmedServerSideHitMarkers(int32 BatchId, const TArray<FHitResult>& FoundHits)
{
	if (!GetWorld())
	{
		return;
	}
	FIMGServerSideHitMarkerBatch& NewUnconfirmedHitMarker = UnconfirmedServerSideHitMarkers.Emplace_GetRef(BatchId);
	NewUnconfirmedHitMarker.CreatedTime = GetWorld()->GetTimeSeconds();

	if (APlayerController* OwnerPC = GetController<APlayerController>())
	{
		for (int32 Index = 0; Index < FoundHits.Num(); ++Index)
		{
			const FHitResult& Hit = FoundHits[Index];
			FVector2D HitScreenLocation;
			if (UGameplayStatics::ProjectWorldToScreen(OwnerPC, Hit.Location, /*out*/ HitScreenLocation, /*bPlayerViewportRelative=*/ false))
			{
				FIMGScreenSpaceHitLocation& Entry = NewUnconfirmedHitMarker.Markers.AddDefaulted_GetRef();
				Entry.Location = HitScreenLocation;
				Entry.TargetDataIndex = Index;
				Entry.bShowAsSuccess = ShouldShowHitAsSuccess(Hit);

				// Determine the hit zone
				FGameplayTag HitZone;
				if (const UPhysicalMaterialWithTags* PhysMatWithTags = Cast<const UPhysicalMaterialWithTags>(Hit.PhysMaterial.Get()))
				{
					for (const FGameplayTag MaterialTag : PhysMatWithTags->Tags)
					{
						if (MaterialTag.MatchesTag(TAG_Gameplay_Zone))
						{
							Entry.HitZone = MaterialTag;
							break;
						}
					}
				}
			}
		}
	}
}

void UIMGWeaponStateComponent::UpdateDamageInstigatedTime(const FGameplayEffectContextHandle& EffectContext)
{
	if (ShouldUpdateDamageInstigatedTime(EffectContext))
	{
		ActuallyUpdateDamageInstigatedTime();
	}
}

void UIMGWeaponStateComponent::ActuallyUpdateDamageInstigatedTime()
{
	// If our LastWeaponDamageInstigatedTime was not very recent, clear our LastWeaponDamageScreenLocations array
	UWorld* World = GetWorld();
	if (!World)
	{
		return;
	}
	if (World->GetTimeSeconds() - LastWeaponDamageInstigatedTime > 0.1)
	{
		LastWeaponDamageScreenLocations.Reset();
	}
	LastWeaponDamageInstigatedTime = World->GetTimeSeconds();
}

double UIMGWeaponStateComponent::GetTimeSinceLastHitNotification() const
{
	UWorld* World = GetWorld();
	return World ? World->TimeSince(LastWeaponDamageInstigatedTime) : TNumericLimits<double>::Max();
}

