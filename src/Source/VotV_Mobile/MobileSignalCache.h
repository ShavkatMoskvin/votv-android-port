#pragma once

// Runtime storage policy for the original ConstantQNRT results. No reflected
// class, property, package path or Blueprint function signature is changed.
void InitializeMobileSignalCache();
void TickMobileSignalCache(bool ForceScan = false);
void FlushMobileSignalCacheBeforeMapLoad(double MaxWaitSeconds = 5.0);
void ShutdownMobileSignalCache();
