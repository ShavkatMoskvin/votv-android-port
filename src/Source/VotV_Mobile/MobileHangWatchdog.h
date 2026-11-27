#pragma once

#include "CoreMinimal.h"

#if PLATFORM_ANDROID && PLATFORM_ANDROID_ARM64 && !UE_BUILD_SHIPPING
void StartMobileHangWatchdog(volatile int32* AppInBackground);
void StopMobileHangWatchdog();
void MarkMobileHangFrame();
void MarkMobileHangForeground();
void SetMobileHangWatchdogPaused(bool bPaused);

class FMobileHangStage
{
public:
	explicit FMobileHangStage(const char* Stage);
	~FMobileHangStage();
	FMobileHangStage(const FMobileHangStage&) = delete;
	FMobileHangStage& operator=(const FMobileHangStage&) = delete;

private:
	const char* Previous = nullptr;
};
#else
inline void StartMobileHangWatchdog(volatile int32*) {}
inline void StopMobileHangWatchdog() {}
inline void MarkMobileHangFrame() {}
inline void MarkMobileHangForeground() {}
inline void SetMobileHangWatchdogPaused(bool) {}

class FMobileHangStage
{
public:
	explicit FMobileHangStage(const char*) {}
};
#endif
