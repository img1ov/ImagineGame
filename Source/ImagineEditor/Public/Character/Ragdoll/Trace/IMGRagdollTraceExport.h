#pragma once

#include "CoreMinimal.h"
#include "Character/Ragdoll/IMGRagdollDebugTypes.h"

namespace IMGRagdollRewind
{
bool FrameToJson(const FRagdollDebugFrame& Frame, FString& OutText);
bool RecordToJson(const UStruct* Type, const void* Record, FString& OutText);
bool ExportVisibleRange(uint64 ActorId, FString& OutPath, FString& OutError);
} // namespace IMGRagdollRewind
