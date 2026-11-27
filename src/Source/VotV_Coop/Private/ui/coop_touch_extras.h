// ui/coop_touch_extras.h -- Session moderation, ban list, skin picker, nameplate toggle,
// listed/UPnP header, and replicated server settings sections for the Android touch UI.

#pragma once

#include "CoreMinimal.h"
#include "Fonts/SlateFontInfo.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"

class SVerticalBox;
class SWidget;

namespace ui::coop_touch_extras {

struct Hooks {
    TFunction<void(const FString&)> Notify;
    TFunction<void()> RefreshUi;
    TFunction<FSlateFontInfo(int)> FontOfSize;
};

FString FormatUpnpLine();

TSharedRef<SWidget> BuildHostHeaderControls(const Hooks& hooks);
TSharedRef<SWidget> BuildPeerModerationButtons(int slot, const Hooks& hooks);

void AppendBanListSection(SVerticalBox& box, const Hooks& hooks);
void AppendCosmeticsSection(SVerticalBox& box, bool rescanSkins, const Hooks& hooks);
void AppendServerSettingsSection(SVerticalBox& box, bool isHosting, const Hooks& hooks);

// Game-thread incremental skin usability probe while the Cosmetics panel is open.
// Returns true when any skin verdict just transitioned to Usable::No so the picker can refresh.
bool TickSkinResolve(bool cosmeticsVisible);

}  // namespace ui::coop_touch_extras
