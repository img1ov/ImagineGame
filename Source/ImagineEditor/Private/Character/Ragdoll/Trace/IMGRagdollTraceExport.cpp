#include "Character/Ragdoll/Trace/IMGRagdollTraceExport.h"
#include "Character/Ragdoll/Trace/IMGRagdollTraceProvider.h"

#include "Containers/StringConv.h"
#include "Dom/JsonObject.h"
#include "HAL/FileManager.h"
#include "IRewindDebugger.h"
#include "JsonObjectConverter.h"
#include "Misc/DateTime.h"
#include "Misc/Guid.h"
#include "Misc/Paths.h"
#include "Misc/ScopedSlowTask.h"
#include "Policies/CondensedJsonPrintPolicy.h"
#include "Serialization/Archive.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"
#include "UObject/UnrealType.h"

namespace IMGRagdollRewind
{
namespace
{
TSharedPtr<FJsonObject> RecordObject(const UStruct* Type, const void* Record);

TSharedPtr<FJsonValue> ExportValue(FProperty* Property, const void* Value)
{
	if (const FInt64Property* Signed = CastField<FInt64Property>(Property))
	{
		return MakeShared<FJsonValueString>(LexToString(Signed->GetPropertyValue(Value)));
	}
	if (const FUInt64Property* Unsigned = CastField<FUInt64Property>(Property))
	{
		return MakeShared<FJsonValueString>(LexToString(Unsigned->GetPropertyValue(Value)));
	}
	if (const FStructProperty* Struct = CastField<FStructProperty>(Property))
	{
		if (const TSharedPtr<FJsonObject> Object = RecordObject(Struct->Struct, Value))
		{
			return MakeShared<FJsonValueObject>(Object);
		}
	}
	return nullptr;
}

TSharedPtr<FJsonObject> RecordObject(const UStruct* Type, const void* Record)
{
	// Preserve identities and expand math fields instead of using native rounded ExportTextItem strings.
	static const FJsonObjectConverter::CustomExportCallback Export =
		FJsonObjectConverter::CustomExportCallback::CreateStatic(&ExportValue);
	TSharedRef<FJsonObject> Object = MakeShared<FJsonObject>();
	if (!FJsonObjectConverter::UStructToJsonObject(Type, Record, Object, 0, 0, &Export))
	{
		return nullptr;
	}

	if (Type == FRagdollDebugShape::StaticStruct())
	{
		const FRagdollDebugShape& Shape = *static_cast<const FRagdollDebugShape*>(Record);
		Object->RemoveField(TEXT("color"));
		Object->RemoveField(TEXT("thickness"));
		if (Shape.Primitive == ERagdollDebugPrimitive::Point
			|| Shape.Primitive == ERagdollDebugPrimitive::Line
			|| Shape.Primitive == ERagdollDebugPrimitive::Arrow)
		{
			Object->RemoveField(TEXT("size"));
		}
	}

	for (auto It = Object->Values.CreateIterator(); It; ++It)
	{
		const TSharedPtr<FJsonValue>& Value = It.Value();
		if (Value && ((Value->Type == EJson::String && Value->AsString().IsEmpty())
			|| (Value->Type == EJson::Array && Value->AsArray().IsEmpty())))
		{
			It.RemoveCurrent();
		}
	}
	return Object;
}

bool WriteLine(FArchive& File, const TSharedRef<FJsonObject>& Object)
{
	FString Text;
	if (!FJsonSerializer::Serialize(
		Object, TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&Text)))
	{
		return false;
	}
	Text += TEXT("\n");
	const FTCHARToUTF8 Utf8(*Text);
	File.Serialize(const_cast<void*>(static_cast<const void*>(Utf8.Get())), Utf8.Length());
	return !File.IsError();
}

TSharedRef<FJsonObject> Metadata()
{
	TSharedRef<FJsonObject> Object = MakeShared<FJsonObject>();
	Object->SetStringField(TEXT("type"), TEXT("metadata"));
	Object->SetStringField(TEXT("schema"), TEXT("ImagineGame.Ragdoll.DebugExport"));
	Object->SetNumberField(TEXT("version"), 1);
	Object->SetStringField(TEXT("math_encoding"), TEXT("expanded reflected numeric fields"));
	Object->SetStringField(TEXT("trace_events"), TEXT("IMGRagdoll/FrameV1"));
	Object->SetStringField(TEXT("exported_utc"), FDateTime::UtcNow().ToIso8601());
	Object->SetStringField(TEXT("int64_encoding"), TEXT("decimal strings"));
	Object->SetStringField(TEXT("time_basis"), TEXT("Object World recording elapsed seconds"));
	Object->SetStringField(
		TEXT("role_values"), TEXT("0=None, 1=Simulated Proxy, 2=Autonomous Proxy, 3=Authority"));
	Object->SetStringField(
		TEXT("net_mode_values"), TEXT("0=Standalone, 1=Dedicated Server, 2=Listen Server, 3=Client"));
	Object->SetStringField(
		TEXT("scope"),
		TEXT("Agent analysis projection for one actor; display filters do not apply. Rendering color, line thickness and point size are omitted; sphere radius and capsule dimensions remain in size/radius. Omitted strings/arrays are empty, not dropped samples."));
	return Object;
}
} // namespace

bool FrameToJson(const FRagdollDebugFrame& Frame, FString& OutText)
{
	OutText.Reset();
	const TSharedPtr<FJsonObject> Object = RecordObject(FRagdollDebugFrame::StaticStruct(), &Frame);
	if (!Object)
	{
		return false;
	}
	const TSharedRef<FJsonObject> Root = Metadata();
	Root->SetStringField(TEXT("type"), TEXT("frame_snapshot"));
	Root->SetObjectField(TEXT("frame"), Object);
	return FJsonSerializer::Serialize(Root, TJsonWriterFactory<>::Create(&OutText));
}

bool RecordToJson(const UStruct* Type, const void* Record, FString& OutText)
{
	OutText.Reset();
	if (!Type || !Record)
	{
		return false;
	}
	const TSharedPtr<FJsonObject> Object = RecordObject(Type, Record);
	return Object && FJsonSerializer::Serialize(Object.ToSharedRef(), TJsonWriterFactory<>::Create(&OutText));
}

bool ExportVisibleRange(uint64 ActorId, FString& OutPath, FString& OutError)
{
	OutPath.Reset();
	OutError.Reset();
	const IRewindDebugger* Debugger = IRewindDebugger::Instance();
	const TSharedPtr<const TraceServices::IAnalysisSession> Session =
		Debugger ? Debugger->GetAnalysisSessionAsShared() : nullptr;
	if (!Debugger || !Session || Debugger->IsRecording())
	{
		OutError = TEXT("Stop recording and select a recorded Ragdoll track before exporting.");
		return false;
	}

	const TRange<double> Range = Debugger->GetCurrentViewRange();
	if (!Range.HasLowerBound() || !Range.HasUpperBound())
	{
		OutError = TEXT("The timeline has no bounded visible range.");
		return false;
	}
	const double Start = Range.GetLowerBoundValue();
	const double End = Range.GetUpperBoundValue();
	if (!FMath::IsFinite(Start) || !FMath::IsFinite(End) || End < Start)
	{
		OutError = TEXT("The visible time range is invalid.");
		return false;
	}

	TArray<TSharedPtr<const FRagdollDebugFrame>> Frames;
	{
		TraceServices::FAnalysisSessionReadScope Lock(*Session);
		if (const FProvider* Provider = Session->ReadProvider<FProvider>(FProvider::Name))
		{
			Provider->ReadFrames(ActorId, Start, End, Frames);
		}
	}
	// Retain immutable frames; conversion and disk I/O must not hold the analysis lock.
	if (Frames.IsEmpty())
	{
		OutError = TEXT("No analyzed Ragdoll frames for this actor in the visible range.");
		return false;
	}

	const FString Directory = FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir() / TEXT("Debug/Ragdoll"));
	if (!IFileManager::Get().MakeDirectory(*Directory, true))
	{
		OutError = TEXT("Could not create the Ragdoll export directory.");
		return false;
	}

	const FString Filename = FString::Printf(
		TEXT("Ragdoll_%s_%s_%s.jsonl"),
		*LexToString(ActorId),
		*FDateTime::UtcNow().ToString(TEXT("%Y%m%d_%H%M%S")),
		*FGuid::NewGuid().ToString(EGuidFormats::Digits));
	const FString FullPath = Directory / Filename;
	TUniquePtr<FArchive> File(IFileManager::Get().CreateFileWriter(*FullPath));
	if (!File)
	{
		OutError = FString::Printf(TEXT("Could not open export file: %s"), *FullPath);
		return false;
	}

	const TSharedRef<FJsonObject> Meta = Metadata();
	Meta->SetStringField(TEXT("actor_id"), LexToString(ActorId));
	Meta->SetStringField(TEXT("actor"), Frames[0]->Actor);
	Meta->SetStringField(TEXT("world"), Frames[0]->World);
	Meta->SetNumberField(TEXT("role"), Frames[0]->Role);
	Meta->SetNumberField(TEXT("net_mode"), Frames[0]->NetMode);
	Meta->SetNumberField(TEXT("range_start"), Start);
	Meta->SetNumberField(TEXT("range_end"), End);
	Meta->SetNumberField(TEXT("frame_count"), Frames.Num());

	FScopedSlowTask Task(static_cast<float>(Frames.Num() + 1), NSLOCTEXT("IMGRagdoll", "Export", "Exporting Ragdoll trace..."));
	Task.MakeDialog(true);
	Task.EnterProgressFrame(1.f);

	bool bSuccess = WriteLine(*File, Meta);
	bool bCancelled = false;
	for (const TSharedPtr<const FRagdollDebugFrame>& Frame : Frames)
	{
		if (!bSuccess)
		{
			break;
		}
		if (Task.ShouldCancel())
		{
			bCancelled = true;
			bSuccess = false;
			break;
		}
		Task.EnterProgressFrame(1.f);
		const TSharedPtr<FJsonObject> Object = RecordObject(FRagdollDebugFrame::StaticStruct(), Frame.Get());
		bSuccess = Object && WriteLine(*File, Object.ToSharedRef());
	}

	bSuccess &= File->Close();
	File.Reset();

	if (!bSuccess)
	{
		const bool bDeleted = IFileManager::Get().Delete(*FullPath, false, true);
		OutError = bCancelled
			? (bDeleted ? TEXT("Export cancelled.") : FString::Printf(TEXT("Export cancelled; partial file remains: %s"), *FullPath))
			: (bDeleted ? TEXT("Export failed while writing JSONL.") : FString::Printf(TEXT("Export failed; partial file remains: %s"), *FullPath));
		return false;
	}

	OutPath = FullPath;
	return true;
}
} // namespace IMGRagdollRewind
