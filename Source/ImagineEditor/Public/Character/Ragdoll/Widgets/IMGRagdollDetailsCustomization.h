#pragma once

#include "CoreMinimal.h"
#include "Character/Ragdoll/IMGRagdollDebugTypes.h"

class IDetailCustomization;

namespace IMGRagdollRewind
{
TSharedRef<IDetailCustomization> MakeRagdollDetailsCustomization(
	TSharedPtr<const FRagdollDebugFrame> Frame,
	int32 Lane,
	TSharedRef<TMap<FName, int32>> Pages);
} // namespace IMGRagdollRewind
