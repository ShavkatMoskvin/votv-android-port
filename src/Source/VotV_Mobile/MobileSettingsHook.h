#pragma once

#include "CoreMinimal.h"
#include "UObject/Object.h"
#include "MobileSettingsHook.generated.h"

/**
 * Lightweight UObject bridge for UMG dynamic delegates (e.g. button_apply::OnClicked)
 * without requiring Blueprint edits.
 */
UCLASS()
class UVotVMobileSettingsHook : public UObject
{
	GENERATED_BODY()

public:
	TFunction<void()> OnClickedCallback;

	UFUNCTION()
	void HandleClicked();
};
