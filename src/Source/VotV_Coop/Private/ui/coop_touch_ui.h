// ui/coop_touch_ui.h -- Native UE4 Slate touch Multiplayer Server Browser & Coop HUD for Android.
// Renders directly on GEngine->GameViewport across Main Menu and Gameplay/Pause without ImGui.

#pragma once

namespace ui::coop_touch_ui {

struct HostCallbacks {
    bool (*IsSessionRunning)() = nullptr;
    bool (*IsHosting)() = nullptr;
    int (*ConnectedPeerCount)() = nullptr;
    void (*RequestStopSession)() = nullptr;
};

void Init(const HostCallbacks& cb);
void Tick();
void Shutdown();
bool IsOpen();
void SetOpen(bool open);
bool IsPauseMenuOpen();
bool TryClosePauseMenu();

}  // namespace ui::coop_touch_ui
