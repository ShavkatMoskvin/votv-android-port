#pragma once

#include "CoreMinimal.h"

struct FMobileDeviceHardwareInfo
{
	FString Make;
	FString Model;
	FString AndroidVersion;
	int32 SdkInt = 0;
	FString SocName;
	FString GpuName;
	uint64 TotalRamMiB = 0;
	uint64 SwapTotalMiB = 0;
	uint64 AvailRamAtBootMiB = 0;
	int32 CpuCores = 0;
	// 0 = Low (<= 6.25 GiB), 1 = Mid (<= 9.25 GiB), 2 = High (> 9.25 GiB)
	int32 RamTier = 1;
	// 0 = Budget/Weak GPU, 1 = Mid-range GPU, 2 = Flagship GPU
	int32 GpuTier = 1;
	FString LastOsExitReason;
	bool bPreviousSessionCrashed = false;
	FString PreviousCrashSummary;
	bool bEarlyInitialized = false;
	bool bRuntimeInitialized = false;
};

// Early boot detection (TaskGraphSystemReady, before RHIInit): parses /proc/meminfo, CPU cores,
// and installs an async-signal-safe native crash signal handler before Vulkan initializes.
void InitializeMobileDeviceDiagnosticsEarly();

// Writes an immediate boot-stage breadcrumb to Saved/VotV_EarlyBoot.txt (works even before RHIInit).
void RecordMobileEarlyBootStage(const char* StageName);

// Runtime initialization (PostEngineInit, after JNI & RHI are live): reads device model/SoC/GPU,
// checks Android 11+ ApplicationExitInfo, preserves any previous crash/LMK session log, and
// installs error hooks.
void InitializeMobileDeviceDiagnosticsRuntime();

// Periodic lightweight breadcrumb flush + live peak tracking.
void TickMobileDeviceDiagnostics(const FString& CurrentMapName, double NowSeconds);

// Records a timestamped milestone/warning into the session ring buffer and optionally flushes to disk.
void RecordMobileDiagEvent(const TCHAR* EventTag, const FString& Details = FString(), bool bFlushNow = false);

// Marks clean graceful exit so the next boot knows this session did not crash or get LMK-killed.
void MarkMobileDiagnosticsCleanExit();

const FMobileDeviceHardwareInfo& GetMobileDeviceHardwareInfo();

// Compact 1-line summary for Settings UI (RU/EN localized).
FString GetMobileDeviceShortLabel();

// Short previous-crash warning line (empty if previous launch exited cleanly or had no error).
FString GetMobilePreviousCrashShortNotice();

// Builds a Telegram-ready diagnostic report containing device hardware, graphics settings,
// live & peak RAM, previous crash/LMK exit reason, and recent session milestones.
FString BuildMobileDiagnosticsReportText();

// Saves report to Saved/VotV_DiagReport.txt, copies it to clipboard, and opens Android Share Sheet.
bool ExportAndShareMobileDiagnosticsReport();
