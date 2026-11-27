// ui/coop_touch_hud.h -- Non-interactive passive HUD layer for Android Slate:
// draws projected remote-player nameplates + health bars + overhead chat bubbles,
// passive fading chat feed below the top-left status pill, and tracks unread chat lines.

#pragma once

#include "CoreMinimal.h"
#include "Fonts/SlateFontInfo.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"

class SWidget;

namespace ui::coop_touch_hud {

struct Callbacks {
    TFunction<FSlateFontInfo()> GetFont;
    TFunction<bool()> IsPanelOpen;
    TFunction<bool()> IsSessionRunning;
};

TSharedRef<SWidget> CreatePassiveHudWidget(const Callbacks& cb);

// Unread tracking for the top-left status badge (game thread).
void TickUnread(bool sessionRunning, bool chatTabVisible);
int UnreadCount();
void ResetUnread();

}  // namespace ui::coop_touch_hud
