#include "Character/Ragdoll/IMGRagdollRewindData.h"

namespace IMGRagdollRewind
{
// Lane 0: GA / Recovery
// Lane 1: Body / Physics
// Lane 2: Movement / Placement
// Lane 3: Network / Replay
int32 GetEventLane(const FRagdollDebugEvent& Event)
{
	switch (Event.Stage)
	{
	case ERagdollDebugStage::Ability:
	case ERagdollDebugStage::Recovery:
		return 0;
	case ERagdollDebugStage::Body:
	case ERagdollDebugStage::Grounding:
		return 1;
	case ERagdollDebugStage::Movement:
	case ERagdollDebugStage::Placement:
		return 2;
	case ERagdollDebugStage::Network:
	case ERagdollDebugStage::Replay:
		return 3;
	default:
		break;
	}

	switch (Event.Phase)
	{
	case ERagdollDebugPhase::Entry:
	case ERagdollDebugPhase::Settling:
	case ERagdollDebugPhase::Selection:
	case ERagdollDebugPhase::Prediction:
	case ERagdollDebugPhase::Recovery:
		return 0;
	case ERagdollDebugPhase::Placement:
	case ERagdollDebugPhase::Transition:
		return 2;
	case ERagdollDebugPhase::Replication:
	case ERagdollDebugPhase::Replay:
		return 3;
	default:
		return 0;
	}
}

bool IsTimelineEvent(const FRagdollDebugEvent& Event)
{
	if (Event.bWarning)
	{
		return true;
	}
	return Event.Name != TEXT("Detail");
}

bool IsInspectorEvent(const FRagdollDebugEvent& Event)
{
	(void)Event;
	return true;
}
} // namespace IMGRagdollRewind
