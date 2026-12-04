#pragma once

#include "CoreMinimal.h"
class UWorld;

// Local rendering preferences only. No original reflected/gameplay contracts.
struct FMobileGraphicsSettings
{
	float RenderScale = 0.70f;
	float PortalScale = 0.5f;
	int32 TargetFPS = 30;
	int32 MobileMSAA = 1; // Legacy mirror: 1 = Off/FXAA/TAA, 2 = 2x MSAA, 4 = 4x MSAA
	int32 AAMode = 0; // 0 = Off, 1 = FXAA, 2 = 2x MSAA (ES3.1), 3 = 4x MSAA (ES3.1), 4 = TAA (SM5)
	// 0 = Minimum (FPS), 1 = Balanced, 2 = Original, 3 = Follow game settings, 4 = Custom
	int32 QualityPreset = 1;
	int32 ShadowLevel = 1; // 0 = Off, 1 = Low, 2 = Medium, 3 = High
	float ViewDistanceScale = 0.50f; // 0.25..1.00
	int32 FoliageLevel = 2; // 0 = Off, 1 = Minimum, 2 = Medium, 3 = Full
	int32 EffectsLevel = 1; // 0 = Minimum, 1 = Balanced, 2 = Maximum
	int32 DetailLevel = 1; // 0 = Economy, 1 = Medium, 2 = High
	float Brightness = 1.0f; // 0.50..2.00 UI brightness/gamma multiplier
	bool bAutoExposure = false; // Optional PC-like eye adaptation (r.EyeAdaptationQuality=2)
	int32 DisplayScaleMode = 0; // 0 = 720p (1.0), 1 = 1080p (1.5), 2 = 1440p (2.0), 3 = Native Max (0.0)
	bool bExpandCutout = true; // Expand into camera cutout / edges on phones
	bool bUnlockAspectRatio = true; // Remove 16:9 black bars on constrained cameras (e.g. menu)
	int32 PerfOverlayMode = 0; // 0 = Off (use game's native FPS), 1 = RAM only, 2 = FPS + RAM
};

// Populates preset-owned fields (0..2) while preserving PortalScale, TargetFPS, AAMode, and MobileMSAA.
void ApplyQualityPresetToSettings(int32 PresetIndex, FMobileGraphicsSettings& InOutSettings);
// Populates optimal defaults based on auto-detected device RAM & GPU tier.
void ApplyAutoHardwareGraphicsDefaults(FMobileGraphicsSettings& InOutSettings);
bool IsMobileLowRamDevice();
bool IsMobileLowRamModeActive();
void ApplyEarlyLowRamBootCVars();
FIntPoint GetMobileNativeViewportSize();
void InitializeMobileGraphicsBudget();
void InitializeMobileCookedMaterialQuality();
int32 GetMobileGraphicsFramePace();
void ResetMobileGraphicsFramePace();
void TickMobileGraphicsBudget(UWorld* World);
void UpdateMobileStreamingBudget(bool bInBackground, bool bDuringMapLoad, uint64 AvailablePhysical, const TCHAR* Reason);
void ShutdownMobileGraphicsBudget();
FMobileGraphicsSettings GetMobileGraphicsSettings();
int32 GetMobileCpuParticleCap();
void ApplyMobileGraphicsSettings(const FMobileGraphicsSettings& Settings);
void EnforceMobileCameraAspect();
void NotifyMobileGraphicsPreLoad();
void NotifyMobileGraphicsPostLoad();
void NotifyGameGraphicsApplied();
void SetMobileSettingsPanelVisible(bool bVisible);
bool IsMobileSettingsPanelVisible();
