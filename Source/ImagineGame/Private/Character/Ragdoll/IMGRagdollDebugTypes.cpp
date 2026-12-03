#include "Character/Ragdoll/IMGRagdollDebugTypes.h"

FArchive& operator<<(FArchive& Ar, FRagdollDebugShape& Value)
{
	uint8 Primitive = static_cast<uint8>(Value.Primitive);
	Ar << Primitive;
	if (Ar.IsLoading())
	{
		Value.Primitive = static_cast<ERagdollDebugPrimitive>(Primitive);
	}
	uint8 Stage = static_cast<uint8>(Value.Stage);
	Ar << Stage;
	if (Ar.IsLoading())
	{
		Value.Stage = static_cast<ERagdollDebugStage>(Stage);
	}
	Ar << Value.Start;
	Ar << Value.End;
	Ar << Value.Rotation;
	Ar << Value.Color;
	Ar << Value.Size;
	Ar << Value.Radius;
	Ar << Value.Thickness;
	Ar << Value.Session;
	Ar << Value.Attempt;
	Ar << Value.Purpose;
	return Ar;
}

FArchive& operator<<(FArchive& Ar, FRagdollDebugEvent& Value)
{
	Ar << Value.Name;
	Ar << Value.Detail;
	uint8 Phase = static_cast<uint8>(Value.Phase);
	Ar << Phase;
	if (Ar.IsLoading())
	{
		Value.Phase = static_cast<ERagdollDebugPhase>(Phase);
	}
	uint8 Stage = static_cast<uint8>(Value.Stage);
	Ar << Stage;
	if (Ar.IsLoading())
	{
		Value.Stage = static_cast<ERagdollDebugStage>(Stage);
	}
	Ar << Value.Time;
	Ar << Value.Session;
	Ar << Value.MovementRevision;
	Ar << Value.Attempt;
	Ar << Value.ImpactRevision;
	Ar << Value.BodyReferenceSequence;
	Ar << Value.AbilitySpec;
	Ar << Value.PredictionKey;
	Ar << Value.MontageInstance;
	Ar << Value.bWarning;
	Ar << Value.bActive;
	return Ar;
}

FArchive& operator<<(FArchive& Ar, FRagdollDebugPlacement& Value)
{
	Ar << Value.Session;
	Ar << Value.Attempt;
	uint8 Phase = static_cast<uint8>(Value.Phase);
	Ar << Phase;
	if (Ar.IsLoading())
	{
		Value.Phase = static_cast<ERagdollDebugPhase>(Phase);
	}
	Ar << Value.Label;
	Ar << Value.Issue;
	Ar << Value.bAccepted;
	Ar << Value.Transform;
	Ar << Value.BodyLocalOffset;
	Ar << Value.BodyLocation;
	Ar << Value.MatchedBodyLocation;
	return Ar;
}

FArchive& IMGRagdollDebugSerialization::SerializeFrame(FArchive& Ar, FRagdollDebugFrame& Value, uint8 Version)
{
	(void)Version;
	Ar << Value.Cycle;
	Ar << Value.ActorId;
	Ar << Value.Time;
	Ar << Value.DeltaSeconds;
	Ar << Value.Frame;
	Ar << Value.Dropped;

	Ar << Value.Actor;
	Ar << Value.World;
	Ar << Value.Role;
	Ar << Value.NetMode;
	Ar << Value.Session;
	Ar << Value.MovementRevision;
	Ar << Value.ImpactRevision;
	Ar << Value.RecoveryAttempt;
	Ar << Value.RejectedAttempt;
	Ar << Value.BodyReferenceSequence;
	Ar << Value.AbilitySpec;
	Ar << Value.PredictionKey;
	Ar << Value.MontageInstance;

	Ar << Value.bActive;
	Ar << Value.GAStage;
	Ar << Value.bPredictedRecovery;
	Ar << Value.bApproved;
	Ar << Value.bSkipMontage;
	Ar << Value.bAwaitingAuthorityEnd;
	Ar << Value.StableSeconds;
	Ar << Value.RequiredStableTime;
	Ar << Value.EffectiveMaxLinearSpeed;
	Ar << Value.EffectiveMaxAngularSpeed;
	Ar << Value.RecoveryWaitReason;
	Ar << Value.Montage;
	Ar << Value.MontageAssetPath;
	Ar << Value.AbilityClassPath;
	Ar << Value.MontagePosition;
	Ar << Value.MontageLength;
	Ar << Value.MontagePhase;

	Ar << Value.bBodyActive;
	Ar << Value.BodyIssue;
	Ar << Value.bFaceUp;
	Ar << Value.PelvisLocation;
	Ar << Value.PelvisLinearVelocity;
	Ar << Value.PelvisAngularSpeed;
	Ar << Value.BoneSpeed;
	Ar << Value.bHasCenterOfMass;
	Ar << Value.CenterOfMass;
	Ar << Value.bHasCenterOfMassVelocity;
	Ar << Value.CenterOfMassVelocity;
	Ar << Value.OwnerCorrectionRemaining;
	Ar << Value.RecoveryPoseWeight;
	Ar << Value.TimeToImpact;
	Ar << Value.InjuryState;

	Ar << Value.Phase;
	Ar << Value.MovementMode;
	Ar << Value.Location;
	Ar << Value.Velocity;
	Ar << Value.MovementIssue;
	Ar << Value.EndReason;
	Ar << Value.bExternalTransition;
	Ar << Value.bHasApprovedPlacement;
	Ar << Value.ApprovedPlacement;

	Ar << Value.Events;
	Ar << Value.Placements;
	Ar << Value.Geometry;
	return Ar;
}

FArchive& operator<<(FArchive& Ar, FRagdollDebugFrame& Value)
{
	return IMGRagdollDebugSerialization::SerializeFrame(Ar, Value, 1);
}
