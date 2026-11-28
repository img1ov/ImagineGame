#pragma once

#include "CoreMinimal.h"
#include "IMGStance.generated.h"

UENUM(BlueprintType)
enum class EIMGStance : uint8
{
	Stand,
	Crouch,
	Crawl
};
