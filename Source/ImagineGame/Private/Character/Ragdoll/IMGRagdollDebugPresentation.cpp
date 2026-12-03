#include "Character/Ragdoll/IMGRagdollDebugTypes.h"

#if !(UE_BUILD_SHIPPING || UE_BUILD_TEST)
#include "Components/LineBatchComponent.h"
#include "DrawDebugLibrary.h"
#include "Engine/World.h"
#include "HAL/IConsoleManager.h"

namespace
{
constexpr uint32 RagdollBatchId = 0x494D4752; // 'IMGR'
constexpr UWorld::ELineBatcherType BatcherTypes[] = {
	UWorld::ELineBatcherType::World,
	UWorld::ELineBatcherType::Foreground
};

TAutoConsoleVariable<bool> Show(
	TEXT("IMG.Ragdoll.DebugDraw"),
	false,
	TEXT("Global Ragdoll geometry show/hide, including Rewind. Never affects recording."),
	ECVF_Cheat);

void WithOwnedBatch(UWorld* World, TFunctionRef<void()> Render)
{
	int32 LineStarts[2] = {};
	int32 PointStarts[2] = {};
	for (int32 Index = 0; Index < UE_ARRAY_COUNT(BatcherTypes); ++Index)
	{
		if (const ULineBatchComponent* Batcher = World->GetLineBatcher(BatcherTypes[Index]))
		{
			LineStarts[Index] = Batcher->BatchedLines.Num();
			PointStarts[Index] = Batcher->BatchedPoints.Num();
		}
	}

	Render();

	// DrawDebugLibrary appends synchronously on the game thread; claim only our new primitives.
	for (int32 Index = 0; Index < UE_ARRAY_COUNT(BatcherTypes); ++Index)
	{
		if (ULineBatchComponent* Batcher = World->GetLineBatcher(BatcherTypes[Index]))
		{
			for (int32 Line = LineStarts[Index]; Line < Batcher->BatchedLines.Num(); ++Line)
			{
				Batcher->BatchedLines[Line].BatchID = RagdollBatchId;
			}
			for (int32 Point = PointStarts[Index]; Point < Batcher->BatchedPoints.Num(); ++Point)
			{
				Batcher->BatchedPoints[Point].BatchID = RagdollBatchId;
			}
		}
	}
}
} // namespace

bool IMGRagdollDebugPresentation::IsShown()
{
	return Show.GetValueOnGameThread();
}

void IMGRagdollDebugPresentation::Clear(UWorld* World)
{
	if (!World)
	{
		return;
	}
	for (const UWorld::ELineBatcherType Type : BatcherTypes)
	{
		if (ULineBatchComponent* Batcher = World->GetLineBatcher(Type))
		{
			Batcher->ClearBatch(RagdollBatchId);
		}
	}
}

void IMGRagdollDebugPresentation::Draw(UWorld* World, const FRagdollDebugFrame& Frame)
{
	if (!World || !IsShown())
	{
		return;
	}

	WithOwnedBatch(World, [&]()
	{
		const FDebugDrawer Drawer(World);
		for (const FRagdollDebugShape& Shape : Frame.Geometry)
		{
			const FDrawDebugLineStyle Style(FLinearColor(Shape.Color), 0.f);
			switch (Shape.Primitive)
			{
			case ERagdollDebugPrimitive::Line:
				UDrawDebugLibrary::DrawDebugLine(Drawer, Shape.Start, Shape.End, Style);
				break;
			case ERagdollDebugPrimitive::Arrow:
				UDrawDebugLibrary::DrawDebugArrow(Drawer, Shape.Start, Shape.End, Style);
				break;
			case ERagdollDebugPrimitive::Point:
				UDrawDebugLibrary::DrawDebugPoint(
					Drawer,
					Shape.Start,
					FDrawDebugPointStyle(FLinearColor(Shape.Color), FMath::Min(Shape.Size, 3.f)));
				break;
			case ERagdollDebugPrimitive::Sphere:
				UDrawDebugLibrary::DrawDebugSphere(
					Drawer, Shape.Start, FRotator::ZeroRotator, Style, true, Shape.Size, 12);
				break;
			case ERagdollDebugPrimitive::Capsule:
				UDrawDebugLibrary::DrawDebugCapsule(
					Drawer,
					Shape.Start,
					Shape.Rotation,
					Style,
					true,
					Shape.Radius,
					FMath::Max(0.f, Shape.Size - Shape.Radius),
					12);
				break;
			}
		}
	});
}
#else
bool IMGRagdollDebugPresentation::IsShown()
{
	return false;
}
void IMGRagdollDebugPresentation::Clear(UWorld*) {}
void IMGRagdollDebugPresentation::Draw(UWorld*, const FRagdollDebugFrame&) {}
#endif
