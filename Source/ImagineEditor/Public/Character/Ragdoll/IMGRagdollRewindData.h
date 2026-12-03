#pragma once

#include "Character/Ragdoll/IMGRagdollDebugTypes.h"

namespace IMGRagdollRewind
{
int32 GetEventLane(const FRagdollDebugEvent& Event);
bool IsTimelineEvent(const FRagdollDebugEvent& Event);
bool IsInspectorEvent(const FRagdollDebugEvent& Event);
} // namespace IMGRagdollRewind
