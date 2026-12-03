#include "Character/Ragdoll/Widgets/IMGRagdollDetailsCustomization.h"
#include "Character/Ragdoll/IMGRagdollRewindData.h"
#include "Character/Ragdoll/Trace/IMGRagdollTraceExport.h"
#include "Character/Ragdoll/Widgets/IMGRagdollDetailWidgets.h"

#include "DetailCategoryBuilder.h"
#include "DetailLayoutBuilder.h"
#include "DetailWidgetRow.h"
#include "Editor.h"
#include "Framework/Commands/UIAction.h"
#include "HAL/PlatformApplicationMisc.h"
#include "IDetailChildrenBuilder.h"
#include "IDetailCustomNodeBuilder.h"
#include "IDetailCustomization.h"
#include "IDetailGroup.h"
#include "Misc/MessageDialog.h"
#include "SourceCodeNavigation.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "UObject/NoExportTypes.h"
#include "UObject/SoftObjectPath.h"
#include "UObject/UnrealType.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SHyperlink.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Text/STextBlock.h"

namespace IMGRagdollRewind
{
namespace
{
FText Label(const FString& Value)
{
	return FText::FromString(Value);
}

TSharedRef<SWidget> Text(const FText& Value)
{
	return ReadOnlyText(Value, Value.ToString().Len() > 120 || Value.ToString().Contains(TEXT("\n")));
}

void FillRow(FDetailWidgetRow& Row, const FText& Name, const TSharedRef<SWidget>& Value)
{
	Row.NameContent()
	[
		SNew(STextBlock).Text(Name).Font(IDetailLayoutBuilder::GetDetailFont()).AutoWrapText(true)
	];
	Row.ValueContent().MinDesiredWidth(180).MaxDesiredWidth(900)[Value];
}

void ValueRow(
	FDetailWidgetRow& Row,
	const FText& Name,
	const FString& Display,
	const FString& Raw,
	FName Key = NAME_None)
{
	FillRow(Row, Name, ReadOnlyValue(Name, Display, Raw));
	SetDetailCopyActions(Row, Key.IsNone() ? Name.ToString() : Key.ToString(), Raw, Display);
}

void OpenAsset(const FString& Path)
{
	UObject* Object = FSoftObjectPath(Path).TryLoad();
	if (UClass* Class = Cast<UClass>(Object))
	{
		if (Class->ClassGeneratedBy)
		{
			Object = Class->ClassGeneratedBy;
		}
		else
		{
			if (!FSourceCodeNavigation::NavigateToClass(Class))
			{
				FMessageDialog::Open(EAppMsgType::Ok,
					Label(TEXT("Source navigation is unavailable for this native ability.")));
			}
			return;
		}
	}
	UAssetEditorSubsystem* Editors = GEditor ? GEditor->GetEditorSubsystem<UAssetEditorSubsystem>() : nullptr;
	if (!Object || !Editors || !Editors->OpenEditorForAsset(Object))
	{
		FMessageDialog::Open(EAppMsgType::Ok, Label(TEXT("Could not open the recorded asset: ") + Path));
	}
}

TSharedRef<SWidget> AssetLink(const FString& Path, const FString& Name)
{
	if (Path.IsEmpty() || Path == TEXT("None"))
	{
		return Text(Label(Name.IsEmpty() ? TEXT("Not recorded") : Name));
	}
	FString Display = Name.IsEmpty() ? FSoftObjectPath(Path).GetAssetName() : Name;
	Display.RemoveFromEnd(TEXT("_C"));
	return SNew(SHorizontalBox)
		+ SHorizontalBox::Slot().AutoWidth()
		[
			SNew(SHyperlink)
			.Text(Label(Display))
			.ToolTipText(Label(Path))
			.OnNavigate_Lambda([Path]() { OpenAsset(Path); })
		];
}

void BrowseAsset(const FString& Path)
{
	UObject* Object = FSoftObjectPath(Path).TryLoad();
	if (UClass* Class = Cast<UClass>(Object); Class && Class->ClassGeneratedBy)
	{
		Object = Class->ClassGeneratedBy;
	}
	if (Object && GEditor)
	{
		TArray<UObject*> Objects{Object};
		GEditor->SyncBrowserToObjects(Objects);
	}
	else
	{
		FMessageDialog::Open(EAppMsgType::Ok, Label(TEXT("Could not locate the recorded asset: ") + Path));
	}
}

void AssetRow(FDetailWidgetRow& Row, const FText& Name, const FString& Path, FString DisplayName)
{
	const bool bHasPath = !Path.IsEmpty() && Path != TEXT("None");
	if (DisplayName.IsEmpty() && bHasPath)
	{
		DisplayName = FSoftObjectPath(Path).GetAssetName();
	}
	DisplayName.RemoveFromEnd(TEXT("_C"));
	FillRow(Row, Name, AssetLink(Path, DisplayName));
	SetDetailCopyActions(Row, Name.ToString(), bHasPath ? Path : DisplayName, DisplayName);
	if (!bHasPath)
	{
		return;
	}
	Row.AddCustomContextMenuAction(
		FUIAction(FExecuteAction::CreateLambda([DisplayName]() { FPlatformApplicationMisc::ClipboardCopy(*DisplayName); })),
		Label(TEXT("Copy asset name")));
	const FUIAction Open(FExecuteAction::CreateLambda([Path]() { OpenAsset(Path); }));
	Row.AddCustomContextMenuAction(Open, Label(TEXT("Open asset / source")), Label(Path));
	const TSharedRef<SHorizontalBox> Actions = SNew(SHorizontalBox);
	if (!Path.StartsWith(TEXT("/Script/")))
	{
		Row.AddCustomContextMenuAction(
			FUIAction(FExecuteAction::CreateLambda([Path]() { BrowseAsset(Path); })),
			Label(TEXT("Browse to asset")),
			Label(Path));
		Actions->AddSlot().AutoWidth()
		[
			DetailIconButton(TEXT("Icons.BrowseContent"), Label(TEXT("Browse to asset in the Content Browser")),
				FOnClicked::CreateLambda([Path]()
				{
					BrowseAsset(Path);
					return FReply::Handled();
				}))
		];
	}
	Row.ExtensionContent()[Actions];
}

FString RawValue(const FProperty* Property, const void* Value, bool bDelimited = false)
{
	if (const FStrProperty* String = CastField<FStrProperty>(Property); String && !bDelimited)
	{
		return String->GetPropertyValue(Value);
	}
	if (const FNumericProperty* Number = CastField<FNumericProperty>(Property); Number && Number->IsFloatingPoint())
	{
		const double NumericValue = Number->GetFloatingPointPropertyValue(Value);
		if (CastField<FFloatProperty>(Property))
		{
			return FString::Printf(TEXT("%.9g"), NumericValue);
		}
		return FString::Printf(TEXT("%.17g"), NumericValue);
	}
	if (const FStructProperty* Struct = CastField<FStructProperty>(Property))
	{
		FString Result = TEXT("(");
		for (TFieldIterator<FProperty> It(Struct->Struct); It; ++It)
		{
			if (Result.Len() > 1)
			{
				Result += TEXT(",");
			}
			Result += It->GetName() + TEXT("=") + RawValue(*It, It->ContainerPtrToValuePtr<void>(Value), true);
		}
		return Result + TEXT(")");
	}
	if (const FArrayProperty* Array = CastField<FArrayProperty>(Property))
	{
		FString Result = TEXT("(");
		FScriptArrayHelper Items(Array, Value);
		for (int32 Index = 0; Index < Items.Num(); ++Index)
		{
			if (Index)
			{
				Result += TEXT(",");
			}
			Result += RawValue(Array->Inner, Items.GetRawPtr(Index), true);
		}
		return Result + TEXT(")");
	}
	FString Result;
	Property->ExportTextItem_Direct(Result, Value, nullptr, nullptr, PPF_Copy | (bDelimited ? PPF_Delimited : 0));
	return Result;
}

FString Display(const FProperty* Property, const void* Value)
{
	if (const FStrProperty* String = CastField<FStrProperty>(Property))
	{
		FString Result = String->GetPropertyValue(Value);
		if (Result.StartsWith(TEXT("ERagdoll")) || Result.StartsWith(TEXT("MOVE_")))
		{
			int32 Colon = INDEX_NONE;
			if (Result.FindLastChar(TEXT(':'), Colon))
			{
				Result.RightChopInline(Colon + 1);
			}
		}
		return Result;
	}
	if (const FEnumProperty* Enum = CastField<FEnumProperty>(Property))
	{
		return Enum->GetEnum()
			->GetDisplayNameTextByValue(Enum->GetUnderlyingProperty()->GetSignedIntPropertyValue(Value))
			.ToString();
	}
	if (const FNumericProperty* Number = CastField<FNumericProperty>(Property); Number && Number->IsFloatingPoint())
	{
		FNumberFormattingOptions Options;
		Options.SetUseGrouping(false).SetMaximumFractionalDigits(3);
		return FText::AsNumber(Number->GetFloatingPointPropertyValue(Value), &Options).ToString();
	}
	if (const FStructProperty* Structure = CastField<FStructProperty>(Property))
	{
		if (Structure->Struct == TBaseStructure<FVector>::Get())
		{
			const FVector& V = *static_cast<const FVector*>(Value);
			return FString::Printf(TEXT("X=%.2f Y=%.2f Z=%.2f"), V.X, V.Y, V.Z);
		}
		return TEXT("Expand to inspect");
	}
	if (const FArrayProperty* Array = CastField<FArrayProperty>(Property))
	{
		return FString::Printf(TEXT("%d entries"), FScriptArrayHelper(Array, Value).Num());
	}
	FString Result;
	Property->ExportTextItem_Direct(Result, Value, nullptr, nullptr, PPF_None);
	return Result;
}

FDetailWidgetRow& AddRow(IDetailCategoryBuilder& Owner, const FText& Search)
{
	return Owner.AddCustomRow(Search);
}

FDetailWidgetRow& AddRow(IDetailGroup& Owner, const FText& Search)
{
	return Owner.AddWidgetRow().FilterString(Search);
}

template <typename OwnerType>
void Fields(OwnerType& Owner, const UStruct* Type, const void* Data, const TArray<FName>& Names = {});

template <typename OwnerType>
void PropertyRow(OwnerType& Owner, const FProperty* Property, const void* Value, FName Key, const FText& Name)
{
	const FString ValueText = Display(Property, Value);
	const FString Raw = RawValue(Property, Value);
	if (const FStructProperty* Struct = CastField<FStructProperty>(Property))
	{
		IDetailGroup& Group = Owner.AddGroup(Key, Name);
		ValueRow(Group.HeaderRow(), Name, ValueText, Raw, Key);
		Fields(Group, Struct->Struct, Value);
	}
	else if (const FArrayProperty* Array = CastField<FArrayProperty>(Property))
	{
		IDetailGroup& Group = Owner.AddGroup(Key, Name);
		ValueRow(Group.HeaderRow(), Name, ValueText, Raw, Key);
		FScriptArrayHelper Items(Array, Value);
		for (int32 Index = 0; Index < Items.Num(); ++Index)
		{
			PropertyRow(Group, Array->Inner, Items.GetRawPtr(Index), FName(*LexToString(Index)),
				Label(LexToString(Index)));
		}
	}
	else
	{
		ValueRow(AddRow(Owner, Label(Name.ToString() + TEXT(" ") + ValueText)), Name, ValueText, Raw, Key);
	}
}

template <typename OwnerType>
void Fields(OwnerType& Owner, const UStruct* Type, const void* Data, const TArray<FName>& Names)
{
	for (TFieldIterator<FProperty> It(Type); It; ++It)
	{
		const FProperty* Property = *It;
		if (!Names.IsEmpty() && !Names.Contains(Property->GetFName()))
		{
			continue;
		}
		if (Type == FRagdollDebugFrame::StaticStruct()
			&& (Property->GetFName() == TEXT("Role") || Property->GetFName() == TEXT("NetMode")))
		{
			const bool bRole = Property->GetFName() == TEXT("Role");
			const FRagdollDebugFrame* Frame = static_cast<const FRagdollDebugFrame*>(Data);
			static const TCHAR* Roles[] = {
				TEXT("None"), TEXT("Simulated Proxy"), TEXT("Autonomous Proxy"), TEXT("Authority")
			};
			static const TCHAR* Modes[] = {
				TEXT("Standalone"), TEXT("Dedicated Server"), TEXT("Listen Server"), TEXT("Client")
			};
			const int32 Index = bRole ? Frame->Role : Frame->NetMode;
			const FString Name = Index >= 0 && Index < 4 ? (bRole ? Roles[Index] : Modes[Index]) : LexToString(Index);
			ValueRow(AddRow(Owner, Label(Name)), Property->GetDisplayNameText(), Name, LexToString(Index),
				Property->GetFName());
			continue;
		}
		PropertyRow(Owner, Property, Property->ContainerPtrToValuePtr<void>(Data), Property->GetFName(),
			Property->GetDisplayNameText());
	}
}

class FRecords final : public IDetailCustomNodeBuilder
{
public:
	FRecords(
		TSharedRef<const FRagdollDebugFrame> InFrame,
		int32 Lane,
		FName InKind,
		TSharedRef<TMap<FName, int32>> InPages)
		: Frame(InFrame)
		, Kind(InKind)
		, Pages(InPages)
	{
		if (Kind == TEXT("Events"))
		{
			for (int32 Index = 0; Index < Frame->Events.Num(); ++Index)
			{
				const FRagdollDebugEvent& Event = Frame->Events[Index];
				if (IsInspectorEvent(Event) && (Lane < 0 ? IsTimelineEvent(Event) : GetEventLane(Event) == Lane))
				{
					Indices.Add(Index);
				}
			}
		}
		else
		{
			if (Lane < 0 || Lane == 2)
			{
				for (int32 Index = 0; Index < Frame->Placements.Num(); ++Index)
				{
					Indices.Add(Index);
				}
			}
		}
		Pages->FindOrAdd(Kind) = FMath::Clamp(Page(), 0, FMath::Max(0, (Indices.Num() - 1) / PageSize));
	}

	virtual FName GetName() const override { return Kind; }
	bool HasRecords() const { return !Indices.IsEmpty(); }
	virtual void SetOnRebuildChildren(FSimpleDelegate Delegate) override { Rebuild = Delegate; }

	virtual void GenerateHeaderRowContent(FDetailWidgetRow& Row) override
	{
		Row.NameContent()[Text(Label(FString::Printf(TEXT("%s (%d)"), *Kind.ToString(), Indices.Num())))];
		Row.ValueContent()
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().AutoWidth()
			[
				SNew(SButton)
				.Text(Label(TEXT("Previous")))
				.Visibility(Indices.Num() > PageSize ? EVisibility::Visible : EVisibility::Collapsed)
				.IsEnabled_Lambda([this]() { return Page() > 0; })
				.OnClicked_Lambda([this]()
				{
					--Pages->FindOrAdd(Kind);
					Rebuild.ExecuteIfBound();
					return FReply::Handled();
				})
			]
			+ SHorizontalBox::Slot().AutoWidth().Padding(6, 0)
			[
				SNew(STextBlock).Font(IDetailLayoutBuilder::GetDetailFont()).Text_Lambda([this]()
				{
					return Label(Indices.Num()
						? FString::Printf(TEXT("%d - %d"), Page() * PageSize + 1, FMath::Min((Page() + 1) * PageSize, Indices.Num()))
						: TEXT("No records in this frame"));
				})
			]
			+ SHorizontalBox::Slot().AutoWidth()
			[
				SNew(SButton)
				.Text(Label(TEXT("Next")))
				.Visibility(Indices.Num() > PageSize ? EVisibility::Visible : EVisibility::Collapsed)
				.IsEnabled_Lambda([this]() { return (Page() + 1) * PageSize < Indices.Num(); })
				.OnClicked_Lambda([this]()
				{
					++Pages->FindOrAdd(Kind);
					Rebuild.ExecuteIfBound();
					return FReply::Handled();
				})
			]
		];
		Row.NameContent().Widget->SetToolTipText(Label(TEXT(
			"Expand records to inspect their fields. Large collections use pages; Details search applies to the current page. Text export includes every record.")));
	}

	virtual void GenerateChildContent(IDetailChildrenBuilder& Builder) override
	{
		for (int32 Item = Page() * PageSize; Item < FMath::Min((Page() + 1) * PageSize, Indices.Num()); ++Item)
		{
			const int32 Index = Indices[Item];
			FString Title;
			FString Summary;
			const UStruct* Type = nullptr;
			const void* Data = nullptr;
			if (Kind == TEXT("Events"))
			{
				const FRagdollDebugEvent& Event = Frame->Events[Index];
				Title = Event.Name;
				Summary = FString::Printf(TEXT("%.3f s | S%u A%u | %s"),
					Event.Time, Event.Session, Event.Attempt, *UEnum::GetDisplayValueAsText(Event.Phase).ToString());
				Type = FRagdollDebugEvent::StaticStruct();
				Data = &Event;
			}
			else
			{
				const FRagdollDebugPlacement& Placement = Frame->Placements[Index];
				Title = FString::Printf(TEXT("S%u A%u | %s"), Placement.Session, Placement.Attempt, *Placement.Label);
				Summary = FString::Printf(TEXT("%s | %s"),
					Placement.bAccepted ? TEXT("Accepted") : TEXT("Rejected"), *Placement.Issue);
				Type = FRagdollDebugPlacement::StaticStruct();
				Data = &Placement;
			}

			IDetailGroup& Group = Builder.AddGroup(FName(*LexToString(Index)), Label(Title));
			FString Json;
			const bool bHasJson = RecordToJson(Type, Data, Json);
			const FString FullValue = bHasJson ? MoveTemp(Json) : Summary;
			FDetailWidgetRow& Header = Group.HeaderRow();
			FillRow(Header, Label(Title), ReadOnlyValue(Label(Title), Summary, FullValue));
			SetDetailCopyActions(Header, Title, FullValue, Summary);
			if (bHasJson)
			{
				Header.NameContent().Widget->SetToolTipText(
					Label(TEXT("Right-click Copy to copy this complete record as JSON.")));
			}
			TArray<FName> FieldNames;
			if (Kind == TEXT("Events"))
			{
				for (TFieldIterator<FProperty> It(Type); It; ++It)
				{
					if (It->GetFName() != TEXT("Name") && It->GetFName() != TEXT("Stage"))
					{
						FieldNames.Add(It->GetFName());
					}
				}
			}
			Fields(Group, Type, Data, FieldNames);
		}
	}

private:
	int32 Page() const { return Pages->FindRef(Kind); }

	static constexpr int32 PageSize = 32;
	TSharedRef<const FRagdollDebugFrame> Frame;
	FName Kind;
	TSharedRef<TMap<FName, int32>> Pages;
	TArray<int32> Indices;
	FSimpleDelegate Rebuild;
};

class FCustomization final : public IDetailCustomization
{
public:
	FCustomization(
		TSharedPtr<const FRagdollDebugFrame> InFrame,
		int32 InLane,
		TSharedRef<TMap<FName, int32>> InPages)
		: Frame(InFrame)
		, Lane(InLane)
		, Pages(InPages)
	{
	}

	virtual void CustomizeDetails(IDetailLayoutBuilder& Builder) override
	{
		for (TFieldIterator<FProperty> It(FRagdollDebugFrame::StaticStruct()); It; ++It)
		{
			Builder.HideProperty(Builder.GetProperty(It->GetFName(), FRagdollDebugFrame::StaticStruct()));
		}

		IDetailCategoryBuilder& Overview = Builder.EditCategory(TEXT("Ragdoll"));
		if (!Frame)
		{
			FillRow(
				Overview.AddCustomRow(Label(TEXT("Status"))),
				Label(TEXT("Status")),
				Text(Label(TEXT("No recorded Ragdoll frame at this scrub time."))));
			return;
		}

		const FRagdollDebugFrame& Data = *Frame;
		const UStruct* Type = FRagdollDebugFrame::StaticStruct();

		// Top Ragdoll summary + asset links
		Fields(Overview, Type, &Data, {
			TEXT("Actor"), TEXT("Role"), TEXT("NetMode"), TEXT("Session"), TEXT("Phase"),
			TEXT("GAStage"), TEXT("bActive"), TEXT("MovementMode")
		});
		AssetRow(
			Overview.AddCustomRow(Label(TEXT("Montage ") + Data.Montage + TEXT(" ") + Data.MontageAssetPath)),
			Label(TEXT("Recovery Montage")),
			Data.MontageAssetPath,
			Data.Montage);
		AssetRow(
			Overview.AddCustomRow(Label(TEXT("Ability ") + Data.AbilityClassPath)),
			Label(TEXT("Ability")),
			Data.AbilityClassPath,
			FString());

		if (Lane < 0 || Lane == 0)
		{
			IDetailCategoryBuilder& Recovery = Builder.EditCategory(TEXT("GA / Recovery"));
			Fields(Recovery, Type, &Data, {
				TEXT("GAStage"), TEXT("bPredictedRecovery"), TEXT("bApproved"), TEXT("bSkipMontage"),
				TEXT("bAwaitingAuthorityEnd"), TEXT("RecoveryWaitReason"), TEXT("StableSeconds"),
				TEXT("RequiredStableTime"), TEXT("EffectiveMaxLinearSpeed"), TEXT("EffectiveMaxAngularSpeed"),
				TEXT("MontagePosition"), TEXT("MontageLength"), TEXT("MontagePhase"),
				TEXT("RecoveryAttempt"), TEXT("RejectedAttempt"), TEXT("ImpactRevision")
			});
		}

		if (Lane < 0 || Lane == 1)
		{
			IDetailCategoryBuilder& Body = Builder.EditCategory(TEXT("Body / Physics"));
			Fields(Body, Type, &Data, {
				TEXT("bBodyActive"), TEXT("BodyIssue"), TEXT("bFaceUp"),
				TEXT("PelvisLocation"), TEXT("PelvisLinearVelocity"), TEXT("PelvisAngularSpeed"),
				TEXT("BoneSpeed"), TEXT("bHasCenterOfMass"), TEXT("CenterOfMass"),
				TEXT("bHasCenterOfMassVelocity"), TEXT("CenterOfMassVelocity"),
				TEXT("OwnerCorrectionRemaining"), TEXT("RecoveryPoseWeight"),
				TEXT("TimeToImpact"), TEXT("InjuryState")
			});
		}

		if (Lane < 0 || Lane == 2)
		{
			IDetailCategoryBuilder& Movement = Builder.EditCategory(TEXT("Movement / Placement"));
			Fields(Movement, Type, &Data, {
				TEXT("Phase"), TEXT("MovementMode"), TEXT("Location"), TEXT("Velocity"),
				TEXT("MovementIssue"), TEXT("EndReason"), TEXT("bExternalTransition"),
				TEXT("bHasApprovedPlacement"), TEXT("ApprovedPlacement")
			});
		}

		if (Lane < 0 || Lane == 3)
		{
			IDetailCategoryBuilder& Network = Builder.EditCategory(TEXT("Network / Replay"));
			Fields(Network, Type, &Data, {
				TEXT("World"), TEXT("Role"), TEXT("NetMode"), TEXT("Session"),
				TEXT("MovementRevision"), TEXT("ImpactRevision"), TEXT("RecoveryAttempt"),
				TEXT("RejectedAttempt"), TEXT("BodyReferenceSequence"),
				TEXT("AbilitySpec"), TEXT("PredictionKey"), TEXT("MontageInstance")
			});
		}

		const TSharedRef<FRecords> Events = MakeShared<FRecords>(Frame.ToSharedRef(), Lane, TEXT("Events"), Pages);
		if (Events->HasRecords())
		{
			Builder.EditCategory(TEXT("Events")).AddCustomBuilder(Events);
		}

		const TSharedRef<FRecords> Placements = MakeShared<FRecords>(Frame.ToSharedRef(), Lane, TEXT("Placements"), Pages);
		if (Placements->HasRecords())
		{
			Builder.EditCategory(TEXT("Placements")).AddCustomBuilder(Placements);
		}

		IDetailCategoryBuilder& Trace = Builder.EditCategory(TEXT("Trace"), FText::GetEmpty(), ECategoryPriority::Uncommon);
		Trace.InitiallyCollapsed(true);
		Fields(Trace, Type, &Data, {
			TEXT("Time"), TEXT("DeltaSeconds"), TEXT("Frame"), TEXT("ActorId"), TEXT("Cycle"), TEXT("Dropped")
		});
	}

private:
	TSharedPtr<const FRagdollDebugFrame> Frame;
	int32 Lane;
	TSharedRef<TMap<FName, int32>> Pages;
};
} // namespace

TSharedRef<IDetailCustomization> MakeRagdollDetailsCustomization(
	TSharedPtr<const FRagdollDebugFrame> Frame,
	int32 Lane,
	TSharedRef<TMap<FName, int32>> Pages)
{
	return MakeShared<FCustomization>(MoveTemp(Frame), Lane, MoveTemp(Pages));
}
} // namespace IMGRagdollRewind
