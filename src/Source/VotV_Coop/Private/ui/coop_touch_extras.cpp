// ui/coop_touch_extras.cpp -- Android Slate session management, moderation, skins & settings helpers.

#include "ui/coop_touch_extras.h"

#include "coop/commands/command_sync.h"
#include "coop/config/config.h"
#include "coop/config/config_registry.h"
#include "coop/moderation/ban_list.h"
#include "coop/moderation/moderation.h"
#include "coop/net/upnp_mapper.h"
#include "coop/player/local_body.h"
#include "coop/player/nameplate.h"
#include "coop/player/roster_ledger.h"
#include "coop/player/skin_registry.h"
#include "coop/session/session_manager.h"

#include "Styling/CoreStyle.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SWrapBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Text/STextBlock.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace ui::coop_touch_extras {
namespace {

bool g_skinScanRequested = false;

FString ModResultText(const TCHAR* verb, coop::moderation::ModResult res) {
    using MR = coop::moderation::ModResult;
    switch (res) {
        case MR::Done:      return FString::Printf(TEXT("%s: OK"), verb);
        case MR::NoSession: return FString::Printf(TEXT("%s: not hosting"), verb);
        case MR::Gone:      return FString::Printf(TEXT("%s: player left seat"), verb);
        case MR::NoId:      return FString::Printf(TEXT("%s: missing player id"), verb);
        case MR::NotBanned: return FString::Printf(TEXT("%s: not banned"), verb);
        case MR::Failed:    return FString::Printf(TEXT("%s: refused"), verb);
    }
    return FString::Printf(TEXT("%s: unknown"), verb);
}

TSharedRef<SWidget> MakeActionButton(const FString& Label,
                                     const FSlateFontInfo& Font,
                                     const FLinearColor& BgColor,
                                     const FLinearColor& TextColor,
                                     TFunction<void()> OnTap,
                                     float PadX = 8.f,
                                     float PadY = 4.f) {
    const FSlateBrush* whiteBrush = FCoreStyle::Get().GetBrush(TEXT("WhiteBrush"));
    return SNew(SButton)
        .ContentPadding(FMargin(0))
        .ButtonColorAndOpacity(FLinearColor(0, 0, 0, 0))
        .OnClicked_Lambda([OnTap = MoveTemp(OnTap)]() {
            if (OnTap) OnTap();
            return FReply::Handled();
        })
        [
            SNew(SBorder)
            .BorderImage(whiteBrush)
            .BorderBackgroundColor(BgColor)
            .Padding(FMargin(PadX, PadY))
            [
                SNew(STextBlock)
                .Text(FText::FromString(Label))
                .Font(Font)
                .ColorAndOpacity(TextColor)
            ]
        ];
}

std::vector<std::string> SplitPipeTokens(const char* tokens) {
    std::vector<std::string> out;
    if (!tokens || !*tokens) return out;
    const char* cur = tokens;
    while (*cur) {
        const char* sep = std::strchr(cur, '|');
        if (!sep) {
            out.emplace_back(cur);
            break;
        }
        out.emplace_back(cur, static_cast<size_t>(sep - cur));
        cur = sep + 1;
    }
    return out;
}

bool EqIgnoreCaseAscii(const std::string& a, const std::string& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        char ca = a[i];
        char cb = b[i];
        if (ca >= 'A' && ca <= 'Z') ca += ('a' - 'A');
        if (cb >= 'A' && cb <= 'Z') cb += ('a' - 'A');
        if (ca != cb) return false;
    }
    return true;
}

std::string FormatFloatClean(double v) {
    char buf[48] = {};
    std::snprintf(buf, sizeof(buf), "%.2f", v);
    std::string s(buf);
    while (s.size() > 1 && s.back() == '0') s.pop_back();
    if (!s.empty() && s.back() == '.') s.pop_back();
    return s;
}

}  // namespace

FString FormatUpnpLine() {
    const coop::net::upnp_mapper::StatusSnapshot st = coop::net::upnp_mapper::GetStatus();
    using US = coop::net::upnp_mapper::State;
    switch (st.state) {
        case US::Idle:
            return st.localIp.empty()
                ? TEXT("UPnP: idle")
                : FString::Printf(TEXT("LAN IP: %s"), UTF8_TO_TCHAR(st.localIp.c_str()));
        case US::Probing:
            return FString::Printf(TEXT("UPnP: mapping UDP %u..."), static_cast<unsigned>(st.port));
        case US::Mapped: {
            const char* extC = st.externalIp.empty() ? "?" : st.externalIp.c_str();
            return FString::Printf(TEXT("UPnP Mapped: %s:%u"),
                                   UTF8_TO_TCHAR(extC),
                                   static_cast<unsigned>(st.port));
        }
        case US::Unavailable: {
            const char* lanC = st.localIp.empty() ? "?" : st.localIp.c_str();
            return FString::Printf(TEXT("UPnP unavailable (LAN: %s)"),
                                   UTF8_TO_TCHAR(lanC));
        }
    }
    return TEXT("UPnP: unknown");
}

TSharedRef<SWidget> BuildHostHeaderControls(const Hooks& hooks) {
    const bool listed = coop::session_manager::ListedState();
    const FSlateFontInfo fSmall = hooks.FontOfSize(12);
    const FLinearColor listedBg = listed
        ? FLinearColor(0.11f, 0.34f, 0.22f, 0.95f)
        : FLinearColor(0.28f, 0.20f, 0.14f, 0.95f);

    return SNew(SHorizontalBox)
        + SHorizontalBox::Slot()
        .AutoWidth()
        .VAlign(VAlign_Center)
        .Padding(0, 0, 8, 0)
        [
            MakeActionButton(
                listed ? TEXT("Listed: ON") : TEXT("Listed: OFF"),
                fSmall, listedBg, FLinearColor(0.95f, 0.98f, 1.0f, 1.0f),
                [hooks, listed]() {
                    coop::session_manager::SetListed(!listed);
                    if (hooks.Notify) {
                        hooks.Notify(!listed ? TEXT("Server lobby: Listed ON") : TEXT("Server lobby: Listed OFF"));
                    }
                    if (hooks.RefreshUi) hooks.RefreshUi();
                }, 9.f, 4.f)
        ]
        + SHorizontalBox::Slot()
        .FillWidth(1.0f)
        .VAlign(VAlign_Center)
        [
            SNew(STextBlock)
            .Text(FText::FromString(FormatUpnpLine()))
            .Font(fSmall)
            .ColorAndOpacity(FLinearColor(0.72f, 0.84f, 0.94f, 1.0f))
        ];
}

TSharedRef<SWidget> BuildPeerModerationButtons(int slot, const Hooks& hooks) {
    const FSlateFontInfo fBtn = hooks.FontOfSize(11);
    return SNew(SHorizontalBox)
        + SHorizontalBox::Slot()
        .AutoWidth()
        .Padding(4, 0, 2, 0)
        [
            MakeActionButton(
                TEXT("TP"), fBtn,
                FLinearColor(0.15f, 0.26f, 0.42f, 0.95f), FLinearColor::White,
                [slot, hooks]() {
                    const auto& lrow = coop::roster_ledger::Get(slot);
                    const auto tok = coop::moderation::TokenFor(slot, lrow.playerNo, lrow.bornGeneration);
                    const auto res = coop::moderation::TeleportPlayerToMe(tok);
                    if (hooks.Notify) hooks.Notify(ModResultText(TEXT("Teleport"), res));
                    if (hooks.RefreshUi) hooks.RefreshUi();
                }, 7.f, 3.f)
        ]
        + SHorizontalBox::Slot()
        .AutoWidth()
        .Padding(2, 0, 2, 0)
        [
            MakeActionButton(
                TEXT("Kick"), fBtn,
                FLinearColor(0.42f, 0.24f, 0.12f, 0.95f), FLinearColor::White,
                [slot, hooks]() {
                    const auto& lrow = coop::roster_ledger::Get(slot);
                    const auto tok = coop::moderation::TokenFor(slot, lrow.playerNo, lrow.bornGeneration);
                    const auto res = coop::moderation::KickPlayer(tok, "");
                    if (hooks.Notify) hooks.Notify(ModResultText(TEXT("Kick"), res));
                    if (hooks.RefreshUi) hooks.RefreshUi();
                }, 7.f, 3.f)
        ]
        + SHorizontalBox::Slot()
        .AutoWidth()
        .Padding(2, 0, 0, 0)
        [
            MakeActionButton(
                TEXT("Ban"), fBtn,
                FLinearColor(0.48f, 0.14f, 0.16f, 0.95f), FLinearColor::White,
                [slot, hooks]() {
                    const auto& lrow = coop::roster_ledger::Get(slot);
                    const auto tok = coop::moderation::TokenFor(slot, lrow.playerNo, lrow.bornGeneration);
                    const auto res = coop::moderation::BanPlayer(tok, "", false);
                    if (hooks.Notify) hooks.Notify(ModResultText(TEXT("Ban"), res));
                    if (hooks.RefreshUi) hooks.RefreshUi();
                }, 7.f, 3.f)
        ];
}

void AppendBanListSection(SVerticalBox& box, const Hooks& hooks) {
    std::vector<coop::ban_list::Entry> bans;
    coop::ban_list::GetSnapshot(bans);
    if (bans.empty()) return;

    const FSlateFontInfo fHdr = hooks.FontOfSize(12);
    const FSlateFontInfo fRow = hooks.FontOfSize(12);
    const FSlateBrush* whiteBrush = FCoreStyle::Get().GetBrush(TEXT("WhiteBrush"));

    box.AddSlot()
    .AutoHeight()
    .Padding(0, 10, 0, 4)
    [
        SNew(STextBlock)
        .Text(FText::FromString(FString::Printf(TEXT("BANNED PLAYERS (%d)"), static_cast<int>(bans.size()))))
        .Font(fHdr)
        .ColorAndOpacity(FLinearColor(0.95f, 0.62f, 0.52f, 1.0f))
    ];

    for (const coop::ban_list::Entry& entry : bans) {
        const std::string banId = entry.id;
        const char* nickC = (entry.nick[0] == '\0') ? "Unknown" : entry.nick;
        const std::string shortId = banId.substr(0, std::min<size_t>(8, banId.size()));
        const FString label = FString::Printf(
            TEXT("%s (%s)"),
            UTF8_TO_TCHAR(nickC),
            UTF8_TO_TCHAR(shortId.c_str()));

        box.AddSlot()
        .AutoHeight()
        .Padding(0, 2, 0, 2)
        [
            SNew(SBorder)
            .BorderImage(whiteBrush)
            .BorderBackgroundColor(FLinearColor(0.11f, 0.08f, 0.09f, 0.85f))
            .Padding(FMargin(8, 5))
            [
                SNew(SHorizontalBox)
                + SHorizontalBox::Slot()
                .FillWidth(1.0f)
                .VAlign(VAlign_Center)
                [
                    SNew(STextBlock)
                    .Text(FText::FromString(label))
                    .Font(fRow)
                    .ColorAndOpacity(FLinearColor(0.92f, 0.86f, 0.86f, 1.0f))
                ]
                + SHorizontalBox::Slot()
                .AutoWidth()
                .VAlign(VAlign_Center)
                [
                    MakeActionButton(
                        TEXT("Unban"), fRow,
                        FLinearColor(0.16f, 0.34f, 0.24f, 0.95f), FLinearColor::White,
                        [banId, hooks]() {
                            const auto res = coop::moderation::Unban(banId.c_str());
                            if (hooks.Notify) hooks.Notify(ModResultText(TEXT("Unban"), res));
                            if (hooks.RefreshUi) hooks.RefreshUi();
                        }, 8.f, 3.f)
                ]
            ]
        ];
    }
}

void AppendCosmeticsSection(SVerticalBox& box, bool rescanSkins, const Hooks& hooks) {
    const FSlateFontInfo fHdr = hooks.FontOfSize(13);
    const FSlateFontInfo fBtn = hooks.FontOfSize(12);
    const bool npVisible = coop::config::ResolveFlag(coop::config_registry::rows::nameplate);

    box.AddSlot()
    .AutoHeight()
    .Padding(0, 6, 0, 6)
    [
        SNew(SHorizontalBox)
        + SHorizontalBox::Slot()
        .AutoWidth()
        .Padding(0, 0, 8, 0)
        [
            MakeActionButton(
                npVisible ? TEXT("Nameplates: ON") : TEXT("Nameplates: OFF"),
                fBtn,
                npVisible ? FLinearColor(0.13f, 0.36f, 0.24f, 0.95f) : FLinearColor(0.28f, 0.19f, 0.19f, 0.95f),
                FLinearColor::White,
                [npVisible, hooks]() {
                    coop::config::SetValue(coop::config_registry::rows::nameplate, npVisible ? "false" : "true");
                    if (hooks.Notify) hooks.Notify(!npVisible ? TEXT("Nameplates enabled") : TEXT("Nameplates hidden"));
                    if (hooks.RefreshUi) hooks.RefreshUi();
                }, 10.f, 5.f)
        ]
        + SHorizontalBox::Slot()
        .AutoWidth()
        [
            MakeActionButton(
                TEXT("Rescan Skins"),
                fBtn,
                FLinearColor(0.16f, 0.24f, 0.36f, 0.95f),
                FLinearColor::White,
                [hooks]() {
                    g_skinScanRequested = false;
                    coop::skins::Entries(true);
                    if (hooks.Notify) hooks.Notify(TEXT("Rescanning skins..."));
                    if (hooks.RefreshUi) hooks.RefreshUi();
                }, 10.f, 5.f)
        ]
    ];

    const auto& entries = coop::skins::Entries(rescanSkins);
    if (rescanSkins || !g_skinScanRequested) {
        g_skinScanRequested = true;
        std::vector<std::string> names;
        names.reserve(entries.size());
        for (const auto& e : entries) {
            names.push_back(e.name);
        }
        coop::skins::RequestUsabilityScan(std::move(names));
    }

    const std::string activeSkin = coop::local_body::LocalSkinNameCopy();
    const char* activeSkinC = activeSkin.empty() ? "dr_kel" : activeSkin.c_str();
    box.AddSlot()
    .AutoHeight()
    .Padding(0, 4, 0, 4)
    [
        SNew(STextBlock)
        .Text(FText::FromString(FString::Printf(
            TEXT("PLAYER SKIN (Current: %s)"),
            UTF8_TO_TCHAR(activeSkinC))))
        .Font(fHdr)
        .ColorAndOpacity(FLinearColor(0.75f, 0.87f, 1.0f, 1.0f))
    ];

    TSharedRef<SWrapBox> wrap = SNew(SWrapBox).UseAllottedSize(true);
    for (const coop::skins::SkinEntry& e : entries) {
        if (coop::skins::UsabilityOf(e.name) == coop::skins::Usable::No) {
            continue;
        }
        const std::string skinName = e.name;
        const bool isCurrent = (skinName == activeSkin) ||
                               (activeSkin.empty() && skinName == coop::skins::kNativeSkinName);
        const FLinearColor bg = isCurrent
            ? FLinearColor(0.16f, 0.44f, 0.30f, 0.96f)
            : FLinearColor(0.12f, 0.16f, 0.24f, 0.92f);

        wrap->AddSlot()
        .Padding(FMargin(0, 0, 6, 6))
        [
            MakeActionButton(
                FString(UTF8_TO_TCHAR(skinName.c_str())),
                fBtn, bg, FLinearColor::White,
                [skinName, hooks]() {
                    coop::local_body::RequestSkin(skinName);
                    if (hooks.Notify) {
                        hooks.Notify(FString::Printf(TEXT("Skin -> %s"), UTF8_TO_TCHAR(skinName.c_str())));
                    }
                    if (hooks.RefreshUi) hooks.RefreshUi();
                }, 10.f, 5.f)
        ];
    }

    box.AddSlot()
    .AutoHeight()
    [
        wrap
    ];
}

void AppendServerSettingsSection(SVerticalBox& box, bool isHosting, const Hooks& hooks) {
    if (!isHosting) return;

    size_t count = 0;
    const coop::config_registry::Row* rows = coop::config_registry::Rows(count);
    if (!rows || count == 0) return;

    const FSlateFontInfo fHdr = hooks.FontOfSize(13);
    const FSlateFontInfo fRow = hooks.FontOfSize(11);
    const FSlateBrush* whiteBrush = FCoreStyle::Get().GetBrush(TEXT("WhiteBrush"));

    box.AddSlot()
    .AutoHeight()
    .Padding(0, 10, 0, 4)
    [
        SNew(STextBlock)
        .Text(FText::FromString(TEXT("LIVE SERVER SETTINGS")))
        .Font(fHdr)
        .ColorAndOpacity(FLinearColor(0.75f, 0.87f, 1.0f, 1.0f))
    ];

    for (size_t i = 0; i < count; ++i) {
        const coop::config_registry::Row* r = &rows[i];
        if (!coop::config_registry::IsServerScope(r)) continue;
        if (coop::config_registry::IsCredentialKey(r->key)) continue;
        if (r->kind == coop::config_registry::Kind::Identity) continue;

        const char* rawLabel = coop::config_registry::RowLabel(r);
        const std::string keyStr(r->key);
        const std::string valStr = coop::config::EffectiveText(*r);
        const char* labelC = (rawLabel && *rawLabel) ? rawLabel : r->key;
        const FString labelText = FString::Printf(TEXT("%s"), UTF8_TO_TCHAR(labelC));
        const FString valDisplay = FString::Printf(TEXT("%s"), UTF8_TO_TCHAR(valStr.c_str()));

        TSharedRef<SHorizontalBox> controls = SNew(SHorizontalBox);
        using K = coop::config_registry::Kind;

        if (r->kind == K::Flag) {
            const bool curBool = (coop::config::FlagVerdict(valStr) > 0);
            controls->AddSlot()
            .AutoWidth()
            [
                MakeActionButton(
                    curBool ? TEXT("ON") : TEXT("OFF"),
                    fRow,
                    curBool ? FLinearColor(0.13f, 0.38f, 0.25f, 0.95f) : FLinearColor(0.28f, 0.18f, 0.18f, 0.95f),
                    FLinearColor::White,
                    [keyStr, curBool, hooks]() {
                        coop::command_sync::Submit(std::string("set ") + keyStr + (curBool ? " false" : " true"));
                        if (hooks.RefreshUi) hooks.RefreshUi();
                    }, 9.f, 3.f)
            ];
        } else if (r->kind == K::Enum) {
            const std::vector<std::string> toks = SplitPipeTokens(r->tokens);
            FString tokLabel = valDisplay.IsEmpty() ? TEXT("Default") : valDisplay;
            std::string nextTok = toks.empty() ? std::string() : toks[0];
            for (size_t t = 0; t < toks.size(); ++t) {
                if (EqIgnoreCaseAscii(toks[t], valStr)) {
                    nextTok = toks[(t + 1) % toks.size()];
                    break;
                }
            }
            controls->AddSlot()
            .AutoWidth()
            [
                MakeActionButton(
                    tokLabel,
                    fRow, FLinearColor(0.16f, 0.25f, 0.38f, 0.95f), FLinearColor::White,
                    [keyStr, nextTok, hooks]() {
                        if (!nextTok.empty()) {
                            coop::command_sync::Submit(std::string("set ") + keyStr + " " + nextTok);
                            if (hooks.RefreshUi) hooks.RefreshUi();
                        }
                    }, 8.f, 3.f)
            ];
        } else if (r->kind == K::Int || r->kind == K::Float) {
            const bool isInt = (r->kind == K::Int);
            const double lo = r->lo;
            const double hi = r->hi;
            const double step = isInt
                ? std::max(1.0, std::floor((hi - lo) / 20.0))
                : ((hi > lo) ? std::max(0.05, (hi - lo) / 20.0) : 0.1);
            const double curNum = std::atof(valStr.c_str());

            controls->AddSlot()
            .AutoWidth()
            .Padding(0, 0, 4, 0)
            [
                MakeActionButton(
                    TEXT("-"), fRow, FLinearColor(0.20f, 0.24f, 0.32f, 0.95f), FLinearColor::White,
                    [keyStr, isInt, curNum, step, lo, hi, hooks]() {
                        double next = curNum - step;
                        if (hi > lo) next = std::clamp(next, lo, hi);
                        const std::string txt = isInt
                            ? std::to_string(static_cast<long>(std::llround(next)))
                            : FormatFloatClean(next);
                        coop::command_sync::Submit(std::string("set ") + keyStr + " " + txt);
                        if (hooks.RefreshUi) hooks.RefreshUi();
                    }, 8.f, 3.f)
            ];
            controls->AddSlot()
            .AutoWidth()
            .VAlign(VAlign_Center)
            .Padding(2, 0, 4, 0)
            [
                SNew(STextBlock)
                .Text(FText::FromString(valDisplay))
                .Font(fRow)
                .ColorAndOpacity(FLinearColor(0.92f, 0.96f, 1.0f, 1.0f))
            ];
            controls->AddSlot()
            .AutoWidth()
            [
                MakeActionButton(
                    TEXT("+"), fRow, FLinearColor(0.20f, 0.24f, 0.32f, 0.95f), FLinearColor::White,
                    [keyStr, isInt, curNum, step, lo, hi, hooks]() {
                        double next = curNum + step;
                        if (hi > lo) next = std::clamp(next, lo, hi);
                        const std::string txt = isInt
                            ? std::to_string(static_cast<long>(std::llround(next)))
                            : FormatFloatClean(next);
                        coop::command_sync::Submit(std::string("set ") + keyStr + " " + txt);
                        if (hooks.RefreshUi) hooks.RefreshUi();
                    }, 8.f, 3.f)
            ];
        } else {
            controls->AddSlot()
            .AutoWidth()
            .VAlign(VAlign_Center)
            [
                SNew(STextBlock)
                .Text(FText::FromString(valDisplay))
                .Font(fRow)
                .ColorAndOpacity(FLinearColor(0.84f, 0.89f, 0.95f, 1.0f))
            ];
        }

        controls->AddSlot()
        .AutoWidth()
        .Padding(6, 0, 0, 0)
        [
            MakeActionButton(
                TEXT("R"), fRow, FLinearColor(0.22f, 0.20f, 0.25f, 0.95f), FLinearColor(0.85f, 0.88f, 0.94f, 1.0f),
                [keyStr, hooks]() {
                    coop::command_sync::Submit(std::string("reset ") + keyStr);
                    if (hooks.RefreshUi) hooks.RefreshUi();
                }, 6.f, 3.f)
        ];

        box.AddSlot()
        .AutoHeight()
        .Padding(0, 2, 0, 2)
        [
            SNew(SBorder)
            .BorderImage(whiteBrush)
            .BorderBackgroundColor(FLinearColor(0.08f, 0.11f, 0.16f, 0.84f))
            .Padding(FMargin(8, 5))
            [
                SNew(SHorizontalBox)
                + SHorizontalBox::Slot()
                .FillWidth(1.0f)
                .VAlign(VAlign_Center)
                .Padding(0, 0, 8, 0)
                [
                    SNew(STextBlock)
                    .Text(FText::FromString(labelText))
                    .Font(fRow)
                    .AutoWrapText(true)
                    .ColorAndOpacity(FLinearColor(0.88f, 0.92f, 0.97f, 1.0f))
                ]
                + SHorizontalBox::Slot()
                .AutoWidth()
                .VAlign(VAlign_Center)
                [
                    controls
                ]
            ]
        ];
    }
}

bool TickSkinResolve(bool cosmeticsVisible) {
    if (!cosmeticsVisible) return false;
    auto countBlocked = []() {
        int n = 0;
        for (const coop::skins::SkinEntry& e : coop::skins::Entries(false)) {
            if (coop::skins::UsabilityOf(e.name) == coop::skins::Usable::No) ++n;
        }
        return n;
    };
    const int beforeNo = countBlocked();
    coop::skins::ResolvePending(2);
    const int afterNo = countBlocked();
    return afterNo != beforeNo;
}

}  // namespace ui::coop_touch_extras
