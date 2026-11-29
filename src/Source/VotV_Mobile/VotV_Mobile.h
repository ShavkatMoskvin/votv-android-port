#pragma once

#include "CoreMinimal.h"

class APlayerController;
class UMaterialInterface;

namespace VotVMobileInputGuard
{
	/** Remove engine debug viewmode/camera exec bindings (e.g. F5=viewmode shadercomplexity) from an active controller's PlayerInput. */
	void SanitizeControllerInput(APlayerController* PC);

	/** Scrub blocked debug exec bindings from Input config, defaults, and all live UPlayerInput instances. */
	void SanitizeAllPlayerInputs(const TCHAR* Reason);

	/** Restore VMI_Lit if any debug viewmode was activated on the game viewport. */
	void EnsureLitViewportViewMode(const TCHAR* Reason);

	/** Register an optional screen-space hit test for external Slate overlays (e.g. VotV_Coop). */
	void SetCoopOverlayHitTest(bool (*HitTestFn)(float ScreenX, float ScreenY));

	/** Register an optional visibility query so gameplay touch input suspends when an external modal UI is open. */
	void SetCoopOverlayOpenFn(bool (*IsOpenFn)());
	bool IsCoopOverlayOpen();

	/** Register an optional visibility query so an unpaused coop pause menu yields direct touch input. */
	void SetCoopPauseMenuOpenFn(bool (*IsOpenFn)());
	bool IsCoopPauseMenuOpen();

	/** Register an optional close callback so the touch Esc button can close an unpaused coop pause menu. */
	void SetCoopPauseMenuCloseFn(bool (*TryCloseFn)());
	bool TryCloseCoopPauseMenu();

	/** Query whether the native Settings screen or HUD Layout Editor is currently open (to avoid HUD badge overlaps). */
	bool IsSettingsOrLayoutUiOpen();
}

namespace VotVMobileRenderGuard
{
	/** Check whether a material or its resolved fallback base has a compiled mobile shader map. */
	bool HasValidMobileShaderMap(const UMaterialInterface* Mat);
}

namespace VotVMobileLinks
{
	/** Open an external https URL safely on Android (via GameActivity JNI) or desktop fallback. */
	void OpenExternalUrl(const TCHAR* Url);
}
