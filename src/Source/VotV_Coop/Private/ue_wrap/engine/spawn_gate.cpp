// ue_wrap/engine/spawn_gate.cpp -- query UWorld::bIsRunningConstructionScript and bIsTearingDown.

#include "ue_wrap/engine/spawn_gate.h"

#include "CoreMinimal.h"
#include "Engine/Engine.h"
#include "Engine/GameInstance.h"
#include "Engine/GameViewportClient.h"
#include "Engine/World.h"

namespace ue_wrap::spawn_gate {

bool WorldRefusesSpawns() {
    if (!::GEngine || !::GEngine->GameViewport) return false;
    ::UGameInstance* gi = ::GEngine->GameViewport->GetGameInstance();
    ::UWorld* world = gi ? gi->GetWorld() : ::GEngine->GameViewport->GetWorld();
    if (!world) return false;
    return world->bIsRunningConstructionScript != 0 || world->bIsTearingDown != 0;
}

}  // namespace ue_wrap::spawn_gate
