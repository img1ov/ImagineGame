#include "Character/Ragdoll/IMGRagdollRewindDebugger.h"
#include "Character/Ragdoll/IMGRagdollRewindData.h"
#include "Character/Ragdoll/Trace/IMGRagdollTraceProvider.h"
#include "Character/Ragdoll/Widgets/SIMGRagdollDetails.h"

#include "Engine/World.h"
#include "Features/IModularFeatures.h"
#include "IRewindDebugger.h"
#include "IRewindDebuggerExtension.h"

namespace IMGRagdollRewind
{
namespace
{
TArray<TWeakPtr<FTrack>> Tracks;
TSharedPtr<FTrackCreator> Creator;
TSharedPtr<FTraceModule> Module;

FLinearColor LaneColor(int32 Lane)
{
	const FLinearColor Colors[] = {
		FLinearColor(0.85f, 0.60f, 0.15f), // GA / Recovery
		FLinearColor(0.15f, 0.75f, 0.95f), // Body / Physics
		FLinearColor(0.25f, 0.85f, 0.35f), // Movement / Placement
		FLinearColor(0.80f, 0.35f, 0.90f)  // Network / Replay
	};
	return Colors[FMath::Clamp(Lane, 0, 3)];
}

class FExtension final : public IRewindDebuggerExtension
{
public:
	TWeakObjectPtr<UWorld> DisplayWorld;

	virtual FString GetName() override { return TEXT("Ragdoll"); }

	virtual void Update(float, IRewindDebugger* Debugger) override
	{
		IMGRagdollDebugPresentation::Clear(DisplayWorld.Get());
		DisplayWorld.Reset();
		Tracks.RemoveAll([](const TWeakPtr<FTrack>& Track) { return !Track.IsValid(); });
		if (!Debugger || Debugger->IsPIESimulating() || Debugger->IsRecording())
		{
			return;
		}
		UWorld* World = Debugger->GetWorldToVisualize();
		if (!World)
		{
			return;
		}
		IMGRagdollDebugPresentation::Clear(World);
		DisplayWorld = World;
		for (const TWeakPtr<FTrack>& WeakTrack : Tracks)
		{
			const TSharedPtr<FTrack> Track = WeakTrack.Pin();
			if (!Track || !Track->IsVisible() || !Debugger->IsObjectCurrentlyDebugged(Track->GetUObjectId()))
			{
				continue;
			}
			Track->Refresh();
			if (Track->Current)
			{
				IMGRagdollDebugPresentation::Draw(World, *Track->Current);
			}
		}
	}

	virtual void AnalysisSessionClosed(IRewindDebugger*) override
	{
		Clear(nullptr);
	}

	virtual void Clear(IRewindDebugger*) override
	{
		IMGRagdollDebugPresentation::Clear(DisplayWorld.Get());
		DisplayWorld.Reset();
		for (const TWeakPtr<FTrack>& WeakTrack : Tracks)
		{
			if (const TSharedPtr<FTrack> Track = WeakTrack.Pin())
			{
				Track->Reset();
			}
		}
	}
};

TSharedPtr<FExtension> Extension;
} // namespace

FTrack::FTrack(uint64 InActorId, int32 InLane)
	: ActorId(InActorId)
	, Lane(InLane)
{
	Timeline = MakeShared<SEventTimelineView::FTimelineEventData>();
	if (Lane < 0)
	{
		for (int32 Index = 0; Index < 4; ++Index)
		{
			Children.Add(MakeShared<FTrack>(ActorId, Index));
		}
	}
}

FText FTrack::GetDisplayNameInternal() const
{
	static const TCHAR* Names[] = {
		TEXT("GA / Recovery"),
		TEXT("Body / Physics"),
		TEXT("Movement / Placement"),
		TEXT("Network / Replay")
	};
	return FText::FromString(Lane < 0 ? TEXT("Ragdoll") : Names[Lane]);
}

FName FTrack::GetNameInternal() const
{
	static const FName Names[] = {
		TEXT("Ragdoll.GARecovery"),
		TEXT("Ragdoll.BodyPhysics"),
		TEXT("Ragdoll.MovementPlacement"),
		TEXT("Ragdoll.NetworkReplay")
	};
	return Lane < 0 ? FName(TEXT("Ragdoll")) : Names[Lane];
}

void FTrack::Reset()
{
	Current.Reset();
	Analysis.Reset();
	Revision = MAX_uint64;
	Timeline->EventPoints.Reset();
	Timeline->EventWindows.Reset();
	if (Details)
	{
		Details->SetFrame(nullptr);
	}
	for (const TSharedPtr<FRewindDebuggerTrack>& Child : Children)
	{
		StaticCastSharedPtr<FTrack>(Child)->Reset();
	}
}

TSharedPtr<SWidget> FTrack::GetTimelineViewInternal()
{
	return SNew(SEventTimelineView)
		.ViewRange_Lambda([]() { return IRewindDebugger::Instance()->GetCurrentViewRange(); })
		.EventData(Timeline);
}

TSharedPtr<SWidget> FTrack::GetDetailsViewInternal()
{
	if (!Details)
	{
		SAssignNew(Details, SDetails).Lane(Lane).ActorId(ActorId);
	}
	Details->SetFrame(Current);
	return Details;
}

void FTrack::Refresh()
{
	IRewindDebugger* Debugger = IRewindDebugger::Instance();
	const TSharedPtr<const TraceServices::IAnalysisSession> Session =
		Debugger ? Debugger->GetAnalysisSessionAsShared() : nullptr;
	if (!Session)
	{
		Reset();
		return;
	}
	if (!Analysis.IsValid() || Analysis.Pin() != Session)
	{
		Analysis = Session;
		Revision = MAX_uint64;
		Timeline->EventPoints.Reset();
		Timeline->EventWindows.Reset();
	}

	TraceServices::FAnalysisSessionReadScope Lock(*Session);
	const FProvider* Provider = Session->ReadProvider<FProvider>(FProvider::Name);
	if (!Provider)
	{
		Reset();
		return;
	}

	const double Time = Debugger->GetScrubTime();
	Current = Provider->At(ActorId, Time);
	if (Details)
	{
		Details->SetFrame(Current);
	}

	const TRange<double> Range = Debugger->GetCurrentViewRange();
	const double Start = Range.GetLowerBoundValue();
	const double End = Range.GetUpperBoundValue();
	if (Revision == Provider->GetRevision() && ViewStart == Start && ViewEnd == End)
	{
		return;
	}
	Revision = Provider->GetRevision();
	ViewStart = Start;
	ViewEnd = End;
	Timeline->EventPoints.Reset();
	Timeline->EventWindows.Reset();

	Provider->Enumerate(ActorId, Start, End, [this, End](const FRagdollDebugFrame& Frame)
	{
		for (const FRagdollDebugEvent& Event : Frame.Events)
		{
			const int32 EventLane = GetEventLane(Event);
			if (!IsTimelineEvent(Event) || (Lane >= 0 && EventLane != Lane))
			{
				continue;
			}
			Timeline->EventPoints.Add({
				Event.Time,
				FText::FromString(Event.Name),
				FText::FromString(FString::Printf(TEXT("Session %u Attempt %u | %s"), Event.Session, Event.Attempt, *Event.Detail)),
				Event.bWarning ? FLinearColor::Red : LaneColor(EventLane)
			});
		}

		if (Frame.bActive && (Lane < 0 || Lane == 2))
		{
			const FLinearColor WindowColor = Frame.Phase.Contains(TEXT("Recovering"))
				? FLinearColor(0.95f, 0.55f, 0.15f)
				: LaneColor(2);
			Timeline->EventWindows.Add({
				Frame.Time,
				FMath::Min(Frame.Time + Frame.DeltaSeconds, End),
				FText::FromString(Frame.Phase),
				FText::FromString(Frame.Montage.IsEmpty() ? Frame.GAStage : Frame.Montage),
				WindowColor
			});
		}
	});
}

bool FTrack::UpdateInternal()
{
	Refresh();
	// FRewindDebuggerTrack::Update only dispatches this node; owners update their children.
	bool bChanged = false;
	for (const TSharedPtr<FRewindDebuggerTrack>& Child : Children)
	{
		bChanged |= Child->Update();
	}
	return bChanged;
}

void FTrackCreator::GetTrackTypesInternal(TArray<RewindDebugger::FRewindDebuggerTrackType>& Types) const
{
	Types.Add({TEXT("Ragdoll"), NSLOCTEXT("IMGRagdoll", "Track", "Ragdoll")});
}

bool FTrackCreator::HasDebugInfoInternal(const RewindDebugger::FObjectId& Id) const
{
	const IRewindDebugger* Debugger = IRewindDebugger::Instance();
	const TraceServices::IAnalysisSession* Session = Debugger ? Debugger->GetAnalysisSession() : nullptr;
	if (!Session)
	{
		return false;
	}
	TraceServices::FAnalysisSessionReadScope Lock(*Session);
	const FProvider* Provider = Session->ReadProvider<FProvider>(FProvider::Name);
	return Provider && Provider->HasData(Id.GetMainId());
}

TSharedPtr<RewindDebugger::FRewindDebuggerTrack> FTrackCreator::CreateTrackInternal(
	const RewindDebugger::FObjectId& Id) const
{
	TSharedRef<FTrack> Track = MakeShared<FTrack>(Id.GetMainId());
	Tracks.Add(Track);
	return Track;
}

void Startup()
{
	Module = MakeShared<FTraceModule>();
	Creator = MakeShared<FTrackCreator>();
	Extension = MakeShared<FExtension>();
	IModularFeatures& Features = IModularFeatures::Get();
	Features.RegisterModularFeature(TraceServices::ModuleFeatureName, Module.Get());
	Features.RegisterModularFeature(
		RewindDebugger::IRewindDebuggerTrackCreator::ModularFeatureName, Creator.Get());
	Features.RegisterModularFeature(IRewindDebuggerExtension::ModularFeatureName, Extension.Get());
}

void Shutdown()
{
	if (Extension)
	{
		Extension->Clear(nullptr);
	}
	IModularFeatures& Features = IModularFeatures::Get();
	if (Extension)
	{
		Features.UnregisterModularFeature(IRewindDebuggerExtension::ModularFeatureName, Extension.Get());
	}
	if (Creator)
	{
		Features.UnregisterModularFeature(
			RewindDebugger::IRewindDebuggerTrackCreator::ModularFeatureName, Creator.Get());
	}
	if (Module)
	{
		Features.UnregisterModularFeature(TraceServices::ModuleFeatureName, Module.Get());
	}
	Tracks.Reset();
	Extension.Reset();
	Creator.Reset();
	Module.Reset();
}
} // namespace IMGRagdollRewind
