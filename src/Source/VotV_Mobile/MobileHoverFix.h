#pragma once

#include "CoreMinimal.h"

/**
 * Sync ui_UI's viewport dimensions and mobile hover text wrapping rules before Slate/UMG ticks.
 * Safe no-op on non-Android platforms or when no gameplay ui_UI widget is active.
 */
void TickMobileHoverPreTick();

/**
 * Clamp ui_UI hover bounding box, bottom prompt, help text, and action list to safe screen bounds after ui_UI ticks.
 * Safe no-op on non-Android platforms or when hover UI is collapsed.
 */
void TickMobileHoverPostTick();

/**
 * Restore hooked ui_UI UFunction native pointers and clear cached hook state on module shutdown.
 * Safe no-op on non-Android platforms or when no hooks are active.
 */
void ShutdownMobileHoverFix();
