#pragma once

#include "Character/Ragdoll/IMGRagdollDebugTypes.h"
#include "CoreMinimal.h"
#include "IRewindDebuggerTrackCreator.h"
#include "RewindDebuggerTrack.h"
#include "SEventTimelineView.h"

namespace IMGRagdollRewind
{
class SDetails;

class FTrack final : public RewindDebugger::FRewindDebuggerTrack
{
public:
	FTrack(uint64 InActorId, int32 InLane = -1);
	TSharedPtr<const FRagdollDebugFrame> Current;
	void Refresh();
	void Reset();

private:
	virtual FName GetNameInternal() const override;
	virtual FText GetDisplayNameInternal() const override;
	virtual uint64 GetObjectIdInternal() const override { return ActorId; }
	virtual bool UpdateInternal() override;
	virtual TSharedPtr<SWidget> GetTimelineViewInternal() override;
	virtual TSharedPtr<SWidget> GetDetailsViewInternal() override;
	virtual TConstArrayView<TSharedPtr<FRewindDebuggerTrack>> GetChildrenInternal(
		TArray<TSharedPtr<FRewindDebuggerTrack>>&) const override
	{
		return Children;
	}

	TWeakPtr<const TraceServices::IAnalysisSession> Analysis;
	uint64 ActorId;
	int32 Lane;
	TArray<TSharedPtr<FRewindDebuggerTrack>> Children;
	TSharedPtr<SEventTimelineView::FTimelineEventData> Timeline;
	TSharedPtr<SDetails> Details;
	uint64 Revision = MAX_uint64;
	double ViewStart = -1.0;
	double ViewEnd = -1.0;
};

class FTrackCreator final : public RewindDebugger::IRewindDebuggerTrackCreator
{
	virtual FName GetNameInternal() const override { return TEXT("Ragdoll"); }
	virtual FName GetTargetTypeNameInternal() const override { return TEXT("Object"); }
	virtual void GetTrackTypesInternal(TArray<RewindDebugger::FRewindDebuggerTrackType>& Types) const override;
	virtual bool HasDebugInfoInternal(const RewindDebugger::FObjectId& Id) const override;
	virtual TSharedPtr<RewindDebugger::FRewindDebuggerTrack> CreateTrackInternal(
		const RewindDebugger::FObjectId& Id) const override;
};

void Startup();
void Shutdown();
} // namespace IMGRagdollRewind
