#include "Character/Traversal/IMGTraversalDetector.h"

#include "Character/IMGCharacter.h"
#include "Character/IMGCharacterMovementComponent.h"
#include "Components/CapsuleComponent.h"
#include "Components/PrimitiveComponent.h"
#include "Components/SkeletalMeshComponent.h"
#include "Engine/World.h"
#include "Math/RotationMatrix.h"

#include "Character/Traversal/IMGTraversalDebug.h"

#if IMG_TRAVERSAL_DEBUG_ENABLED
using IMGTraversalDebug::EStage;
#endif

namespace
{
constexpr int32 MaxCandidateHits = 12;
constexpr int32 MaxHitsPerSearchLayer = 4;
constexpr float MaxFaceNormalZ = 0.9f;
constexpr float WalkableSlopeBaseOffset = 25.f;
constexpr float WalkableSlopeProjectionLength = 1000.f;
constexpr float HighOpenApproachMinHeight = 180.f;
constexpr float HighOpenApproachMinClearance = 125.f;
constexpr float IntersectionSlopeCheckHeight = 100.f;
constexpr float IntersectionSlopeCheckDistance = 200.f;
constexpr float IntersectionSlopeMinNormalZ = 0.65f;
constexpr float IntersectionSlopeDotTolerance = 0.3f;
constexpr float NearObstructionCheckDistance = 75.f;
constexpr float NearObstructionLedgeTolerance = 50.f;
constexpr float MaxHandholdAdjustment = 50.f;
constexpr float AngularSurfaceFacingDot = 0.95f;
constexpr float StairDownhillFacingDot = 0.70710678f;
constexpr float AutomaticMaxVaultDepth = 75.f;

bool HasSurfaceTag(const UPrimitiveComponent* Component, FName Tag)
{
	return Component && !Tag.IsNone() &&
	    (Component->ComponentHasTag(Tag) || (Component->GetOwner() && Component->GetOwner()->ActorHasTag(Tag)));
}

bool IsSurfaceAllowed(const UPrimitiveComponent* Component, const FIMGTraversalDetectorSettings& Settings,
    EIMGTraversalRequestSource Source)
{
	if (!IsValid(Component))
	{
		return false;
	}
	for (FName Tag : Settings.BlockedSurfaceTags)
	{
		if (HasSurfaceTag(Component, Tag))
		{
			return false;
		}
	}
	if (Source == EIMGTraversalRequestSource::Automatic)
	{
		for (FName Tag : Settings.AutomaticBlockedSurfaceTags)
		{
			if (HasSurfaceTag(Component, Tag))
			{
				return false;
			}
		}
	}
	return true;
}

void GatherSurfaceHits(UWorld& World, const FVector& Start, const FVector& End, float Radius, ECollisionChannel Channel,
    const FCollisionQueryParams& Params, TArray<FHitResult>& Hits)
{
	// Object queries retain successive surfaces; filter by the configured traversal response afterwards.
	IMG_TRAVERSAL_QUERY(World.SweepMultiByObjectType(Hits, Start, End, FQuat::Identity,
		FCollisionObjectQueryParams(FCollisionObjectQueryParams::AllObjects), FCollisionShape::MakeSphere(Radius),
		Params));
	Hits.RemoveAll(
	    [Channel](const FHitResult& Hit)
	    {
		    return !IsValid(Hit.GetComponent()) ||
		        Hit.GetComponent()->GetCollisionResponseToChannel(Channel) != ECR_Block;
	    });
	if (Hits.Num() > 1)
	{
		Hits.StableSort([](const FHitResult& A, const FHitResult& B) { return A.Time < B.Time; });
	}
}

const FHitResult* GetSupportingGroundHit(const UIMGCharacterMovementComponent& Movement)
{
	// Traversal consumes CMC support, not the distant ground trace used by GetGroundInfo in air.
	if (!Movement.IsMovingOnGround() || !Movement.CurrentFloor.IsWalkableFloor())
	{
		return nullptr;
	}
	const FHitResult& Ground = Movement.CurrentFloor.HitResult;
	return Ground.IsValidBlockingHit() && IsValid(Ground.GetComponent()) && Ground.GetComponent()->IsRegistered() &&
	    !Ground.ImpactPoint.ContainsNaN() && !Ground.ImpactNormal.ContainsNaN() ? &Ground : nullptr;
}

FVector GetGroundReference(const AIMGCharacter& Character, const FHitResult* GroundHit)
{
	if (GroundHit)
	{
		return GroundHit->ImpactPoint;
	}
	return Character.GetActorLocation() -
	    FVector::UpVector * Character.GetCapsuleComponent()->GetScaledCapsuleHalfHeight();
}

bool AreSettingsValid(const FIMGTraversalDetectorSettings& Settings)
{
	if (Settings.bScaleSearchDistanceBySpeed &&
	    (!FMath::IsFinite(Settings.MinSearchDistanceScale) || Settings.MinSearchDistanceScale <= 0.f ||
	        Settings.MinSearchDistanceScale > 1.f || !FMath::IsFinite(Settings.SpeedForMaxSearchDistance) ||
	        Settings.SpeedForMaxSearchDistance <= 0.f))
	{
		return false;
	}
	const float Positive[] = {Settings.SearchDistance, Settings.MaxAnimationReachDistance, Settings.MaxDepth,
	    Settings.AutomaticLowerSearchDistance, Settings.AutomaticUpperSearchDistance,
	    Settings.MaxHorizontalClearance, Settings.DepthProbeLength, Settings.MinWidth, Settings.MaxCandidateAge,
	    Settings.SearchProbeRadius, Settings.TopProbeRadius, Settings.DepthProbeRadius,
	    Settings.HorizontalClearanceRadius, Settings.VerticalClearanceRadius, Settings.ScoreDistanceScale};
	for (float Value : Positive)
	{
		if (!FMath::IsFinite(Value) || Value <= 0.f)
		{
			return false;
		}
	}
	const float NonNegative[] = {Settings.MinHeight, Settings.MaxHeight, Settings.MinHorizontalClearance,
	    Settings.MaxDrop, Settings.RunningSpeedThreshold, Settings.MaxMovingSpeed, Settings.MaxAngularSpeedDegrees,
	    Settings.MaxHurdleHeight, Settings.MaxVaultHeight, Settings.TopHeightTolerance, Settings.HandholdMinNormalZ,
	    Settings.DepthHeightTolerance, Settings.HorizontalClearanceVerticalOffset,
	    Settings.HorizontalClearanceBackOffset, Settings.HandholdPathNormalOffset,
	    Settings.UseRequestDirectionBelowHeight, Settings.EdgePlanarTolerance, Settings.EdgeHeadingToleranceDegrees,
	    Settings.WalkableSlopeMinNormalZ, Settings.WalkableSlopeDistanceTolerance, Settings.MaxClearanceSlopeAngle,
	    Settings.AutomaticMaxGroundDrop, Settings.DistanceScoreWeight, Settings.HeadingScoreWeight,
	    Settings.SecondaryHitPenalty, Settings.StairMinEdgeSpan, Settings.TaggedStairMinEdgeSpan,
	    Settings.StairAmbiguousEdgeSpan, Settings.StairMaxPlanarDrift, Settings.LargeApproachAngle,
	    Settings.MaxApproachAngle};
	for (float Value : NonNegative)
	{
		if (!FMath::IsFinite(Value) || Value < 0.f)
		{
			return false;
		}
	}
	return Settings.TraceChannel < ECC_MAX && Settings.FloorTraceChannel < ECC_MAX &&
	    FMath::IsFinite(Settings.SearchStartHeightOffset) && FMath::IsFinite(Settings.HandholdPathVerticalOffset) &&
	    FMath::IsFinite(Settings.MinFacingDot) && Settings.MinFacingDot >= -1.f && Settings.MinFacingDot <= 1.f &&
	    FMath::IsFinite(Settings.AutomaticMinFacingDot) && FMath::Abs(Settings.AutomaticMinFacingDot) <= 1.f &&
	    Settings.HandholdMinNormalZ <= 1.f && Settings.WalkableSlopeMinNormalZ <= 1.f &&
	    Settings.LargeApproachAngle <= Settings.MaxApproachAngle && Settings.MaxApproachAngle <= 90.f &&
	    Settings.SecondaryHitPenalty >= 1.f && Settings.EdgeHeadingToleranceDegrees <= 90.f &&
	    Settings.MaxClearanceSlopeAngle < 90.f && Settings.MaxHeight > Settings.MinHeight &&
	    Settings.MaxHorizontalClearance > Settings.MinHorizontalClearance && Settings.MaxSearchLayers >= 1 &&
	    Settings.MaxSearchLayers <= 16 && Settings.MaxDepthSamples >= 1 && Settings.MaxDepthSamples <= 16 &&
	    Settings.AutomaticLowerLayerCount >= 0 && Settings.AutomaticLowerLayerCount <= 16 &&
	    Settings.AutomaticMinDepthSamples >= 1 && Settings.AutomaticMinDepthSamples <= 16 &&
	    Settings.BackLedgeRefinementSteps >= 0 && Settings.BackLedgeRefinementSteps <= 8;
}

#if IMG_TRAVERSAL_DEBUG_ENABLED
FString GetFailureName(EIMGTraversalFailure Failure)
{
	return StaticEnum<EIMGTraversalFailure>()->GetNameStringByValue(static_cast<int64>(Failure));
}

void DrawFailure(const AIMGCharacter& Character, EIMGTraversalFailure Failure, const FVector& Location)
{
	if (!IMGTraversalDebug::IsEnabled())
	{
		return;
	}
	IMGTraversalDebug::Point(
		Character.GetWorld(), Location, FColor::Red, 14.f, IMGTraversalDebug::ELifetime::Snapshot, EStage::Validate);
	IMGTraversalDebug::MessageAt(Location + FVector::UpVector * 16.f,
		FString::Printf(TEXT("%s Traversal: %s"), *GetNameSafe(&Character), *GetFailureName(Failure)),
		EStage::Validate);
}

#endif

bool IsComponentUsable(const UPrimitiveComponent* Component, const FIMGTraversalDetectorSettings& Settings,
    ECollisionChannel Channel)
{
	return IsValid(Component) && IsValid(Component->GetOwner()) && Component->IsRegistered() &&
	    Component->IsQueryCollisionEnabled() &&
	    Component->GetCollisionResponseToChannel(Channel) == ECR_Block &&
	    Component->GetComponentTransform().IsValid() &&
	    (!Component->IsSimulatingPhysics() || Settings.bAllowSimulatingPhysics) &&
	    Component->GetComponentVelocity().Size() <= Settings.MaxMovingSpeed &&
	    Component->GetPhysicsAngularVelocityInDegrees().Size() <= Settings.MaxAngularSpeedDegrees;
}

bool AddObstacleComponent(
    FIMGTraversalCandidate& Candidate, UPrimitiveComponent* Component, const FIMGTraversalDetectorSettings& Settings)
{
	if (!IsComponentUsable(Component, Settings, Settings.TraceChannel))
	{
		return false;
	}
	Candidate.ObstacleComponents.AddUnique(Component);
	return true;
}

float GetCandidateScore(const FVector& Origin, const FVector& Forward, const FHitResult& Hit,
    const FIMGTraversalDetectorSettings& Settings, bool bSecondary)
{
	const float DistanceScore =
	    FMath::Clamp(
	        FVector::DistSquared2D(Origin, Hit.ImpactPoint) / FMath::Square(Settings.ScoreDistanceScale), 0.f, 1.f) *
	    Settings.DistanceScoreWeight;
	const float Facing = FMath::Clamp(-FVector::DotProduct(Hit.ImpactNormal.GetSafeNormal2D(), Forward), -1.f, 1.f);
	return (DistanceScore + (1.f - Facing) * 0.5f * Settings.HeadingScoreWeight) *
	    (bSecondary ? Settings.SecondaryHitPenalty : 1.f);
}

bool IsReachableAlongGroundSlope(const UWorld* World, const FHitResult& GroundHit, const FVector& GroundLocation,
    const FVector& LedgeLocation, const FVector& SurfaceForward, const FIMGTraversalDetectorSettings& Settings)
{
	const FVector GroundNormal = GroundHit.ImpactNormal.GetSafeNormal();
	if (GroundNormal.Z <= Settings.WalkableSlopeMinNormalZ ||
	    GroundNormal.Equals(FVector::UpVector, KINDA_SMALL_NUMBER))
	{
		return false;
	}
	const FVector SlopeDirection = FVector::VectorPlaneProject(SurfaceForward, GroundNormal).GetSafeNormal();
	if (SlopeDirection.Z <= 0.f)
	{
		return false;
	}
	const FVector ProjectionStart = GroundLocation + FVector::UpVector * WalkableSlopeBaseOffset;
	const FVector ProjectionEnd = ProjectionStart + SlopeDirection * WalkableSlopeProjectionLength;
	const FVector ClosestPoint = FMath::ClosestPointOnSegment(LedgeLocation, ProjectionStart, ProjectionEnd);
	const FVector Separation = LedgeLocation - ClosestPoint;
#if IMG_TRAVERSAL_DEBUG_ENABLED
	IMGTraversalDebug::Line(World, ProjectionStart, ProjectionEnd, FColor::Silver, 1.f,
		IMGTraversalDebug::ELifetime::Snapshot, EStage::Validate);
	IMGTraversalDebug::Line(World, ClosestPoint, LedgeLocation,
		Separation.Z < 0.f || Separation.Size() < Settings.WalkableSlopeDistanceTolerance ? FColor::Red : FColor::Green,
		1.f, IMGTraversalDebug::ELifetime::Snapshot, EStage::Validate);
#endif
	return Separation.Z < 0.f || Separation.Size() < Settings.WalkableSlopeDistanceTolerance;
}

bool IsIntersectionOnGroundSlope(const FHitResult& Hit, const FVector& GroundLocation, const FVector& GroundNormal,
    const FVector& AverageNormal)
{
	if (AverageNormal.IsNearlyZero() || GroundNormal.Z <= IntersectionSlopeMinNormalZ)
	{
		return false;
	}
	const FVector FromGround = Hit.ImpactPoint - GroundLocation;
	const bool bDistant = FromGround.SizeSquared2D() >= FMath::Square(IntersectionSlopeCheckDistance);
	if (!bDistant && (FromGround.Z < 0.f || FromGround.Z >= IntersectionSlopeCheckHeight))
	{
		return false;
	}
	const FVector Direction = FromGround.GetSafeNormal();
	const FVector Normal = bDistant ? Hit.ImpactNormal : AverageNormal;
	return FMath::Abs(FVector::DotProduct(GroundNormal - Normal, Direction)) < IntersectionSlopeDotTolerance;
}

bool MatchesCrossingRecommendation(const FIMGTraversalCandidate& Candidate, bool bRunning)
{
	struct FExitCondition
	{
		float MinHeight;
		float MaxHeight;
		float MinDepth;
		float MaxStandDepth;
		float MaxClamberDepth;
		float MinDrop;
		float MaxDrop;
		float MinVerticalClearance;
		float ExitClearance;
		bool bRequiresRunning;
	};

	static constexpr FExitCondition Conditions[] = {
	    {0.f, 80.f, 0.f, 32.5f, 35.f, 32.5f, TNumericLimits<float>::Max(), 120.f, 50.f, false},
	    {0.f, 80.f, 0.f, 57.5f, 57.5f, 32.5f, TNumericLimits<float>::Max(), 150.f, 75.f, true},
	    {80.f, TNumericLimits<float>::Max(), 0.f, 20.f, 20.f, 50.f, TNumericLimits<float>::Max(), 0.f, 65.f, false},
	    {80.f, TNumericLimits<float>::Max(), 0.f, 20.f, 35.f, 32.5f, 50.f, 0.f, 65.f, false},
	    {80.f, TNumericLimits<float>::Max(), 0.f, 50.f, 50.f, 50.f, TNumericLimits<float>::Max(), 0.f, 75.f, false},
	    {80.f, TNumericLimits<float>::Max(), 0.f, 70.f, 70.f, 50.f, TNumericLimits<float>::Max(), 0.f, 75.f, false},
	};

	for (const FExitCondition& Condition : Conditions)
	{
		if ((!Condition.bRequiresRunning || bRunning) && Candidate.ObstacleHeight > Condition.MinHeight &&
		    Candidate.ObstacleHeight <= Condition.MaxHeight && Candidate.ObstacleDepth >= Condition.MinDepth &&
		    Candidate.ObstacleDepth <=
		        (Candidate.ObstacleHeight < 80.f ? Condition.MaxStandDepth : Condition.MaxClamberDepth) &&
		    Candidate.DropHeight > Condition.MinDrop && Candidate.DropHeight < Condition.MaxDrop &&
		    Candidate.VerticalClearance >= Condition.MinVerticalClearance &&
		    Candidate.HorizontalClearance >= Candidate.ObstacleDepth + Condition.ExitClearance)
		{
			return true;
		}
	}
	return false;
}

bool TraceTop(UWorld& World, const FVector& Point, float StartZ, float EndZ, float ProbeRadius,
    ECollisionChannel TraceChannel, const FCollisionQueryParams& Params, TArray<FHitResult>& ScratchHits,
    FHitResult& OutHit, float MinNormalZ = 0.1f, const TCHAR* ProbeName = TEXT("Top"))
{
	const FVector Start(Point.X, Point.Y, StartZ);
	const FVector End(Point.X, Point.Y, EndZ);
	ScratchHits.Reset();
	GatherSurfaceHits(World, Start, End, ProbeRadius, TraceChannel, Params, ScratchHits);
	bool bHit = false;
	for (const FHitResult& Hit : ScratchHits)
	{
		const bool bValid = !Hit.bStartPenetrating && (Hit.ImpactNormal.Z + Hit.Normal.Z) * 0.5f > MinNormalZ;
#if IMG_TRAVERSAL_DEBUG_ENABLED
		if (IMGTraversalDebug::IsEnabled())
		{
			IMGTraversalDebug::Intersection(&World, Hit, bValid,
				FString::Printf(
					TEXT("%s N.Z %.2f/%.2f > %.2f"), ProbeName, Hit.ImpactNormal.Z, Hit.Normal.Z, MinNormalZ),
				EStage::Compute);
		}
#endif
		if (bValid)
		{
			OutHit = Hit;
			bHit = true;
			break;
		}
	}
#if IMG_TRAVERSAL_DEBUG_ENABLED
	if (IMGTraversalDebug::IsEnabled())
	{
		const FHitResult* DebugHit = bHit ? &OutHit : ScratchHits.IsEmpty() ? nullptr : &ScratchHits[0];
		IMGTraversalDebug::SweepSphere(&World, Start, End, ProbeRadius, DebugHit,
			bHit ? FString(ProbeName) : FString::Printf(TEXT("%s (no usable top)"), ProbeName), FColor::Yellow,
			EStage::Compute);
	}
#endif
	return bHit;
}

bool SampleHandhold(const FIMGTraversalQuery& Query, const FHitResult& Face, const FVector& Forward,
    float FrontEdgeVerticalSpan, float FrontEdgePlanarDrift, FIMGTraversalCandidate& Out,
    FHitResult (&SideTop)[2], EIMGTraversalFailure& Failure, bool& bOutPreferRequestDirection)
{
	bOutPreferRequestDirection = false;
	AIMGCharacter* Character = Query.Character.Get();
	const FIMGTraversalDetectorSettings& Settings = Query.Settings;
	const float SearchProbeSeparation = Settings.SearchProbeRadius * 2.f;
	const float TopProbeRadius = Settings.TopProbeRadius;
	const float TopProbeStartOffset = SearchProbeSeparation + Settings.SearchProbeRadius;
	const float TopProbeLength = SearchProbeSeparation * 2.f;
	const float TopHeightTolerance = Settings.TopHeightTolerance;
	UPrimitiveComponent* FaceComponent = Face.GetComponent();
	const UCapsuleComponent* Capsule = Character->GetCapsuleComponent();
	UIMGCharacterMovementComponent* Movement = Character->GetIMGMovementComponent();
	UWorld* World = Character->GetWorld();
	const float HalfHeight = Capsule->GetScaledCapsuleHalfHeight();
	const FVector Up = FVector::UpVector;
	const float FootZ = Character->GetActorLocation().Z - HalfHeight;
	const FVector FlatFaceNormal = Face.ImpactNormal.GetSafeNormal2D();
	const FVector SurfaceForward = -FlatFaceNormal;
	const FVector Right = FVector::CrossProduct(Up, SurfaceForward).GetSafeNormal();
	const float FacingDot = FVector::DotProduct(SurfaceForward, Forward);
	const float MinFacingDot = Query.Source == EIMGTraversalRequestSource::Automatic
	    ? Settings.AutomaticMinFacingDot : Settings.MinFacingDot;
	if (!IsSurfaceAllowed(FaceComponent, Query.Settings, Query.Source) || !World || FacingDot < MinFacingDot ||
	    Face.ImpactNormal.Z > MaxFaceNormalZ || SurfaceForward.IsNearlyZero() || Right.IsNearlyZero())
	{
		Failure = EIMGTraversalFailure::InvalidSurface;
#if IMG_TRAVERSAL_DEBUG_ENABLED
		if (IMGTraversalDebug::IsEnabled())
		{
			IMGTraversalDebug::MessageAt(Face.ImpactPoint + Up * 12.f,
				FString::Printf(TEXT("Face rejected: policy/normal | facing %.2f min %.2f | NZ %.2f"), FacingDot,
					MinFacingDot, Face.ImpactNormal.Z),
				EStage::Compute);
		}
#endif
		return false;
	}
	if (!AddObstacleComponent(Out, FaceComponent, Settings))
	{
		Failure = EIMGTraversalFailure::MovingTarget;
#if IMG_TRAVERSAL_DEBUG_ENABLED
		if (IMGTraversalDebug::IsEnabled())
		{
			IMGTraversalDebug::MessageAt(Face.ImpactPoint + Up * 15.f,
				FString::Printf(TEXT("MovingTarget: %s"), *GetNameSafe(FaceComponent)), EStage::Compute);
		}
#endif
		return false;
	}
#if IMG_TRAVERSAL_DEBUG_ENABLED
	IMGTraversalDebug::Point(
		World, Face.ImpactPoint, FColor::Yellow, 11.f, IMGTraversalDebug::ELifetime::Snapshot, EStage::Compute);
	IMGTraversalDebug::Arrow(World, Face.ImpactPoint, Face.ImpactPoint + Face.ImpactNormal * 40.f, FColor::Yellow,
		IMGTraversalDebug::ELifetime::Snapshot, EStage::Compute);
#endif
	FCollisionQueryParams Params(SCENE_QUERY_STAT(IMGTraversalTop), false, Character);
	TArray<FHitResult> ScratchHits;
	// Keep the probe over the detected face; its contact point follows inset and curved tops.
	const FVector ProbeOrigin = Face.ImpactPoint;
	FHitResult CenterTop;
	if (!TraceTop(*World, ProbeOrigin, Face.ImpactPoint.Z + TopProbeStartOffset,
	        Face.ImpactPoint.Z + TopProbeStartOffset - TopProbeLength, TopProbeRadius, Settings.TraceChannel, Params,
	        ScratchHits, CenterTop, Settings.HandholdMinNormalZ, TEXT("Center")))
	{
		Failure = EIMGTraversalFailure::NoFrontLedge;
#if IMG_TRAVERSAL_DEBUG_ENABLED
		IMGTraversalDebug::MessageAt(
			ProbeOrigin + Up * Settings.MaxHeight, TEXT("FrontLedge: top sweep missed"), EStage::Compute);
#endif
		return false;
	}
	UPrimitiveComponent* TopComponent = CenterTop.GetComponent();
	if (!IsSurfaceAllowed(TopComponent, Query.Settings, Query.Source))
	{
		Failure = EIMGTraversalFailure::InvalidSurface;
		return false;
	}
	if (!AddObstacleComponent(Out, TopComponent, Settings))
	{
		Failure = EIMGTraversalFailure::MovingTarget;
		return false;
	}
	const FHitResult* GroundHit = GetSupportingGroundHit(*Movement);
	const FVector GroundLocation = GetGroundReference(*Character, GroundHit);
	float Height = CenterTop.ImpactPoint.Z - (Settings.bUseGroundPositionForHeight ? GroundLocation.Z : FootZ);
	if (Height < Settings.MinHeight || Height > Settings.MaxHeight)
	{
		Failure = EIMGTraversalFailure::NoFrontLedge;
#if IMG_TRAVERSAL_DEBUG_ENABLED
		if (IMGTraversalDebug::IsEnabled())
		{
			IMGTraversalDebug::MessageAt(CenterTop.ImpactPoint + Up * 12.f,
				FString::Printf(
					TEXT("FrontLedge: height %.0f outside %.0f..%.0f"), Height, Settings.MinHeight, Settings.MaxHeight),
				EStage::Compute);
		}
#endif
		return false;
	}

	const bool bLowHandhold = Height < Settings.UseRequestDirectionBelowHeight;
	const bool bAngularSurface = HasSurfaceTag(FaceComponent, Settings.AngularSurfaceTag) ||
	    HasSurfaceTag(TopComponent, Settings.AngularSurfaceTag);
	const float SideOffset = FMath::Max(TopProbeRadius * 2.f, Settings.MinWidth * 0.5f - TopProbeRadius);
	bool bSideValid[2];
	for (int32 Index = 0; Index < 2; ++Index)
	{
		const float Offset = Index == 0 ? -SideOffset : SideOffset;
		bSideValid[Index] = TraceTop(*World, ProbeOrigin + Right * Offset, Face.ImpactPoint.Z + TopProbeStartOffset,
		                        Face.ImpactPoint.Z + TopProbeStartOffset - TopProbeLength, TopProbeRadius,
		                        Settings.TraceChannel, Params, ScratchHits, SideTop[Index], Settings.HandholdMinNormalZ,
		                        Index == 0 ? TEXT("Left") : TEXT("Right")) &&
		    FMath::Abs(SideTop[Index].ImpactPoint.Z - CenterTop.ImpactPoint.Z) <= TopHeightTolerance &&
		    IsSurfaceAllowed(SideTop[Index].GetComponent(), Query.Settings, Query.Source);
#if IMG_TRAVERSAL_DEBUG_ENABLED
		if (IMGTraversalDebug::IsEnabled())
		{
			IMGTraversalDebug::MessageAt(ProbeOrigin + Right * Offset + Up * 10.f,
				FString::Printf(TEXT("%s support %s | tolerance %.1f"), Index == 0 ? TEXT("Left") : TEXT("Right"),
					bSideValid[Index] ? TEXT("PASS") : TEXT("FAIL"), TopHeightTolerance),
				EStage::Compute);
		}
#endif
	}
	if (!(bSideValid[0] && bSideValid[1]))
	{
		// Recentring is reserved for high, ordinary ledges, matching the reference adjacency fallback.
		if (Query.Source == EIMGTraversalRequestSource::Automatic || bLowHandhold || bAngularSurface ||
		    bSideValid[0] == bSideValid[1])
		{
			Failure = EIMGTraversalFailure::InsufficientWidth;
			return false;
		}
		const int32 ValidSide = bSideValid[0] ? 0 : 1;
		const float Sign = ValidSide == 0 ? -1.f : 1.f;
		FHitResult Outer;
		if (!TraceTop(*World, ProbeOrigin + Right * (SideOffset * 2.f * Sign), Face.ImpactPoint.Z + TopProbeStartOffset,
		        Face.ImpactPoint.Z + TopProbeStartOffset - TopProbeLength, TopProbeRadius, Settings.TraceChannel,
		        Params, ScratchHits, Outer, Settings.HandholdMinNormalZ, TEXT("Single-side outer")) ||
		    FMath::Abs(Outer.ImpactPoint.Z - CenterTop.ImpactPoint.Z) > TopHeightTolerance ||
		    !IsSurfaceAllowed(Outer.GetComponent(), Query.Settings, Query.Source) ||
		    !AddObstacleComponent(Out, Outer.GetComponent(), Settings))
		{
			Failure = EIMGTraversalFailure::InsufficientWidth;
			return false;
		}
		SideTop[1 - ValidSide] = CenterTop;
		CenterTop = SideTop[ValidSide];
		TopComponent = CenterTop.GetComponent();
		if (!AddObstacleComponent(Out, TopComponent, Settings))
		{
			Failure = EIMGTraversalFailure::MovingTarget;
			return false;
		}
		SideTop[ValidSide] = Outer;
	}
	if (bSideValid[0] && bSideValid[1] && bLowHandhold &&
	    FVector::DistSquared2D(SideTop[0].ImpactPoint, SideTop[1].ImpactPoint) <
	        FMath::Square(TopProbeRadius * 6.f * 0.6f))
	{
		const float Sign = FVector::DistSquared2D(CenterTop.ImpactPoint, SideTop[0].ImpactPoint) <
		        FVector::DistSquared2D(CenterTop.ImpactPoint, SideTop[1].ImpactPoint)
		    ? -1.f
		    : 1.f;
		FHitResult Additional;
		if (!TraceTop(*World, ProbeOrigin + Right * (TopProbeRadius * 3.f * Sign),
		        Face.ImpactPoint.Z + TopProbeStartOffset, Face.ImpactPoint.Z + TopProbeStartOffset - TopProbeLength,
		        TopProbeRadius, Settings.TraceChannel, Params, ScratchHits, Additional, Settings.HandholdMinNormalZ, TEXT("Narrow extra")) ||
		    FMath::Abs(Additional.ImpactPoint.Z - CenterTop.ImpactPoint.Z) > TopHeightTolerance ||
		    !IsSurfaceAllowed(Additional.GetComponent(), Query.Settings, Query.Source) ||
		    !AddObstacleComponent(Out, Additional.GetComponent(), Settings))
		{
			Failure = EIMGTraversalFailure::InsufficientWidth;
			return false;
		}
	}
	Height = CenterTop.ImpactPoint.Z - (Settings.bUseGroundPositionForHeight ? GroundLocation.Z : FootZ);
	if (Height < Settings.MinHeight || Height > Settings.MaxHeight)
	{
		Failure = EIMGTraversalFailure::NoFrontLedge;
		return false;
	}
	const bool bFaceStairs = HasSurfaceTag(FaceComponent, Settings.StairSurfaceTag);
	const bool bTopStairs = HasSurfaceTag(TopComponent, Settings.StairSurfaceTag);
	const bool bTaggedStairs = bFaceStairs || bTopStairs;
	const bool bOnStairs = GroundHit && HasSurfaceTag(GroundHit->GetComponent(), Settings.StairSurfaceTag);
	const float MinStairEdgeSpan = bTaggedStairs ? Settings.TaggedStairMinEdgeSpan : Settings.StairMinEdgeSpan;
	const bool bRejectStairProfile = (bTaggedStairs || bOnStairs) &&
	    (FrontEdgeVerticalSpan < MinStairEdgeSpan ||
	        (FrontEdgeVerticalSpan < Settings.StairAmbiguousEdgeSpan &&
	            FrontEdgePlanarDrift > Settings.StairMaxPlanarDrift));
#if IMG_TRAVERSAL_DEBUG_ENABLED
	if (IMGTraversalDebug::IsEnabled())
	{
		IMGTraversalDebug::MessageAt(CenterTop.ImpactPoint + Up * 32.f,
			FString::Printf(
				TEXT("Stair profile %s | tag %s | face/top/support %d/%d/%d\nSpan %.3f cutoff %.3f drift %.3f"),
				bRejectStairProfile				   ? TEXT("rejected")
					: (bTaggedStairs || bOnStairs) ? TEXT("passed")
												   : TEXT("inactive"),
				*Settings.StairSurfaceTag.ToString(), bFaceStairs, bTopStairs, bOnStairs, FrontEdgeVerticalSpan,
				MinStairEdgeSpan, FrontEdgePlanarDrift),
			EStage::Compute);
	}
#endif
	if (bRejectStairProfile)
	{
		Failure = EIMGTraversalFailure::InvalidSurface;
		return false;
	}
	if (Query.Source == EIMGTraversalRequestSource::Automatic && (bTaggedStairs || bOnStairs) && GroundHit)
	{
		const FVector Downhill = GroundHit->ImpactNormal.GetSafeNormal2D();
		if (!Downhill.IsNearlyZero() &&
		    FVector::DotProduct(Forward, Downhill) >= StairDownhillFacingDot)
		{
			Failure = EIMGTraversalFailure::InvalidSurface;
#if IMG_TRAVERSAL_DEBUG_ENABLED
			IMGTraversalDebug::Arrow(World, GroundLocation, GroundLocation + Downhill * 60.f, FColor::Red,
				IMGTraversalDebug::ELifetime::Snapshot, EStage::Compute);
			IMGTraversalDebug::MessageAt(
				CenterTop.ImpactPoint + Up * 12.f, TEXT("Automatic: stairs downhill rejected"), EStage::Compute);
#endif
			return false;
		}
	}
	for (const FHitResult& Side : SideTop)
	{
		if (!AddObstacleComponent(Out, Side.GetComponent(), Settings))
		{
			Failure = EIMGTraversalFailure::MovingTarget;
			return false;
		}
	}
#if IMG_TRAVERSAL_DEBUG_ENABLED
	IMGTraversalDebug::Line(World, SideTop[0].ImpactPoint, SideTop[1].ImpactPoint, FColor::Yellow, 2.f,
		IMGTraversalDebug::ELifetime::Snapshot, EStage::Compute);
	if (IMGTraversalDebug::IsEnabled())
	{
		IMGTraversalDebug::MessageAt(CenterTop.ImpactPoint + Up * 20.f,
			FString::Printf(TEXT("Hand pair Z %.1f..%.1f (not EdgeSpan)"),
				FMath::Min(SideTop[0].ImpactPoint.Z, SideTop[1].ImpactPoint.Z),
				FMath::Max(SideTop[0].ImpactPoint.Z, SideTop[1].ImpactPoint.Z)),
			EStage::Compute);
	}
#endif

	Out.FrontLedge = FTransform(FRotationMatrix::MakeFromXZ(SurfaceForward, Up).Rotator(), CenterTop.ImpactPoint);
	Out.HitComponent = FaceComponent;
	Out.FrontLedgeComponent = TopComponent;
	Out.FrontLedgeNormal = Face.ImpactNormal;
	Out.ApproachDirection = Forward;
	Out.ObstacleHeight = Height;
	Out.FrontEdgeVerticalSpan = FrontEdgeVerticalSpan;
	Out.FrontEdgePlanarDrift = FrontEdgePlanarDrift;
	Out.DetectionTime = World->GetTimeSeconds();
	Out.Speed = Movement->Velocity.Size2D();
	Out.GroundLocation = GroundLocation;
	Out.RequestSource = Query.Source;
	Out.MovementMode = Movement->MovementMode;
	Out.bHasFrontLedge = true;
	bOutPreferRequestDirection = Height < Settings.UseRequestDirectionBelowHeight ||
	    (bAngularSurface && FacingDot > AngularSurfaceFacingDot);
	return true;
}

bool ValidateCandidateDirection(const FIMGTraversalQuery& Query, const FIMGTraversalCandidate& Handhold,
    const FHitResult (&SideTop)[2], const FVector& Forward, TConstArrayView<FHitResult> ApproachHits,
    bool bUseRequestDirection, FIMGTraversalCandidate& Out, EIMGTraversalFailure& Failure)
{
	// Each direction starts from sampled handhold geometry, never the previous direction's partial results.
	Out = Handhold;
	AIMGCharacter* Character = Query.Character.Get();
	const FIMGTraversalDetectorSettings& Settings = Query.Settings;
	UIMGCharacterMovementComponent* Movement = Character->GetIMGMovementComponent();
	UWorld* World = Character->GetWorld();
	const UCapsuleComponent* Capsule = Character->GetCapsuleComponent();
	const float Radius = Capsule->GetScaledCapsuleRadius();
	const float HalfHeight = Capsule->GetScaledCapsuleHalfHeight();
	const FVector Up = FVector::UpVector;
	const float FootZ = Character->GetActorLocation().Z - HalfHeight;
	const FHitResult* GroundHit = GetSupportingGroundHit(*Movement);
	const FVector GroundLocation = Handhold.GroundLocation;
	UPrimitiveComponent* TopComponent = Handhold.FrontLedgeComponent.Get();
	FVector SurfaceForward = -Handhold.FrontLedgeNormal.GetSafeNormal2D();
	const FVector Right = FVector::CrossProduct(Up, SurfaceForward).GetSafeNormal();
	const float MinFacingDot = Query.Source == EIMGTraversalRequestSource::Automatic
	    ? Settings.AutomaticMinFacingDot : Settings.MinFacingDot;
	const float TopProbeRadius = Settings.TopProbeRadius;
	const float DepthProbeRadius = Settings.DepthProbeRadius;
	const float DepthProbeSpacing = DepthProbeRadius * 2.f;
	const float DepthHeightTolerance = Settings.DepthHeightTolerance;
	const float HorizontalClearanceRadius = Settings.HorizontalClearanceRadius;
	const float HorizontalClearanceVerticalOffset = Settings.HorizontalClearanceVerticalOffset;
	const float HorizontalClearanceBackOffset = Settings.HorizontalClearanceBackOffset;
	const float VerticalClearanceRadius = Settings.VerticalClearanceRadius;
	const float HandholdPathVerticalOffset = Settings.HandholdPathVerticalOffset;
	const float HandholdPathNormalOffset = Settings.HandholdPathNormalOffset;
	FCollisionQueryParams Params(SCENE_QUERY_STAT(IMGTraversalVolume), false, Character);
	FVector FrontPoint = Handhold.FrontLedge.GetLocation();
	if (bUseRequestDirection)
	{
		// Intersect the request with actual adjacent contacts, including their height variation.
		const FVector EdgeStart = SideTop[0].ImpactPoint;
		const FVector EdgeEnd = SideTop[1].ImpactPoint;
		const FVector Edge = EdgeEnd - EdgeStart;
		const float Denominator = Forward.X * Edge.Y - Forward.Y * Edge.X;
		if (!FMath::IsNearlyZero(Denominator))
		{
			const FVector ToEdge = EdgeStart - Character->GetActorLocation();
			const float AlongHeading = (ToEdge.X * Edge.Y - ToEdge.Y * Edge.X) / Denominator;
			const float AlongEdge = (ToEdge.X * Forward.Y - ToEdge.Y * Forward.X) / Denominator;
			const FVector AdjustedPoint = EdgeStart + Edge * AlongEdge;
			if (AlongHeading >= 0.f && !AdjustedPoint.ContainsNaN() &&
			    FVector::DistSquared(AdjustedPoint, FrontPoint) <= FMath::Square(MaxHandholdAdjustment))
			{
				FrontPoint = AdjustedPoint;
			}
		}
		SurfaceForward = Forward;
	}
#if IMG_TRAVERSAL_DEBUG_ENABLED
	IMGTraversalDebug::Point(
		World, FrontPoint, FColor::Yellow, 10.f, IMGTraversalDebug::ELifetime::Snapshot, EStage::Compute);
	IMGTraversalDebug::Point(World, Handhold.FrontLedge.GetLocation(), FColor::Cyan, 8.f,
		IMGTraversalDebug::ELifetime::Snapshot, EStage::Compute);
	IMGTraversalDebug::Line(World, Handhold.FrontLedge.GetLocation(), FrontPoint, FColor::Yellow, 1.f,
		IMGTraversalDebug::ELifetime::Snapshot, EStage::Compute);
	IMGTraversalDebug::Arrow(World, FrontPoint, FrontPoint + SurfaceForward * 40.f, FColor::Yellow,
		IMGTraversalDebug::ELifetime::Snapshot, EStage::Compute);
	IMGTraversalDebug::MessageAt(FrontPoint + Up * 8.f,
		bUseRequestDirection ? (Handhold.ObstacleHeight >= Settings.UseRequestDirectionBelowHeight
									   ? TEXT("Handhold: angular request heading")
									   : TEXT("Handhold: request heading"))
							 : TEXT("Handhold: face heading"),
		EStage::Compute);
#endif
	const float Height = FrontPoint.Z - (Settings.bUseGroundPositionForHeight ? GroundLocation.Z : FootZ);
	if (Height < Settings.MinHeight || Height > Settings.MaxHeight)
	{
		Failure = EIMGTraversalFailure::NoFrontLedge;
#if IMG_TRAVERSAL_DEBUG_ENABLED
		if (IMGTraversalDebug::IsEnabled())
		{
			IMGTraversalDebug::MessageAt(FrontPoint + Up * 12.f,
				FString::Printf(
					TEXT("Adjusted height %.1f outside %.1f..%.1f"), Height, Settings.MinHeight, Settings.MaxHeight),
				EStage::Compute);
		}
#endif
		return false;
	}
	const FVector ToLedge = (FrontPoint - Character->GetActorLocation()).GetSafeNormal2D();
	if (FVector::DotProduct(Forward, ToLedge) < MinFacingDot)
	{
		Failure = EIMGTraversalFailure::InvalidSurface;
#if IMG_TRAVERSAL_DEBUG_ENABLED
		if (IMGTraversalDebug::IsEnabled())
		{
			IMGTraversalDebug::MessageAt(FrontPoint + Up * 12.f,
				FString::Printf(
					TEXT("To-handhold facing %.2f < %.2f"), FVector::DotProduct(Forward, ToLedge), MinFacingDot),
				EStage::Compute);
		}
#endif
		return false;
	}
	if (GroundHit && IsReachableAlongGroundSlope(World, *GroundHit, GroundLocation, FrontPoint, SurfaceForward, Settings))
	{
		Failure = EIMGTraversalFailure::InvalidSurface;
#if IMG_TRAVERSAL_DEBUG_ENABLED
		IMGTraversalDebug::MessageAt(
			FrontPoint + Up * 20.f, TEXT("Surface: reachable along ground slope"), EStage::Validate);
#endif
		return false;
	}
	const FRotator Facing = FRotationMatrix::MakeFromXZ(SurfaceForward, Up).Rotator();
	Out.FrontLedge = FTransform(Facing, FrontPoint);
	Out.ObstacleHeight = Height;
	const USkeletalMeshComponent* Mesh = Character->GetMesh();
	Out.DistanceToLedge =
	    FVector::Distance(FrontPoint, Mesh ? Mesh->GetComponentLocation() : Character->GetActorLocation());
	Out.PlanarDistanceToLedge = FVector::Dist2D(FrontPoint, Character->GetActorLocation());
	Out.bHasHighOpenApproach =
	    Height > HighOpenApproachMinHeight && Out.MidHeightApproachClearance >= HighOpenApproachMinClearance;
	const float HandholdDistance = FVector::Dist2D(Character->GetActorLocation(), FrontPoint);
	const float CapsuleTop = Character->GetActorLocation().Z + HalfHeight;
	if (CapsuleTop > FrontPoint.Z && HandholdDistance > NearObstructionCheckDistance)
	{
		for (const FHitResult& Hit : ApproachHits)
		{
			if (Hit.bBlockingHit && Hit.ImpactPoint.Z > Character->GetActorLocation().Z &&
			    Hit.ImpactPoint.Z < CapsuleTop &&
			    FVector::Dist2D(Character->GetActorLocation(), Hit.ImpactPoint) < HandholdDistance &&
			    FVector::Dist2D(Hit.ImpactPoint, FrontPoint) > NearObstructionLedgeTolerance)
			{
				Failure = EIMGTraversalFailure::BlockedPath;
#if IMG_TRAVERSAL_DEBUG_ENABLED
				IMGTraversalDebug::Intersection(
					World, Hit, false, TEXT("Near upper-body obstruction"), EStage::Validate);
				IMGTraversalDebug::Line(World, Hit.ImpactPoint, FrontPoint, FColor::Red, 1.f,
					IMGTraversalDebug::ELifetime::Snapshot, EStage::Validate);
#endif
				return false;
			}
		}
	}
	int32 LargeApproachAngles = 0;
	if (HandholdDistance > 45.f)
	{
		for (int32 Index = 0; Index < ApproachHits.Num(); ++Index)
		{
			const FHitResult& Hit = ApproachHits[Index];
			if (!Hit.bBlockingHit)
			{
				continue;
			}
			const float Distance = FVector::Dist2D(Character->GetActorLocation(), Hit.ImpactPoint);
			FVector Point = Character->GetActorLocation() +
			    (FrontPoint - Character->GetActorLocation()).GetSafeNormal2D() * Distance;
			Point.Z = Hit.ImpactPoint.Z;
			const FVector Difference = FrontPoint - Point;
			if (Distance < HandholdDistance && Difference.Size2D() > 10.5f &&
			    Difference.Z > (Index == 0 ? 20.f : 30.f) && Point.Z - GroundLocation.Z > 40.f)
			{
				const float Angle =
				    FMath::RadiansToDegrees(FMath::Acos(FMath::Clamp(Difference.GetSafeNormal().Z, -1.f, 1.f)));
				Out.ClimbAngle = FMath::Max(Out.ClimbAngle, Angle);
#if IMG_TRAVERSAL_DEBUG_ENABLED
				IMGTraversalDebug::Line(World, Point, FrontPoint, FColor::Cyan, 1.f,
					IMGTraversalDebug::ELifetime::Snapshot, EStage::Validate);
				if (IMGTraversalDebug::IsEnabled())
				{
					IMGTraversalDebug::MessageAt(
						Point, FString::Printf(TEXT("Climb angle[%d] %.1f"), Index, Angle), EStage::Validate);
				}
#endif
				if (Angle > Settings.LargeApproachAngle)
				{
					++LargeApproachAngles;
				}
			}
		}
	}
	if (LargeApproachAngles > 1 && Out.ClimbAngle > Settings.MaxApproachAngle)
	{
		Failure = EIMGTraversalFailure::BlockedPath;
#if IMG_TRAVERSAL_DEBUG_ENABLED
		if (IMGTraversalDebug::IsEnabled())
		{
			IMGTraversalDebug::MessageAt(FrontPoint + Up * 12.f,
				FString::Printf(TEXT("Approach rejected: %d large angles, %.1f > %.1f"), LargeApproachAngles,
					Out.ClimbAngle, Settings.MaxApproachAngle),
				EStage::Validate);
		}
#endif
		return false;
	}

	const double CenterTopZ = Handhold.FrontLedge.GetLocation().Z;
	Out.TopSupportHeightRange = FVector2D(CenterTopZ, CenterTopZ);
	auto IncludeTopHeight = [&Out](double SampleZ)
	{
		Out.TopSupportHeightRange.X = FMath::Min(Out.TopSupportHeightRange.X, SampleZ);
		Out.TopSupportHeightRange.Y = FMath::Max(Out.TopSupportHeightRange.Y, SampleZ);
	};
	IncludeTopHeight(FrontPoint.Z);
	IncludeTopHeight(SideTop[0].ImpactPoint.Z);
	IncludeTopHeight(SideTop[1].ImpactPoint.Z);

	FVector LastTopPoint = FrontPoint;
	UPrimitiveComponent* LastTopComponent = TopComponent;
	FVector FirstInvalidPoint = FrontPoint;
	FHitResult FirstDropHit;
	bool bHasDropHit = false;
	bool bHitRisingObstacle = false;
	const int32 DepthSamples =
	    FMath::Clamp(FMath::CeilToInt(Settings.MaxDepth / DepthProbeSpacing), 1, Settings.MaxDepthSamples);
	const float DepthStartOffset = HorizontalClearanceVerticalOffset + 2.f * HorizontalClearanceRadius * 2.f -
	    (DepthProbeRadius - HorizontalClearanceRadius) - HorizontalClearanceRadius;
	bool bFoundEdge = false;
	FVector NormalSum = FVector::ZeroVector;
	FVector HighestTop = FrontPoint;
	int32 NormalCount = 0;
	int32 FirstChangedIndex = INDEX_NONE;
	FVector PreviousPoint = FrontPoint;
	float MaximumDrop = 0.f;
	bool bMissingDepth = false;
	int32 MissingDepthIndex = INDEX_NONE;
	const int32 MinimumSamples = Query.Source == EIMGTraversalRequestSource::Automatic
	    ? FMath::Min(Settings.AutomaticMinDepthSamples, DepthSamples)
	    : 1;
	for (int32 Index = 0; Index < DepthSamples; ++Index)
	{
		const FVector Probe = FrontPoint + SurfaceForward * (DepthProbeSpacing * Index);
		const FVector Start = Probe + Up * DepthStartOffset;
		const FVector End = Start - Up * Settings.DepthProbeLength;
		FHitResult Hit;
		// Preserve the nearest geometry from either policy; a rear floor need not be climbable.
		IMG_TRAVERSAL_QUERY(World->SweepSingleByChannel(Hit, Start, End, FQuat::Identity,
		    Settings.TraceChannel, FCollisionShape::MakeSphere(DepthProbeRadius), Params));
		if (Settings.FloorTraceChannel != Settings.TraceChannel)
		{
			FHitResult FloorHit;
			if (IMG_TRAVERSAL_QUERY(World->SweepSingleByChannel(FloorHit, Start, End, FQuat::Identity,
			        Settings.FloorTraceChannel, FCollisionShape::MakeSphere(DepthProbeRadius), Params)) &&
			    (!Hit.bBlockingHit || FloorHit.Time < Hit.Time))
			{
				Hit = FloorHit;
			}
		}
		const bool bHit = Hit.bBlockingHit && !Hit.bStartPenetrating;
#if IMG_TRAVERSAL_DEBUG_ENABLED
		if (IMGTraversalDebug::IsEnabled())
		{
			IMGTraversalDebug::SweepSphere(World, Start, End, DepthProbeRadius, Hit.bBlockingHit ? &Hit : nullptr,
				FString::Printf(TEXT("Depth %d/%d"), Index + 1, DepthSamples), FColor::Green, EStage::Validate);
		}
#endif
		// A blocked depth sample does not invalidate the independently tested handhold or prove a new rear edge.
		if (Hit.bBlockingHit && Hit.bStartPenetrating)
		{
#if IMG_TRAVERSAL_DEBUG_ENABLED
			if (IMGTraversalDebug::IsEnabled())
			{
				IMGTraversalDebug::MessageAt(Start,
					FString::Printf(TEXT("Depth %d stopped: initial overlap | retain verified geometry, rear edge %s"),
						Index + 1, bFoundEdge ? TEXT("confirmed earlier") : TEXT("unconfirmed")),
					EStage::Validate);
			}
#endif
			break;
		}
		if (bHit)
		{
			if (Hit.ImpactNormal.Z >= 0.f)
			{
				NormalSum += Hit.ImpactNormal;
				++NormalCount;
			}
			if (Hit.ImpactPoint.Z > HighestTop.Z)
			{
				HighestTop = Hit.ImpactPoint;
			}
			MaximumDrop = FMath::Max(MaximumDrop, FrontPoint.Z - Hit.ImpactPoint.Z);
		}
		const bool bChanged = !bHit || FMath::Abs(Hit.ImpactPoint.Z - PreviousPoint.Z) > DepthHeightTolerance;
#if IMG_TRAVERSAL_DEBUG_ENABLED
		if (IMGTraversalDebug::IsEnabled())
		{
			IMGTraversalDebug::MessageAt(bHit ? Hit.ImpactPoint + Up * 6.f : Probe,
				FString::Printf(TEXT("Depth %d %s | dZ %.1f tol %.1f"), Index,
					!bHit									  ? TEXT("missing")
						: !bChanged							  ? TEXT("support")
						: Hit.ImpactPoint.Z > PreviousPoint.Z ? TEXT("rise")
															  : TEXT("drop"),
					bHit ? Hit.ImpactPoint.Z - PreviousPoint.Z : 0.f, DepthHeightTolerance),
				EStage::Validate);
		}
#endif
		if (bChanged && FirstChangedIndex == INDEX_NONE)
		{
			FirstChangedIndex = Index;
			FirstInvalidPoint = Probe;
			bHitRisingObstacle = bHit && Hit.ImpactPoint.Z > PreviousPoint.Z + DepthHeightTolerance;
			bFoundEdge = !bHitRisingObstacle;
			if (bHit && !bHitRisingObstacle)
			{
				FirstDropHit = Hit;
				bHasDropHit = true;
				Out.DropHeight = FMath::Max(FrontPoint.Z - Hit.ImpactPoint.Z, 0.f);
			}
			else if (!bHit)
			{
				Out.DropHeight = Settings.DepthProbeLength;
			}
		}
		if (!bHit)
		{
			bMissingDepth = true;
			MissingDepthIndex = Index;
			break;
		}
		if (FirstChangedIndex == INDEX_NONE)
		{
			LastTopPoint = Hit.ImpactPoint;
			LastTopComponent = Hit.GetComponent();
			if (!IsSurfaceAllowed(LastTopComponent, Query.Settings, Query.Source))
			{
				Failure = EIMGTraversalFailure::InvalidSurface;
				return false;
			}
			if (!AddObstacleComponent(Out, LastTopComponent, Settings))
			{
				Failure = EIMGTraversalFailure::MovingTarget;
				return false;
			}
			IncludeTopHeight(LastTopPoint.Z);
		}
		PreviousPoint = Hit.ImpactPoint;
		if (FirstChangedIndex != INDEX_NONE && Index + 1 >= MinimumSamples)
		{
			break;
		}
	}
	if (bFoundEdge)
	{
		FVector ValidPoint = LastTopPoint;
		FVector InvalidPoint = FirstInvalidPoint;
		TArray<FHitResult> RefineScratchHits;
		for (int32 Iteration = 0; Iteration < Settings.BackLedgeRefinementSteps; ++Iteration)
		{
			const FVector Probe = FMath::Lerp(ValidPoint, InvalidPoint, 0.5f);
			FHitResult RefineHit;
			const float RefineRange = DepthHeightTolerance + TopProbeRadius;
			if (TraceTop(*World, Probe, LastTopPoint.Z + RefineRange, LastTopPoint.Z - RefineRange,
			        TopProbeRadius, Settings.TraceChannel, Params, RefineScratchHits, RefineHit,
			        Settings.HandholdMinNormalZ, TEXT("Back refine")) &&
			    FMath::Abs(RefineHit.ImpactPoint.Z - LastTopPoint.Z) <= DepthHeightTolerance)
			{
				ValidPoint = RefineHit.ImpactPoint;
				if (!IsSurfaceAllowed(RefineHit.GetComponent(), Query.Settings, Query.Source))
				{
					Failure = EIMGTraversalFailure::InvalidSurface;
					return false;
				}
				if (!AddObstacleComponent(Out, RefineHit.GetComponent(), Settings))
				{
					Failure = EIMGTraversalFailure::MovingTarget;
					return false;
				}
				LastTopComponent = RefineHit.GetComponent();
				IncludeTopHeight(ValidPoint.Z);
			}
			else
			{
				InvalidPoint = Probe;
			}
#if IMG_TRAVERSAL_DEBUG_ENABLED
			IMGTraversalDebug::Line(World, ValidPoint, InvalidPoint, FColor::Orange, 1.f,
				IMGTraversalDebug::ELifetime::Snapshot, EStage::Validate);
#endif
		}
		LastTopPoint = ValidPoint;
	}
	Out.ObstacleDepth = FVector::Dist2D(FrontPoint, LastTopPoint);
	Out.bHasBackLedge = bFoundEdge;
	Out.BackLedge = FTransform(Facing, LastTopPoint);
	Out.BackLedgeComponent = LastTopComponent;
	Out.BackLedgeNormal = SurfaceForward;
#if IMG_TRAVERSAL_DEBUG_ENABLED
	IMGTraversalDebug::Line(
		World, FrontPoint, LastTopPoint, FColor::Orange, 2.f, IMGTraversalDebug::ELifetime::Snapshot, EStage::Validate);
	IMGTraversalDebug::Point(World, LastTopPoint, bFoundEdge ? FColor::Orange : FColor::Silver, 10.f,
		IMGTraversalDebug::ELifetime::Snapshot, EStage::Validate);
#endif
	if (Out.bHasBackLedge)
	{
		FHitResult BackFace;
		const FVector BackFaceHeight = LastTopPoint - Up * FMath::Min(25.f, Height * 0.25f);
		const FVector BackFaceStart = BackFaceHeight + SurfaceForward * (DepthProbeSpacing + 5.f);
		const FVector BackFaceEnd = BackFaceHeight - SurfaceForward * (DepthProbeSpacing + 5.f);
		const bool bBackFaceHit = IMG_TRAVERSAL_QUERY(World->LineTraceSingleByChannel(
									  BackFace, BackFaceStart, BackFaceEnd, Settings.TraceChannel, Params)) &&
			BackFace.bBlockingHit;
#if IMG_TRAVERSAL_DEBUG_ENABLED
		IMGTraversalDebug::Line(World, BackFaceStart, bBackFaceHit ? BackFace.ImpactPoint : BackFaceEnd,
			bBackFaceHit ? FColor::Orange : FColor::Red, 1.5f, IMGTraversalDebug::ELifetime::Snapshot,
			EStage::Validate);
		if (bBackFaceHit)
		{
			IMGTraversalDebug::Intersection(World, BackFace,
				!BackFace.bStartPenetrating && Out.ObstacleComponents.Contains(BackFace.GetComponent()) &&
					FVector::DotProduct(BackFace.ImpactNormal, SurfaceForward) > 0.f,
				TEXT("Back face: tracked obstacle/outward normal"), EStage::Validate);
		}
#endif
		if (bBackFaceHit && !BackFace.bStartPenetrating &&
		    Out.ObstacleComponents.Contains(BackFace.GetComponent()) &&
		    FVector::DotProduct(BackFace.ImpactNormal, SurfaceForward) > 0.f)
		{
			Out.BackLedgeNormal = BackFace.ImpactNormal;
		}
	}

	FCollisionQueryParams ApproachParams(SCENE_QUERY_STAT(IMGTraversalApproachPath), false, Character);
	FHitResult ApproachPathHit;
	const float ApproachRadius = FMath::Max(Radius * 0.5f, 5.f);
	const FVector ApproachStart = Character->GetActorLocation();
	const FVector ApproachEnd =
	    FrontPoint + Up * HandholdPathVerticalOffset - SurfaceForward * HandholdPathNormalOffset;
	const bool bApproachBlocked =
		IMG_TRAVERSAL_QUERY(World->SweepSingleByChannel(ApproachPathHit, ApproachStart, ApproachEnd, FQuat::Identity,
			Settings.TraceChannel, FCollisionShape::MakeSphere(ApproachRadius), ApproachParams)) &&
		ApproachPathHit.bBlockingHit;
#if IMG_TRAVERSAL_DEBUG_ENABLED
	IMGTraversalDebug::SweepSphere(World, ApproachStart, ApproachEnd, ApproachRadius,
		bApproachBlocked ? &ApproachPathHit : nullptr, TEXT("Approach"), FColor::Cyan, EStage::Validate);
#endif
	if (bApproachBlocked)
	{
		Failure = EIMGTraversalFailure::BlockedPath;
#if IMG_TRAVERSAL_DEBUG_ENABLED
		IMGTraversalDebug::MessageAt(
			ApproachPathHit.ImpactPoint + Up * 12.f, TEXT("BlockedPath: handhold capsule"), EStage::Validate);
#endif
		return false;
	}

	const FVector VerticalClearanceStart = FrontPoint + SurfaceForward * VerticalClearanceRadius +
	    Up * (HorizontalClearanceVerticalOffset + HorizontalClearanceRadius);
	const FVector VerticalClearanceEnd(VerticalClearanceStart.X, VerticalClearanceStart.Y,
	    FrontPoint.Z + FMath::Max3(HorizontalClearanceVerticalOffset + HorizontalClearanceRadius,
	        HalfHeight * 2.f - 5.f, Settings.MaxHeight));
	FHitResult VerticalClearanceHit;
	FCollisionQueryParams VerticalClearanceParams(SCENE_QUERY_STAT(IMGTraversalVerticalClearance), false, Character);
	const bool bVerticalClearanceHit =
		IMG_TRAVERSAL_QUERY(World->SweepSingleByChannel(VerticalClearanceHit, VerticalClearanceStart,
			VerticalClearanceEnd, FQuat::Identity, Settings.TraceChannel,
			FCollisionShape::MakeSphere(VerticalClearanceRadius), VerticalClearanceParams)) &&
		VerticalClearanceHit.bBlockingHit;
	Out.VerticalClearance = bVerticalClearanceHit
	    ? (VerticalClearanceHit.bStartPenetrating ? 0.f
	        : FMath::Clamp(VerticalClearanceHit.ImpactPoint.Z - FrontPoint.Z, 0.f, Settings.MaxHeight))
	    : Settings.MaxHeight;
#if IMG_TRAVERSAL_DEBUG_ENABLED
	IMGTraversalDebug::SweepSphere(World, VerticalClearanceStart, VerticalClearanceEnd, VerticalClearanceRadius,
		bVerticalClearanceHit ? &VerticalClearanceHit : nullptr, TEXT("Vertical clearance"), FColor::Yellow,
		EStage::Validate);
	if (IMGTraversalDebug::IsEnabled())
	{
		IMGTraversalDebug::MessageAt(VerticalClearanceEnd + Right * 10.f,
			FString::Printf(TEXT("VClear %.1f cm (%s)"), Out.VerticalClearance,
				bVerticalClearanceHit ? TEXT("surface") : TEXT("configured cap")),
			EStage::Validate);
	}
#endif

	FVector ClearanceDirection = SurfaceForward;
	Out.GroundNormal = NormalCount > 0 && !NormalSum.IsNearlyZero() ? NormalSum.GetSafeNormal() : Up;
#if IMG_TRAVERSAL_DEBUG_ENABLED
	IMGTraversalDebug::Point(
		World, HighestTop, FColor::Green, 10.f, IMGTraversalDebug::ELifetime::Snapshot, EStage::Validate);
	IMGTraversalDebug::Arrow(World, HighestTop, HighestTop + Out.GroundNormal * 30.f, FColor::Green,
		IMGTraversalDebug::ELifetime::Snapshot, EStage::Validate);
	IMGTraversalDebug::MessageAt(
		HighestTop + Up * 12.f, TEXT("Highest depth support / sampled mean normal"), EStage::Validate);
#endif
	// Keep the slope in the (SurfaceForward, Up) plane; a laterally offset sample must not yaw the clearance probe.
	FVector TopSlope = HighestTop - FrontPoint;
	TopSlope = SurfaceForward * FVector::DotProduct(TopSlope, SurfaceForward) + Up * TopSlope.Z;
	if (TopSlope.IsNearlyZero())
	{
		TopSlope = FVector::VectorPlaneProject(SurfaceForward, Out.GroundNormal);
	}
	if (TopSlope.Z > 0.f && !TopSlope.IsNearlyZero())
	{
		const FVector NormalizedSlope = TopSlope.GetSafeNormal();
		const float SlopeAngle = FMath::RadiansToDegrees(
		    FMath::Acos(FMath::Clamp(FVector::DotProduct(NormalizedSlope, SurfaceForward), -1.f, 1.f)));
		if (SlopeAngle < Settings.MaxClearanceSlopeAngle)
		{
			ClearanceDirection = NormalizedSlope;
			Out.GroundSlopeAngle = SlopeAngle;
		}
	}
	const float MaxClearance = FMath::Max(Settings.MaxHorizontalClearance, HorizontalClearanceRadius * 2.f);
	float HorizontalClearance = MaxClearance;
	for (int32 ClearanceIndex = 0; ClearanceIndex < 2; ++ClearanceIndex)
	{
		FVector ClearanceStart = FrontPoint +
		    Up * (HorizontalClearanceVerticalOffset + HorizontalClearanceRadius * (1.f + ClearanceIndex * 2.f));
		if (ClearanceIndex == 0)
		{
			ClearanceStart -= ClearanceDirection * HorizontalClearanceBackOffset;
		}
		// HorizontalClearance is XY distance from the ledge, including the lower probe's back offset.
		const float ClearanceLength = (MaxClearance + FVector::Dist2D(ClearanceStart, FrontPoint)) /
		    ClearanceDirection.Size2D();
		const FVector ClearanceEnd = ClearanceStart + ClearanceDirection * ClearanceLength;
		FHitResult ClearanceHit;
		FCollisionQueryParams ClearanceParams(SCENE_QUERY_STAT(IMGTraversalHorizontalClearance), false, Character);
		const bool bClearanceHit =
			IMG_TRAVERSAL_QUERY(World->SweepSingleByChannel(ClearanceHit, ClearanceStart, ClearanceEnd, FQuat::Identity,
				Settings.TraceChannel, FCollisionShape::MakeSphere(HorizontalClearanceRadius), ClearanceParams));
		const bool bClearanceBlocked = bClearanceHit && ClearanceHit.bBlockingHit;
		if (bClearanceBlocked)
		{
			const float HitClearance = ClearanceHit.bStartPenetrating
			    ? 0.f
			    : FVector::Dist2D(ClearanceStart, ClearanceHit.ImpactPoint) - FVector::Dist2D(ClearanceStart, FrontPoint);
			HorizontalClearance = FMath::Min(HorizontalClearance, FMath::Clamp(HitClearance, 0.f, MaxClearance));
		}
#if IMG_TRAVERSAL_DEBUG_ENABLED
		if (IMGTraversalDebug::IsEnabled())
		{
			IMGTraversalDebug::SweepSphere(World, ClearanceStart, ClearanceEnd, HorizontalClearanceRadius,
				bClearanceBlocked ? &ClearanceHit : nullptr,
				FString::Printf(TEXT("Horizontal clearance %d | slope %.1f"), ClearanceIndex, Out.GroundSlopeAngle),
				FColor::Magenta, EStage::Validate);
		}
#endif
	}
	Out.HorizontalClearance = HorizontalClearance;
#if IMG_TRAVERSAL_DEBUG_ENABLED
	if (IMGTraversalDebug::IsEnabled())
	{
		IMGTraversalDebug::MessageAt(FrontPoint + Up * (HalfHeight + 20.f),
			FString::Printf(TEXT("Horizontal clearance %.0fcm"), HorizontalClearance), EStage::Validate);
	}
#endif
	if (HorizontalClearance <= Settings.MinHorizontalClearance)
	{
		Failure = EIMGTraversalFailure::BlockedPath;
#if IMG_TRAVERSAL_DEBUG_ENABLED
		if (IMGTraversalDebug::IsEnabled())
		{
			IMGTraversalDebug::MessageAt(FrontPoint + Up * (HalfHeight + 38.f),
				FString::Printf(TEXT("BlockedPath: clearance <= %.0fcm"), Settings.MinHorizontalClearance),
				EStage::Validate);
		}
#endif
		return false;
	}

	// Rear drops constrain automatic crossing of shallow tops, not climbing onto deeper platforms.
	if (Query.Source == EIMGTraversalRequestSource::Automatic &&
	    Out.ObstacleDepth <= AutomaticMaxVaultDepth && HorizontalClearance > AutomaticMaxVaultDepth &&
	    ((bMissingDepth && MissingDepthIndex + 1 <= MinimumSamples) ||
	        GroundLocation.Z - (FrontPoint.Z - MaximumDrop) > Settings.AutomaticMaxGroundDrop))
	{
		Failure = EIMGTraversalFailure::UnsafeTop;
#if IMG_TRAVERSAL_DEBUG_ENABLED
		if (IMGTraversalDebug::IsEnabled())
		{
			IMGTraversalDebug::MessageAt(FirstInvalidPoint + Up * 12.f,
				FString::Printf(TEXT("Automatic depth rejected: depth %.1f clearance %.1f | "
									 "missing %d/%d | ground drop %.1f max %.1f"),
					Out.ObstacleDepth, HorizontalClearance, MissingDepthIndex + 1, MinimumSamples,
					GroundLocation.Z - FrontPoint.Z + MaximumDrop, Settings.AutomaticMaxGroundDrop),
				EStage::Validate);
		}
#endif
		return false;
	}

	if (Out.bHasBackLedge && bHasDropHit)
	{
		Out.BackLedgeHeight = LastTopPoint.Z - FirstDropHit.ImpactPoint.Z;
		if (Out.DropHeight >= 0.f && Out.DropHeight <= Settings.MaxDrop && Movement->IsWalkable(FirstDropHit) &&
		    FIMGTraversalDetector::CanUseFloor(FirstDropHit.GetComponent(), Settings))
		{
			// The selected animation resolves the final landing; this is only sampled rear support.
			Out.bHasBackFloor = true;
			Out.BackFloorComponent = FirstDropHit.GetComponent();
			Out.BackFloor = FTransform(Facing, FirstDropHit.ImpactPoint);
		}
#if IMG_TRAVERSAL_DEBUG_ENABLED
		if (IMGTraversalDebug::IsEnabled())
		{
			IMGTraversalDebug::Intersection(World, FirstDropHit, Out.bHasBackFloor,
				FString::Printf(TEXT("Sampled floor: drop %.1f max %.1f walkable %d"), Out.DropHeight, Settings.MaxDrop,
					Movement->IsWalkable(FirstDropHit)),
				EStage::Validate);
		}
#endif
	}

	// Crossing actions differ by confirmed rear support; montage coverage remains the chooser's job.
	Out.bCanMantle = Out.bHasFrontLedge;
	const bool bCanCross = Out.bHasFrontLedge && Out.bHasBackLedge;
	Out.bCanVault = bCanCross && !Out.bHasBackFloor;
	Out.bCanHurdle = bCanCross && Out.bHasBackFloor;
	const bool bRunning = FVector::DotProduct(Movement->Velocity, Forward) >= Settings.RunningSpeedThreshold;
	const bool bRecommendCross = bCanCross && MatchesCrossingRecommendation(Out, bRunning);
	Out.RecommendedAction = bRecommendCross && Out.bCanHurdle && Height <= Settings.MaxHurdleHeight
	    ? EIMGTraversalAction::Hurdle
	    : bRecommendCross && Out.bCanVault && Height <= Settings.MaxVaultHeight ? EIMGTraversalAction::Vault
	                                                                          : EIMGTraversalAction::Mantle;
	if (Query.Source == EIMGTraversalRequestSource::Automatic && Settings.bRejectAutomaticHighOpenApproach &&
	    Out.bHasHighOpenApproach)
	{
		Failure = EIMGTraversalFailure::InvalidSurface;
#if IMG_TRAVERSAL_DEBUG_ENABLED
		if (IMGTraversalDebug::IsEnabled())
		{
			IMGTraversalDebug::MessageAt(FrontPoint + Up * 12.f,
				FString::Printf(TEXT("Automatic high-open rejected: height %.1f clearance %.1f"), Height,
					Out.MidHeightApproachClearance),
				EStage::Validate);
		}
#endif
		return false;
	}
	Out.LocalFrontLedge = Out.FrontLedge.GetRelativeTransform(TopComponent->GetComponentTransform());
	if (const UPrimitiveComponent* BackLedgeComponent = Out.BackLedgeComponent.Get())
	{
		Out.LocalBackLedge = Out.BackLedge.GetRelativeTransform(BackLedgeComponent->GetComponentTransform());
	}
	if (const UPrimitiveComponent* BackFloorComponent = Out.BackFloorComponent.Get())
	{
		Out.LocalBackFloor = Out.BackFloor.GetRelativeTransform(BackFloorComponent->GetComponentTransform());
	}
	return true;
}

bool MakeCandidate(const FIMGTraversalQuery& Query, const FHitResult& Face, const FVector& Forward,
    float FrontEdgeVerticalSpan, float FrontEdgePlanarDrift, float MidHeightApproachClearance,
    TConstArrayView<FHitResult> ApproachHits, FIMGTraversalCandidate& Out, EIMGTraversalFailure& Failure)
{
	FIMGTraversalCandidate Handhold;
	FHitResult SideTop[2];
	bool bPreferRequestDirection = false;
	if (!SampleHandhold(Query, Face, Forward, FrontEdgeVerticalSpan, FrontEdgePlanarDrift, Handhold,
	        SideTop, Failure, bPreferRequestDirection))
	{
		return false;
	}
	Handhold.MidHeightApproachClearance = MidHeightApproachClearance;
#if IMG_TRAVERSAL_DEBUG_ENABLED
	IMGTraversalDebug::Event(nullptr, TEXT("DirectionBegin"), FString(), false, IMGTraversalDebug::EStage::Compute);
#endif
	if (ValidateCandidateDirection(Query, Handhold, SideTop, Forward, ApproachHits, bPreferRequestDirection, Out, Failure))
	{
		return true;
	}
	if (!bPreferRequestDirection)
	{
		return false;
	}
	// Identical headings can still have different contact points after the adjacent-hit adjustment.
#if IMG_TRAVERSAL_DEBUG_ENABLED
	DrawFailure(*Query.Character.Get(), Failure, Face.ImpactPoint);
	IMGTraversalDebug::Event(nullptr, TEXT("DirectionRejected"), FString(), false, IMGTraversalDebug::EStage::Compute);
	IMGTraversalDebug::MessageAt(
		Face.ImpactPoint + FVector::UpVector * 12.f, TEXT("Retry: request heading -> face heading"), EStage::Compute);
#endif
	return ValidateCandidateDirection(Query, Handhold, SideTop, Forward, ApproachHits, false, Out, Failure);
}
} // namespace

bool FIMGTraversalDetector::CanUseSurface(const UPrimitiveComponent* Component,
    const FIMGTraversalDetectorSettings& Settings, EIMGTraversalRequestSource Source)
{
	return IsSurfaceAllowed(Component, Settings, Source) && IsComponentUsable(Component, Settings, Settings.TraceChannel);
}

bool FIMGTraversalDetector::CanUseFloor(
    const UPrimitiveComponent* Component, const FIMGTraversalDetectorSettings& Settings)
{
	return IsComponentUsable(Component, Settings, Settings.FloorTraceChannel);
}

bool FIMGTraversalDetector::Detect(
    const FIMGTraversalQuery& Query, FIMGTraversalCandidate& OutCandidate, EIMGTraversalFailure& OutFailure)
{
	OutCandidate = FIMGTraversalCandidate();
	OutFailure = EIMGTraversalFailure::None;
#if IMG_TRAVERSAL_DEBUG_ENABLED
	IMGTraversalDebug::FScope DebugScope(Query, OutCandidate, OutFailure);
	if (IMGTraversalDebug::IsEnabled())
	{
		IMGTraversalDebug::Event(nullptr, TEXT("DetectionBegin"),
			FString::Printf(TEXT("Source=%s Direction=%s TraceChannel=%d FloorTraceChannel=%d Height=%.1f..%.1f SearchDistance=%.1f"),
				*UEnum::GetValueAsString(Query.Source), *Query.Direction.ToCompactString(),
				static_cast<int32>(Query.Settings.TraceChannel), static_cast<int32>(Query.Settings.FloorTraceChannel),
				Query.Settings.MinHeight, Query.Settings.MaxHeight,
				Query.Settings.SearchDistance),
			false, EStage::Search);
	}
#endif
	AIMGCharacter* Character = Query.Character.Get();
	const FIMGTraversalDetectorSettings& Settings = Query.Settings;
	if (!IsValid(Character) || !Character->GetWorld() || !Character->GetCapsuleComponent())
	{
		OutFailure = EIMGTraversalFailure::InvalidCharacter;
		return false;
	}
	const UIMGCharacterMovementComponent* Movement = Character->GetIMGMovementComponent();
	if (!Movement || Character->GetStance() != EIMGStance::Stand ||
	    !(Movement->IsMovingOnGround() || Movement->IsFalling()))
	{
		OutFailure = EIMGTraversalFailure::InvalidMovement;
#if IMG_TRAVERSAL_DEBUG_ENABLED
		DrawFailure(*Character, OutFailure, Character->GetActorLocation() + FVector::UpVector * 50.f);
#endif
		return false;
	}
	const FVector Forward = FVector(Query.Direction.X, Query.Direction.Y, 0.f).GetSafeNormal();
	if (Forward.IsNearlyZero() || Query.Direction.ContainsNaN() || Movement->Velocity.ContainsNaN() ||
	    !AreSettingsValid(Settings) ||
	    static_cast<uint8>(Query.Source) > static_cast<uint8>(EIMGTraversalRequestSource::AI))
	{
		OutFailure = EIMGTraversalFailure::InvalidMovement;
#if IMG_TRAVERSAL_DEBUG_ENABLED
		DrawFailure(*Character, OutFailure, Character->GetActorLocation() + FVector::UpVector * 50.f);
#endif
		return false;
	}

	const float SearchProbeRadius = Settings.SearchProbeRadius;
	const float SearchProbeSeparation = SearchProbeRadius * 2.f;
	const float SearchStartHeightOffset = Settings.SearchStartHeightOffset;
	const float EdgePlanarTolerance = Settings.EdgePlanarTolerance;
	const float EdgeHeadingToleranceDot = FMath::Cos(FMath::DegreesToRadians(Settings.EdgeHeadingToleranceDegrees));
	const float EdgeVerticalContinuity = SearchProbeSeparation * 2.f;
	const UCapsuleComponent* Capsule = Character->GetCapsuleComponent();
	const float HalfHeight = Capsule->GetScaledCapsuleHalfHeight();
	const FVector Origin = Character->GetActorLocation();
	const float SearchSpeed = Movement->Velocity.Size2D();
	const float SearchScale = Settings.bScaleSearchDistanceBySpeed
	    ? FMath::Lerp(Settings.MinSearchDistanceScale, 1.f,
	          FMath::Clamp(SearchSpeed / Settings.SpeedForMaxSearchDistance, 0.f, 1.f))
	    : 1.f;
	const float ExtraSearchDistance =
	    FMath::IsFinite(Query.ExtraSearchDistance) ? FMath::Max(0.f, Query.ExtraSearchDistance) : 0.f;
	const float SearchDistance = Settings.SearchDistance * SearchScale + ExtraSearchDistance;
#if IMG_TRAVERSAL_DEBUG_ENABLED

	if (IMGTraversalDebug::IsEnabled())
	{
		IMGTraversalDebug::MessageAt(Origin + FVector::UpVector * (HalfHeight + 35.f),
			FString::Printf(TEXT("Search %.0f/%.0f | Scale %.2f | Anim %.0f | H %.0f..%.0f (%s) | Speed %.0f | %s"),
				SearchDistance, Settings.SearchDistance, SearchScale, Settings.MaxAnimationReachDistance,
				Settings.MinHeight, Settings.MaxHeight,
				Settings.bUseGroundPositionForHeight ? TEXT("GroundPos") : TEXT("Foot"), SearchSpeed,
				Movement->IsFalling() ? TEXT("Air") : TEXT("Ground")),
			EStage::Search);
	}
#endif
	struct FDetectedEdgeCluster
	{
		FHitResult TopHit;
		FVector MidPoint = FVector::ZeroVector;
		FVector NormalSum = FVector::ZeroVector;
		FVector AverageNormal2D = FVector::ZeroVector;
		FVector2D HeightRange = FVector2D::ZeroVector;
		FVector LowestPoint = FVector::ZeroVector;
		FVector HighestPoint = FVector::ZeroVector;
		float Score = 0.f;
		int32 HitCount = 0;
	};
	FCollisionQueryParams Params(SCENE_QUERY_STAT(IMGTraversalCandidates), false, Character);
	TArray<FDetectedEdgeCluster, TInlineAllocator<12>> Edges;
	const float FootZ = Origin.Z - HalfHeight;
	const float SearchBaseZ = Origin.Z + SearchStartHeightOffset;
	const float HighestProbeZ = FootZ + Settings.MaxHeight + 25.f;
	const int32 ProbeLayerCount = FMath::Clamp(
	    FMath::RoundToInt((HighestProbeZ - SearchBaseZ) / SearchProbeSeparation), 1, Settings.MaxSearchLayers);
	TArray<FHitResult, TInlineAllocator<16>> FirstLayerHits;
	FirstLayerHits.SetNum(ProbeLayerCount);
	TArray<float, TInlineAllocator<16>> SearchLayerDistances;
	SearchLayerDistances.SetNumUninitialized(ProbeLayerCount);
	TArray<FHitResult> SearchHits;
	TArray<bool> SecondaryHits;
	FVector ApproachNormalSum = FVector::ZeroVector;
	bool bGatherApproachNormals = true;
	TArray<FHitResult> ProbeHits;
	for (int32 LayerIndex = 0; LayerIndex < ProbeLayerCount; ++LayerIndex)
	{
		float LayerMaxDistance = Settings.SearchDistance;
		if (Query.Source == EIMGTraversalRequestSource::Automatic)
		{
			const float AutomaticDistance = LayerIndex < Settings.AutomaticLowerLayerCount
			    ? Settings.AutomaticLowerSearchDistance : Settings.AutomaticUpperSearchDistance;
			LayerMaxDistance = FMath::Min(LayerMaxDistance, AutomaticDistance);
		}
		const float LayerDistance = LayerMaxDistance * SearchScale + ExtraSearchDistance;
		// A miss proves clearance only as far as this layer was actually swept.
		SearchLayerDistances[LayerIndex] = LayerDistance;
		ProbeHits.Reset();
		const FVector Start(Origin.X, Origin.Y, SearchBaseZ + SearchProbeRadius + SearchProbeSeparation * LayerIndex);
		const FVector End = Start + Forward * LayerDistance;
		GatherSurfaceHits(
		    *Character->GetWorld(), Start, End, SearchProbeRadius, Settings.TraceChannel, Params, ProbeHits);
		for (int32 Index = 0; Index < ProbeHits.Num(); ++Index)
		{
			if (!IsSurfaceAllowed(ProbeHits[Index].GetComponent(), Query.Settings, Query.Source))
			{
				ProbeHits.SetNum(Index + 1);
				break;
			}
		}
		if (ProbeHits.Num() > MaxHitsPerSearchLayer)
		{
			ProbeHits.SetNum(MaxHitsPerSearchLayer);
		}
		if (!ProbeHits.IsEmpty())
		{
			FirstLayerHits[LayerIndex] = ProbeHits[0];
			if (bGatherApproachNormals && ProbeHits[0].bBlockingHit && !ProbeHits[0].bStartPenetrating &&
			    ProbeHits[0].ImpactNormal.Z < MaxFaceNormalZ)
			{
				ApproachNormalSum += ProbeHits[0].ImpactNormal;
			}
		}
		else
		{
			bGatherApproachNormals = false;
		}
		for (const FHitResult& Hit : ProbeHits)
		{
			if (Hit.bBlockingHit)
			{
				SearchLayerDistances[LayerIndex] =
				    FMath::Min(SearchLayerDistances[LayerIndex], FVector::Dist2D(Start, Hit.ImpactPoint));
			}
		}
#if IMG_TRAVERSAL_DEBUG_ENABLED
		if (IMGTraversalDebug::IsEnabled())
		{
			const FColor SearchColor(20, static_cast<uint8>(60 + LayerIndex * 12), static_cast<uint8>(255 - LayerIndex * 10));
			IMGTraversalDebug::SweepSphere(Character->GetWorld(), Start, End, SearchProbeRadius,
				ProbeHits.IsEmpty() ? nullptr : &ProbeHits[0],
				FString::Printf(TEXT("Search %d/%d Z%.1f Hits %d"), LayerIndex + 1, ProbeLayerCount, Start.Z - FootZ,
					ProbeHits.Num()),
				SearchColor, EStage::Search);
		}
#endif
		for (int32 HitIndex = 0; HitIndex < ProbeHits.Num(); ++HitIndex)
		{
			SearchHits.Add(ProbeHits[HitIndex]);
			SecondaryHits.Add(HitIndex > 0);
		}
	}
	const FVector ApproachNormal = ApproachNormalSum.GetSafeNormal();
	const FHitResult* GroundHit = GetSupportingGroundHit(*Movement);
	const FVector GroundLocation = GetGroundReference(*Character, GroundHit);
	const FVector GroundNormal = GroundHit ? GroundHit->ImpactNormal.GetSafeNormal() : FVector::ZeroVector;
	for (int32 HitIndex = 0; HitIndex < SearchHits.Num(); ++HitIndex)
	{
		const FHitResult& Hit = SearchHits[HitIndex];
		const bool bAllowedSurface = IsSurfaceAllowed(Hit.GetComponent(), Query.Settings, Query.Source);
		const bool bGroundSlope = IsIntersectionOnGroundSlope(Hit, GroundLocation, GroundNormal, ApproachNormal);
		const bool bUsableHit = Hit.bBlockingHit && bAllowedSurface && !Hit.bStartPenetrating &&
		    Hit.ImpactNormal.Z <= MaxFaceNormalZ && !bGroundSlope;
#if IMG_TRAVERSAL_DEBUG_ENABLED
		if (IMGTraversalDebug::IsEnabled())
		{
			IMGTraversalDebug::Intersection(Character->GetWorld(), Hit, bUsableHit,
				FString::Printf(TEXT("Hit %d %s | %s"), HitIndex,
					SecondaryHits[HitIndex] ? TEXT("secondary") : TEXT("first"),
					!Hit.bBlockingHit							? TEXT("nonblocking")
						: !bAllowedSurface						? TEXT("surface policy")
						: Hit.bStartPenetrating					? TEXT("penetration")
						: Hit.ImpactNormal.Z > MaxFaceNormalZ	? TEXT("horizontal face")
						: bGroundSlope							? TEXT("ground slope")
																: TEXT("edge input")));
		}
#endif
		if (!bUsableHit)
		{
			continue;
		}
		const FVector HitNormal2D = Hit.ImpactNormal.GetSafeNormal2D();
		int32 EdgeIndex = INDEX_NONE;
		for (int32 ExistingIndex = 0; ExistingIndex < Edges.Num(); ++ExistingIndex)
		{
			const FDetectedEdgeCluster& Cluster = Edges[ExistingIndex];
			if (FVector::DistSquared2D(Cluster.MidPoint, Hit.ImpactPoint) <= FMath::Square(EdgePlanarTolerance) &&
			    FVector::DotProduct(Cluster.AverageNormal2D, HitNormal2D) >= EdgeHeadingToleranceDot &&
			    Hit.ImpactPoint.Z >= Cluster.HeightRange.X - EdgeVerticalContinuity &&
			    Hit.ImpactPoint.Z <= Cluster.HeightRange.Y + EdgeVerticalContinuity)
			{
				EdgeIndex = ExistingIndex;
				break;
			}
		}
		const float HitScore = GetCandidateScore(Origin, Forward, Hit, Settings, SecondaryHits[HitIndex]);
		if (EdgeIndex == INDEX_NONE)
		{
			FDetectedEdgeCluster& Cluster = Edges.AddDefaulted_GetRef();
			Cluster.TopHit = Hit;
			Cluster.MidPoint = Hit.ImpactPoint;
			Cluster.NormalSum = Hit.ImpactNormal;
			Cluster.AverageNormal2D = HitNormal2D;
			Cluster.HeightRange = FVector2D(Hit.ImpactPoint.Z, Hit.ImpactPoint.Z);
			Cluster.LowestPoint = Hit.ImpactPoint;
			Cluster.HighestPoint = Hit.ImpactPoint;
			Cluster.Score = HitScore;
			Cluster.HitCount = 1;
		}
		else
		{
			FDetectedEdgeCluster& Cluster = Edges[EdgeIndex];
			// True running centroid; a halving average would weight later (higher) layers more.
			const int32 Count = ++Cluster.HitCount;
			Cluster.MidPoint += (Hit.ImpactPoint - Cluster.MidPoint) / static_cast<double>(Count);
			Cluster.NormalSum += Hit.ImpactNormal;
			Cluster.AverageNormal2D = Cluster.NormalSum.GetSafeNormal2D();
			if (Hit.ImpactPoint.Z < Cluster.HeightRange.X)
			{
				Cluster.LowestPoint = Hit.ImpactPoint;
				Cluster.HeightRange.X = Hit.ImpactPoint.Z;
			}
			if (Hit.ImpactPoint.Z > Cluster.HeightRange.Y)
			{
				Cluster.HighestPoint = Hit.ImpactPoint;
				Cluster.HeightRange.Y = Hit.ImpactPoint.Z;
			}
			Cluster.Score = FMath::Min(Cluster.Score, HitScore);
			if (Hit.ImpactPoint.Z > Cluster.TopHit.ImpactPoint.Z)
			{
				Cluster.TopHit = Hit;
			}
		}
	}
	TArray<int32, TInlineAllocator<12>> EdgeOrder;
	EdgeOrder.Reserve(Edges.Num());
	for (int32 EdgeIndex = 0; EdgeIndex < Edges.Num(); ++EdgeIndex)
	{
		FDetectedEdgeCluster& Cluster = Edges[EdgeIndex];
		const FVector AverageNormal = Cluster.NormalSum.GetSafeNormal();
		if (!AverageNormal.IsNearlyZero())
		{
			Cluster.TopHit.ImpactNormal = AverageNormal;
		}
		EdgeOrder.Add(EdgeIndex);
#if IMG_TRAVERSAL_DEBUG_ENABLED
		IMGTraversalDebug::Line(Character->GetWorld(), Cluster.LowestPoint, Cluster.HighestPoint, FColor::Purple, 1.5f,
			IMGTraversalDebug::ELifetime::Snapshot, EStage::Search);
		IMGTraversalDebug::Arrow(Character->GetWorld(), Cluster.HighestPoint,
			Cluster.HighestPoint + Cluster.TopHit.ImpactNormal * 30.f, FColor::Purple,
			IMGTraversalDebug::ELifetime::Snapshot, EStage::Search);
		if (IMGTraversalDebug::IsEnabled())
		{
			IMGTraversalDebug::MessageAt(Cluster.HighestPoint + FVector::UpVector * 8.f,
				FString::Printf(TEXT("Edge %d Score %.3f Span %.1f Drift %.1f"), EdgeIndex, Cluster.Score,
					Cluster.HeightRange.Y - Cluster.HeightRange.X,
					FVector::Dist2D(Cluster.LowestPoint, Cluster.HighestPoint)),
				EStage::Search);
		}
#endif
	}
	if (EdgeOrder.Num() > 1)
	{
		const bool bUseLedgeHint = Query.bHasHintFrontLedge && !Query.HintFrontLedge.ContainsNaN() &&
		    FMath::IsFinite(Query.HintMatchRadius) && Query.HintMatchRadius > 0.f;
		const double HintRadiusSq = bUseLedgeHint ? FMath::Square(static_cast<double>(Query.HintMatchRadius)) : 0.0;
		EdgeOrder.Sort([&Edges, bUseLedgeHint, HintRadiusSq, HintLoc = Query.HintFrontLedge](int32 A, int32 B)
		{
			if (bUseLedgeHint)
			{
				const double DistSqA = FVector::DistSquared(Edges[A].HighestPoint, HintLoc);
				const double DistSqB = FVector::DistSquared(Edges[B].HighestPoint, HintLoc);
				const bool bMatchA = DistSqA <= HintRadiusSq;
				const bool bMatchB = DistSqB <= HintRadiusSq;
				if (bMatchA != bMatchB)
				{
					return bMatchA;
				}
				if (bMatchA)
				{
					return DistSqA < DistSqB;
				}
			}
			return Edges[A].Score < Edges[B].Score;
		});
	}
	float MidHeightApproachClearance = SearchDistance;
	for (int32 LayerIndex = 1; LayerIndex < FMath::Min(ProbeLayerCount, 4); ++LayerIndex)
	{
		MidHeightApproachClearance = FMath::Min(MidHeightApproachClearance, SearchLayerDistances[LayerIndex]);
	}
	OutFailure = EIMGTraversalFailure::NoSurface;
	int32 Tested = 0;
	for (const int32 EdgeIndex : EdgeOrder)
	{
		if (++Tested > MaxCandidateHits)
		{
			break;
		}
		const FDetectedEdgeCluster& Cluster = Edges[EdgeIndex];
		const FHitResult& Hit = Cluster.TopHit;
		const float EdgeVerticalSpan = Cluster.HeightRange.Y - Cluster.HeightRange.X;
		FIMGTraversalCandidate Candidate;
		EIMGTraversalFailure Failure = EIMGTraversalFailure::InvalidSurface;
#if IMG_TRAVERSAL_DEBUG_ENABLED
		IMGTraversalDebug::Event(nullptr, TEXT("CandidateBegin"), FString(), false, IMGTraversalDebug::EStage::Compute);
		if (IMGTraversalDebug::IsEnabled())
		{
			IMGTraversalDebug::MessageAt(Hit.ImpactPoint + FVector::UpVector * 20.f,
				FString::Printf(TEXT("C%d/%d Score %.2f D%.0f Face %.2f Span %.0f Mid %.0f"), Tested,
					FMath::Min(EdgeOrder.Num(), MaxCandidateHits), Cluster.Score,
					FVector::Dist2D(Origin, Hit.ImpactPoint),
					-FVector::DotProduct(Hit.ImpactNormal.GetSafeNormal2D(), Forward), EdgeVerticalSpan,
					MidHeightApproachClearance),
				EStage::Compute);
		}
#endif
		const float EdgePlanarDrift = FVector::Dist2D(Cluster.LowestPoint, Cluster.HighestPoint);
		const bool bValid = MakeCandidate(Query, Hit, Forward, EdgeVerticalSpan, EdgePlanarDrift, MidHeightApproachClearance,
		    FirstLayerHits, Candidate, Failure);
		if (bValid)
		{
			const float CandidateDistance = FVector::Dist2D(Origin, Candidate.FrontLedge.GetLocation());
			if (CandidateDistance > Settings.MaxAnimationReachDistance + ExtraSearchDistance)
			{
				OutFailure = EIMGTraversalFailure::OutOfReach;
#if IMG_TRAVERSAL_DEBUG_ENABLED
				if (IMGTraversalDebug::IsEnabled())
				{
					IMGTraversalDebug::MessageAt(Candidate.FrontLedge.GetLocation() + FVector::UpVector * 45.f,
						FString::Printf(TEXT("OutOfReach: %.0f > Anim %.0f"), CandidateDistance,
							Settings.MaxAnimationReachDistance),
						EStage::Validate);
				}
				IMGTraversalDebug::Event(
					nullptr, TEXT("CandidateRejected"), FString(), false, IMGTraversalDebug::EStage::Compute);
#endif
				continue;
			}
			OutCandidate = Candidate;
			OutFailure = EIMGTraversalFailure::None;
#if IMG_TRAVERSAL_DEBUG_ENABLED

			IMGTraversalDebug::CandidateOutput(Character->GetWorld(), Candidate, TEXT("Detector -> CHT geometry (pre-selection)"));

#endif
			return true;
		}
		// The best-scored edge explains the rejection; lower-ranked candidates must not mask it.
		if (Tested == 1 || OutFailure == EIMGTraversalFailure::NoSurface)
		{
			OutFailure = Failure;
		}
#if IMG_TRAVERSAL_DEBUG_ENABLED
		DrawFailure(*Character, Failure, Hit.ImpactPoint);
		IMGTraversalDebug::Event(
			nullptr, TEXT("CandidateRejected"), FString(), false, IMGTraversalDebug::EStage::Compute);
#endif
	}
#if IMG_TRAVERSAL_DEBUG_ENABLED

	DrawFailure(*Character, OutFailure, Origin + Forward * SearchDistance + FVector::UpVector * 30.f);
#endif
	return false;
}
