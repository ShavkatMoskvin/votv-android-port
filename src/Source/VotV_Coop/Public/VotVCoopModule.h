// VotVCoopModule.h -- UE4 runtime module entry for VotV_Coop.

#pragma once

#include "CoreMinimal.h"
#include "Modules/ModuleInterface.h"

class VOTV_COOP_API FVotVCoopModule final : public IModuleInterface {
public:
    void StartupModule() override;
    void ShutdownModule() override;

    // Install native detours/listeners on demand (safe; script_gate stays disarmed until coop active).
    static bool EnsureSubstrateInstalled();

    // Run non-intrusive Phase 2B selftests (reflection, UTF-8, OpenSSL Ed25519/PBKDF2, GNS).
    static bool RunPhase2BSelftests();
};
