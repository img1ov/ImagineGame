#include "Character/Ragdoll/IMGRagdollDebugTrace.h"
#include "Character/Ragdoll/IMGRagdollDebug.h"
#include "ObjectTraceDefines.h"

#if IMG_RAGDOLL_DEBUG_ENABLED && OBJECT_TRACE_ENABLED
#include "Features/IModularFeatures.h"
#include "ObjectTrace.h"
#include "RewindDebuggerRuntimeInterface/IRewindDebuggerRuntimeExtension.h"
#include "Serialization/MemoryWriter.h"
#include "Trace/Trace.inl"

UE_TRACE_CHANNEL_DEFINE(IMGRagdollChannel, "Structured Ragdoll debugging data.");
UE_TRACE_EVENT_BEGIN(IMGRagdoll, FrameV1)
UE_TRACE_EVENT_FIELD(uint8[], Data)
UE_TRACE_EVENT_END()

namespace
{
TAtomic<uint64> RecordingSerial(0);

class FRagdollRecordingExtension final : public IRewindDebuggerRuntimeExtension
{
	virtual void RecordingStarted() override
	{
		++RecordingSerial;
		UE::Trace::ToggleChannel(TEXT("IMGRagdoll"), true);
	}

	virtual void RecordingStopped() override
	{
		IMGRagdollDebug::FlushRecording();
		UE::Trace::ToggleChannel(TEXT("IMGRagdoll"), false);
	}
};

FRagdollRecordingExtension RecordingExtension;
} // namespace
#endif

void IMGRagdollDebugTrace::Startup()
{
#if IMG_RAGDOLL_DEBUG_ENABLED && OBJECT_TRACE_ENABLED
	IModularFeatures::Get().RegisterModularFeature(
		IRewindDebuggerRuntimeExtension::ModularFeatureName, &RecordingExtension);
#endif
}

void IMGRagdollDebugTrace::Shutdown()
{
#if IMG_RAGDOLL_DEBUG_ENABLED && OBJECT_TRACE_ENABLED
	IModularFeatures::Get().UnregisterModularFeature(
		IRewindDebuggerRuntimeExtension::ModularFeatureName, &RecordingExtension);
	UE::Trace::ToggleChannel(TEXT("IMGRagdoll"), false);
#endif
}

bool IMGRagdollDebugTrace::IsRecording()
{
#if IMG_RAGDOLL_DEBUG_ENABLED && OBJECT_TRACE_ENABLED
	return UE_TRACE_CHANNELEXPR_IS_ENABLED(IMGRagdollChannel);
#else
	return false;
#endif
}

uint64 IMGRagdollDebugTrace::GetRecordingSerial()
{
#if IMG_RAGDOLL_DEBUG_ENABLED && OBJECT_TRACE_ENABLED
	return RecordingSerial.Load();
#else
	return 0;
#endif
}

void IMGRagdollDebugTrace::Output(const UObject* Actor, FRagdollDebugFrame& Frame)
{
#if IMG_RAGDOLL_DEBUG_ENABLED && OBJECT_TRACE_ENABLED
	if (!IsRecording())
	{
		return;
	}
	TRACE_OBJECT(Actor);
	Frame.ActorId = FObjectTrace::GetObjectId(Actor);
	const double RecordedTime = FObjectTrace::GetObjectWorldElapsedTime(Actor);
	const double Offset = RecordedTime - Frame.Time;
	for (FRagdollDebugEvent& Event : Frame.Events)
	{
		Event.Time += Offset;
	}
	Frame.Time = RecordedTime;
	Frame.Cycle = FPlatformTime::Cycles64();

	TArray<uint8> Bytes;
	FMemoryWriter Writer(Bytes);
	Writer << Frame;
	UE_TRACE_LOG(IMGRagdoll, FrameV1, IMGRagdollChannel) << FrameV1.Data(Bytes.GetData(), Bytes.Num());
#else
	(void)Actor;
	(void)Frame;
#endif
}
