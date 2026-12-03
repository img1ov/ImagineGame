#pragma once

#include "CoreMinimal.h"
#include "Character/Ragdoll/IMGRagdollDebugTypes.h"
#include "Widgets/SCompoundWidget.h"

class IStructureDetailsView;
class FStructOnScope;

namespace IMGRagdollRewind
{
class SDetails final : public SCompoundWidget
{
public:
	SLATE_BEGIN_ARGS(SDetails) : _Lane(-1), _ActorId(0) {}
		SLATE_ARGUMENT(int32, Lane)
		SLATE_ARGUMENT(uint64, ActorId)
	SLATE_END_ARGS()

	void Construct(const FArguments& Args);
	void SetFrame(TSharedPtr<const FRagdollDebugFrame> Frame);

private:
	void RefreshView();
	FReply CopyFrame();
	FReply ExportRange();

	int32 Lane = -1;
	uint64 ActorId = 0;
	FString ExportStatus;
	FString ExportPath;
	TSharedPtr<const FRagdollDebugFrame> CurrentFrame;
	TSharedPtr<IStructureDetailsView> Details;
	TSharedPtr<FStructOnScope> LayoutData;
	TSharedPtr<TMap<FName, int32>> Pages;
};
} // namespace IMGRagdollRewind
