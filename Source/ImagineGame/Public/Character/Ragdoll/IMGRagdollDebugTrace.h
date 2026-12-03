#pragma once

#include "CoreMinimal.h"

struct FRagdollDebugFrame;

namespace IMGRagdollDebugTrace
{
void Startup();
void Shutdown();
bool IsRecording();
uint64 GetRecordingSerial();
void Output(const UObject* Actor, FRagdollDebugFrame& Frame);
} // namespace IMGRagdollDebugTrace
