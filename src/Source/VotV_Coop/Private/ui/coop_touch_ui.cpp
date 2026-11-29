// ui/coop_touch_ui.cpp -- Native UE4 Slate touch overlay for Multivoid b292 on Android:
//   - Collapsible top-center COOP status pill (visible in Main Menu & In-Game)
//   - Live Master Server Browser (USA / EU slots via OpenSSL HTTPS, [DIRECT] vs [P2P] tags)
//   - Direct LAN IP:Port connect + saved host convenience
//   - Host Game panel (Listed on Master Direct vs Unlisted LAN, save slots / New Game, Phone IP)
//   - Active Session Roster, Ping & T-Chat tab
//   - Join Progress & EndReason error banners

#include "ui/coop_touch_ui.h"
#include "ui/coop_touch_extras.h"
#include "ui/coop_touch_hud.h"
#include "coop/commands/command_sync.h"
#include "coop/config/config.h"
#include "coop/config/config_registry.h"
#include "coop/dispatch/event_feed.h"
#include "coop/player/nameplate.h"
#include "coop/player/roster_ledger.h"
#include "coop/session/player_handshake.h"
#include "coop/text/utf8_codec.h"
#include "ue_wrap/engine/save_browser.h"
#include "ui/link_format.h"
#include "ui/multiplayer_menu.h"
#include "Framework/Application/SlateApplication.h"
#include "Widgets/Layout/SDPIScaler.h"
#include <algorithm>
#include <cstdio>

#include "Blueprint/UserWidget.h"
#include "Brushes/SlateColorBrush.h"
#include "Components/Button.h"
#include "Components/ButtonSlot.h"
#include "Components/PanelWidget.h"
#include "Components/TextBlock.h"
#include "Components/VerticalBox.h"
#include "Components/VerticalBoxSlot.h"
#include "Components/WidgetSwitcher.h"
#include "Containers/StringConv.h"
#include "Internationalization/Culture.h"
#include "Internationalization/Internationalization.h"
#include "Engine/Engine.h"
#include "Engine/GameViewportClient.h"
#include "Engine/World.h"
#include "GameFramework/PlayerController.h"
#include "MobileSettingsHook.h"
#include "Styling/CoreStyle.h"
#include "Styling/SlateTypes.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/UObjectIterator.h"
#include "UObject/UnrealType.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SEditableTextBox.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SScrollBox.h"
#include "Widgets/Layout/SWidgetSwitcher.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SOverlay.h"
#include "Widgets/Text/STextBlock.h"

#include "VotV_Mobile.h"

#include "coop/comms/chat_feed.h"
#include "coop/comms/chat_sync.h"
#include "coop/net/end_reason.h"
#include "coop/net/link_kind.h"
#include "coop/net/lobby_client.h"
#include "coop/net/upnp_mapper.h"
#include "coop/net/master_slots.h"
#include "coop/net/protocol.h"
#include "coop/player/roster.h"
#include "coop/session/host_mode.h"
#include "coop/session/join_progress.h"
#include "coop/session/session_manager.h"
#include "ue_wrap/core/game_thread.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/paths.h"
#include "ue_wrap/core/ue_bridge.h"
#include "ue_wrap/engine/engine_save.h"
#include "ue_wrap/engine/world_identity.h"
#include "ue_wrap/world/game_mode.h"

#include <cstdint>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

namespace ui::coop_touch_ui {
namespace {

std::string DetectLocalLanIp() {
    return coop::net::upnp_mapper::DetectLocalLanIp();
}

FString FromUtf8(const std::string& s) {
    if (s.empty()) return FString();
    FUTF8ToTCHAR Conv(s.data(), static_cast<int32>(s.size()));
    return FString(Conv.Length(), Conv.Get());
}

FString FromUtf8Z(const char* s) {
    if (!s || !*s) return FString();
    return FromUtf8(std::string(s));
}

std::string ToUtf8(const FString& s) {
    if (s.IsEmpty()) return {};
    FTCHARToUTF8 Conv(*s, s.Len());
    return std::string(Conv.Get(), static_cast<size_t>(Conv.Length()));
}

FText U8Text(const char* s) {
    return FText::FromString(FromUtf8Z(s));
}

FText StdText(const std::string& s) {
    return FText::FromString(FromUtf8(s));
}

bool IsCoopRussian() {
    if (!FInternationalization::IsAvailable()) return true;
    const FCulturePtr Lang = FInternationalization::Get().GetCurrentLanguage();
    return !Lang.IsValid() || Lang->GetName().StartsWith(TEXT("ru"));
}

const char* CoopU8(const char* RuUtf8, const char* EnUtf8) {
    return IsCoopRussian() ? RuUtf8 : EnUtf8;
}

FLinearColor VotvSrgb(uint8 r, uint8 g, uint8 b, uint8 a = 255) {
    return FLinearColor::FromSRGBColor(FColor(r, g, b, a));
}

constexpr const TCHAR* kTelegramUrl = TEXT("https://t.me/votv_android_ru");
constexpr const TCHAR* kBoostyUrl = TEXT("https://boosty.to/votv_android_port_ru");
constexpr const TCHAR* kKofiUrl = TEXT("https://ko-fi.com/votvandroidru");

// Official Multivoid / VotV palette (docs/votv-ui-style.md).
struct PaletteBrushes {
    FSlateColorBrush ScrimBg{FLinearColor(0.0f, 0.0f, 0.0f, 0.72f)};
    FSlateColorBrush PanelBg{VotvSrgb(0x1A, 0x1A, 0x1A)};
    FSlateColorBrush HeaderBg{VotvSrgb(0x14, 0x14, 0x14)};
    FSlateColorBrush RowBg{VotvSrgb(0x31, 0x31, 0x31)};
    FSlateColorBrush RowAltBg{VotvSrgb(0x28, 0x28, 0x28)};
    FSlateColorBrush CellBg{VotvSrgb(0x40, 0x40, 0x40)};
    FSlateColorBrush SelectedBg{VotvSrgb(0x40, 0x00, 0x40)};
    FSlateColorBrush DestructiveBg{VotvSrgb(0x40, 0x00, 0x00)};
    FSlateColorBrush BlackBg{VotvSrgb(0x00, 0x00, 0x00)};
    FSlateColorBrush ActiveGreenBg{VotvSrgb(0x14, 0x36, 0x1C)};
    FSlateColorBrush AmberBg{VotvSrgb(0x3D, 0x26, 0x06)};
    FSlateColorBrush TgBg{VotvSrgb(0x10, 0x26, 0x36)};
    FSlateColorBrush SupportBg{VotvSrgb(0x2B, 0x20, 0x0C)};

    FSlateColorBrush BorderGrey{VotvSrgb(0x64, 0x64, 0x64)};
    FSlateColorBrush BorderOrange{VotvSrgb(0xFF, 0x7C, 0x00)};
    FSlateColorBrush BorderGreen{VotvSrgb(0x9E, 0xEA, 0xB3)};
    FSlateColorBrush BorderAmber{VotvSrgb(0xFF, 0xBC, 0x00)};
    FSlateColorBrush BorderRed{VotvSrgb(0xFF, 0x00, 0x00)};
    FSlateColorBrush BorderDim{VotvSrgb(0x42, 0x42, 0x42)};
    FSlateColorBrush BorderTg{VotvSrgb(0x4E, 0xB8, 0xF0)};
    FSlateColorBrush BorderSupport{VotvSrgb(0xFF, 0xCC, 0x66)};
};

PaletteBrushes* GetBrushes() {
    static PaletteBrushes g_brushes;
    return &g_brushes;
}

struct SaveSlotOption {
    bool isCurrent = false;
    bool isNewGame = false;
    uint8_t newMode = 0;
    std::string label;
    std::string slotUtf8;
};

std::vector<SaveSlotOption> ScanHostSaveOptions(uint64_t* outRev = nullptr) {
    std::vector<SaveSlotOption> out;
    if (ue_wrap::world_identity::CurrentWorldKind() == ue_wrap::world_identity::WorldKind::Gameplay) {
        SaveSlotOption cur;
        cur.isCurrent = true;
        cur.label = "Текущий открытый мир (без перезагрузки)";
        cur.slotUtf8 = "__CURRENT__";
        out.push_back(std::move(cur));
    }
    {
        SaveSlotOption story;
        story.isNewGame = true;
        story.newMode = ue_wrap::game_mode::kStory;
        story.label = "Новая игра (Story / Сюжет)";
        out.push_back(std::move(story));
    }
    {
        SaveSlotOption sandbox;
        sandbox.isNewGame = true;
        sandbox.newMode = ue_wrap::game_mode::kSandbox;
        sandbox.label = "Новая игра (Sandbox / Песочница)";
        out.push_back(std::move(sandbox));
    }
    {
        SaveSlotOption inf;
        inf.isNewGame = true;
        inf.newMode = ue_wrap::game_mode::kInfinite;
        inf.label = "Новая игра (Infinite)";
        out.push_back(std::move(inf));
    }

    std::vector<ue_wrap::save_browser::SaveInfo> saves;
    const uint64_t rev = ue_wrap::save_browser::CopySaves(saves);
    if (outRev) *outRev = rev;
    for (const ue_wrap::save_browser::SaveInfo& sv : saves) {
        const std::string slotUtf8 = coop::text::ToUtf8(sv.slot);
        if (slotUtf8.empty()) continue;
        std::string disp = coop::text::ToUtf8(sv.displayName);
        if (disp.empty()) disp = slotUtf8;
        const std::string modeStr = !sv.modeLabel.empty()
            ? coop::text::ToUtf8(sv.modeLabel)
            : (ue_wrap::game_mode::IsValid(sv.mode) ? ue_wrap::game_mode::NameOrOrdinal(sv.mode) : std::string());

        SaveSlotOption opt;
        opt.isNewGame = false;
        opt.slotUtf8 = slotUtf8;
        opt.label = modeStr.empty() ? ("Слот: " + disp) : ("[" + modeStr + "] " + disp);
        if (sv.day > 0 || sv.points > 0) {
            opt.label += " (День " + std::to_string(sv.day) + ", " + std::to_string(sv.points) + " pts)";
        }
        if (sv.versionConflict) {
            opt.label += " [ДРУГАЯ ВЕРСИЯ]";
        }
        out.push_back(std::move(opt));
    }
    return out;
}

struct State {
    bool initialized = false;
    bool open = false;
    bool supportOpen = false;
    int activeTab = 0;  // 0=Browser, 1=Direct, 2=Host, 3=Session, 4=Settings
    HostCallbacks cb{};

    TWeakObjectPtr<UGameViewportClient> viewport;
    TSharedPtr<SOverlay> rootOverlay;
    TSharedPtr<SWidget> backdropWidget;
    TSharedPtr<SWidget> supportBackdropWidget;
    TSharedPtr<SWidget> badgeWidget;
    TSharedPtr<SWidget> tgBadgeWidget;
    TSharedPtr<SWidget> panelWidget;
    TSharedPtr<SWidget> supportModalWidget;
    TSharedPtr<SWidget> statusBannerWidget;
    TSharedPtr<SWidget> noticeModalWidget;

    TSharedPtr<SEditableTextBox> nickInput;
    TSharedPtr<SEditableTextBox> passwordInput;
    TSharedPtr<SEditableTextBox> directAddrInput;
    TSharedPtr<SEditableTextBox> hostNameInput;
    TSharedPtr<SEditableTextBox> hostPassInput;
    TSharedPtr<SEditableTextBox> chatInput;

    TSharedPtr<SHorizontalBox> masterTabsRow;
    TSharedPtr<SScrollBox> browserListBox;
    TSharedPtr<SVerticalBox> detailsBox;
    TSharedPtr<SScrollBox> hostSavesBox;
    TSharedPtr<SScrollBox> rosterListBox;
    TSharedPtr<SScrollBox> chatListBox;
    TSharedPtr<SHorizontalBox> sessionHostHeaderBox;
    TSharedPtr<SVerticalBox> extrasBox;

    std::string inlineFeedback;
    int hostReachMode = 0;  // 0=Онлайн P2P (Релей), 1=Онлайн DIRECT (UPnP), 2=Локалка (LAN)
    int hostMaxPlayers = 4;
    size_t selectedSaveIdx = 0;
    std::vector<SaveSlotOption> saveOptions;

    std::vector<coop::net::lobby::LobbyRow> cachedRows;
    std::string cachedMasterUrl;
    std::string selectedLobbyId;
    std::string directAddrText;
    uint64_t lastRowsGen = 0;
    uint32_t lastChatGen = 0;
    uint64_t lastChatNewestKey = 0;
    int lastChatCount = -1;
    uint64_t lastSaveRev = 0;
    int lastSelectedMasterIdx = -1;
    std::string localLanIp;
    uint64_t lastIpProbeMs = 0;
    uint64_t lastRosterRebuildMs = 0;
    uint64_t lastMenuPollMs = 0;
    uint64_t lastFontProbeMs = 0;
    int fontProbeAttempts = 0;
    bool autoRefreshedOnce = false;
    std::string lastConnectLobbyId;
    uint64_t lastConnectClickMs = 0;
    std::string lastHostHeaderFp;
    std::string lastRosterFp;
#if UE_BUILD_SHIPPING
    double prevFrameSec = 0.0;
    double emaFps = 0.0;
#endif
    bool lastNoticePending = false;
    bool pendingExtrasRebuild = false;
    bool needRescanSkins = false;
    bool lastExtrasHosting = false;

    // VotV native font & UMG menu injection state
    TWeakObjectPtr<const UObject> votvFontObject;
    bool builtWithVotvFont = false;
    TWeakObjectPtr<UUserWidget> hookedMainMenu;
    TWeakObjectPtr<UButton> mainMpBtn;
    bool lastMainMpBtnRussian = true;
    TWeakObjectPtr<UButton> mainSupportBtn;
    bool lastMainSupportBtnRussian = true;
    TWeakObjectPtr<UUserWidget> hookedPauseMenu;
    TWeakObjectPtr<UButton> pauseMpBtn;
    bool lastPauseMpBtnRussian = true;
    TWeakObjectPtr<UButton> pauseSupportBtn;
    bool lastPauseSupportBtnRussian = true;
    TWeakObjectPtr<UUserWidget> hookedVerMenu;
    TWeakObjectPtr<UTextBlock> mainVerTxt;
    std::string lastVerLine;
    bool lastVerOutdated = false;
    TStrongObjectPtr<UVotVMobileSettingsHook> mainMenuHook;
    TStrongObjectPtr<UVotVMobileSettingsHook> pauseMenuHook;
    TStrongObjectPtr<UVotVMobileSettingsHook> supportMenuHook;
};

State g_ui;

void RebuildMasterTabs();
void RebuildBrowserList();
void RebuildDetailsPane();
void RebuildSaveOptions(bool rescanDisk);
void RebuildRosterAndChat(bool forceRoster, bool forceChat = false);
void RebuildExtrasTab(bool rescanSkins);
void RebuildOverlayTree();
bool IsMainOrPauseRootVisible();

const FSlateColor kColWhite{VotvSrgb(0xFF, 0xFF, 0xFF)};
const FSlateColor kColOrange{VotvSrgb(0xFF, 0x7C, 0x00)};
const FSlateColor kColAmber{VotvSrgb(0xFF, 0xBC, 0x00)};
const FSlateColor kColYellow{VotvSrgb(0xFF, 0xFF, 0x00)};
const FSlateColor kColDim{VotvSrgb(0xA5, 0xA5, 0xA5)};
const FSlateColor kColOwn{VotvSrgb(0x9E, 0xEA, 0xB3)};
const FSlateColor kColBad{VotvSrgb(0xFF, 0x00, 0x00)};
const FSlateColor kColTg{VotvSrgb(0x6C, 0xCC, 0xFF)};
const FSlateColor kColSupport{VotvSrgb(0xFF, 0xCC, 0x66)};

FSlateFontInfo VotvFont(int32 Size, bool bBold = false) {
    if (g_ui.votvFontObject.IsValid()) {
        return FSlateFontInfo(g_ui.votvFontObject.Get(), Size);
    }
    return FCoreStyle::GetDefaultFontStyle(bBold ? "Bold" : "Regular", Size);
}

const FEditableTextBoxStyle* GetVotvEditableStyle() {
    static bool s_inited = false;
    static FEditableTextBoxStyle s_style;
    if (!s_inited) {
        s_inited = true;
        s_style = FCoreStyle::Get().GetWidgetStyle<FEditableTextBoxStyle>("NormalEditableTextBox");
        const PaletteBrushes* B = GetBrushes();
        s_style.SetBackgroundImageNormal(B->BlackBg);
        s_style.SetBackgroundImageHovered(B->BlackBg);
        s_style.SetBackgroundImageFocused(B->BlackBg);
        s_style.SetBackgroundImageReadOnly(B->BlackBg);
        s_style.SetForegroundColor(FSlateColor(FLinearColor::White));
        s_style.SetPadding(FMargin(8.f, 6.f));
    }
    return &s_style;
}

TSharedRef<SWidget> FramedBox(const FSlateBrush* borderBrush, const FSlateBrush* fillBrush,
                              FMargin innerPad, TSharedRef<SWidget> content) {
    return SNew(SBorder)
        .BorderImage(borderBrush)
        .Padding(FMargin(2.f))
        [
            SNew(SBorder)
            .BorderImage(fillBrush)
            .Padding(innerPad)
            [content]
        ];
}

std::string LastDirectPath() {
    const std::string dir = ue_wrap::bridge::WideToUtf8(ue_wrap::paths::ModDataDir());
    return dir.empty() ? std::string() : (dir + "/last_direct.txt");
}

void LoadLastDirectAddr() {
    std::ifstream f(LastDirectPath());
    if (!f) return;
    std::string line;
    std::getline(f, line);
    while (!line.empty() && (line.back() == '\r' || line.back() == '\n' || line.back() == ' ')) {
        line.pop_back();
    }
    g_ui.directAddrText = line;
}

void SaveLastDirectAddr(const std::string& addr) {
    g_ui.directAddrText = addr;
    std::ofstream f(LastDirectPath(), std::ios::trunc);
    if (f) f << addr << "\n";
}

bool HitTestPoint(float ScreenX, float ScreenY) {
    if (!g_ui.initialized || !g_ui.rootOverlay.IsValid()) return false;
    if (g_ui.open || g_ui.supportOpen) {
        return true;
    }
    const FVector2D Pos(ScreenX, ScreenY);
    if (!VotVMobileInputGuard::IsSettingsOrLayoutUiOpen() &&
        g_ui.badgeWidget.IsValid() && g_ui.badgeWidget->GetCachedGeometry().IsUnderLocation(Pos)) {
        return true;
    }
    if (!VotVMobileInputGuard::IsSettingsOrLayoutUiOpen() && IsMainOrPauseRootVisible() &&
        g_ui.tgBadgeWidget.IsValid() && g_ui.tgBadgeWidget->GetCachedGeometry().IsUnderLocation(Pos)) {
        return true;
    }
    if (coop::join_progress::Active() && g_ui.statusBannerWidget.IsValid() &&
        g_ui.statusBannerWidget->GetCachedGeometry().IsUnderLocation(Pos)) {
        return true;
    }
    if (coop::join_progress::NoticePending() && g_ui.noticeModalWidget.IsValid() &&
        g_ui.noticeModalWidget->GetCachedGeometry().IsUnderLocation(Pos)) {
        return true;
    }
    auto IsInjectedBtnUnder = [&Pos](const TWeakObjectPtr<UUserWidget>& Menu,
                                     const TWeakObjectPtr<UButton>& Btn) {
        if (!Menu.IsValid() || !Btn.IsValid()) return false;
        if (!Menu->IsInViewport() || !Menu->IsVisible() || !Btn->IsVisible()) return false;
        return Btn->GetCachedGeometry().IsUnderLocation(Pos);
    };
    if (IsInjectedBtnUnder(g_ui.hookedMainMenu, g_ui.mainMpBtn) ||
        IsInjectedBtnUnder(g_ui.hookedMainMenu, g_ui.mainSupportBtn) ||
        IsInjectedBtnUnder(g_ui.hookedPauseMenu, g_ui.pauseMpBtn) ||
        IsInjectedBtnUnder(g_ui.hookedPauseMenu, g_ui.pauseSupportBtn)) {
        return true;
    }
    return false;
}

bool IsRunningSafe() {
    return g_ui.cb.IsSessionRunning && g_ui.cb.IsSessionRunning();
}

bool IsHostSafe() {
    return g_ui.cb.IsHosting && g_ui.cb.IsHosting();
}

int ConnectedPeersSafe() {
    return g_ui.cb.ConnectedPeerCount ? g_ui.cb.ConnectedPeerCount() : 0;
}

FString BadgeLabel() {
    if (coop::join_progress::Active()) {
        return FromUtf8Z(CoopU8(u8"COOP: ПОДКЛЮЧЕНИЕ...", "COOP: CONNECTING..."));
    }
    const int unread = ui::coop_touch_hud::UnreadCount();
    const std::string suffix = (unread > 0) ? (" [+" + std::to_string(unread) + "]") : std::string();
    if (IsRunningSafe()) {
        const int peers = ConnectedPeersSafe();
        const std::string menuTag = CoopU8(u8" [МЕНЮ]", " [MENU]");
        const std::string label = (IsHostSafe()
            ? ("HOST: " + std::to_string(peers + 1) + menuTag)
            : ("COOP: " + std::to_string(peers + 1) + menuTag)) + suffix;
        return FromUtf8(label);
    }
    return FromUtf8(std::string(CoopU8(u8"МУЛЬТИПЛЕЕР", "MULTIPLAYER")) + suffix);
}

TSharedRef<SWidget> MakeVotvBtn(const char* label, const FSlateBrush* borderBrush,
                                const FSlateBrush* fillBrush, const FSlateColor& textColor,
                                TFunction<FReply()> onClick, float minWidth = 0.f,
                                int32 fontSize = 18, FMargin pad = FMargin(16.f, 10.f)) {
    TSharedRef<SButton> Btn = SNew(SButton)
        .ButtonStyle(&FCoreStyle::Get().GetWidgetStyle<FButtonStyle>("NoBorder"))
        .ContentPadding(pad)
        .OnClicked_Lambda([onClick]() { return onClick(); })
        [
            SNew(STextBlock)
            .Text(U8Text(label))
            .Font(VotvFont(fontSize, true))
            .ColorAndOpacity(textColor)
            .Justification(ETextJustify::Center)
            .ShadowOffset(FVector2D(1.5f, 1.5f))
            .ShadowColorAndOpacity(FLinearColor(0.f, 0.f, 0.f, 0.85f))
        ];

    TSharedRef<SWidget> Box = FramedBox(borderBrush, fillBrush, FMargin(0.f), Btn);
    if (minWidth > 0.f) {
        return SNew(SBox).MinDesiredWidth(minWidth)[Box];
    }
    return Box;
}

void ApplyNicknameFromBox() {
    if (!g_ui.nickInput.IsValid()) return;
    const std::string nick = ToUtf8(g_ui.nickInput->GetText().ToString());
    if (coop::session_manager::SetNickname(nick)) {
        const std::string cleanNick = coop::session_manager::Nickname();
        coop::config::SetValue(coop::config_registry::rows::net_nick, cleanNick.c_str());
        const std::wstring wnick = coop::text::FromUtf8Lossy(cleanNick.c_str());
        coop::player_handshake::SetLocalNickname(wnick);
        coop::event_feed::SetLocalNickname(wnick);
        g_ui.inlineFeedback = std::string(u8"Ник обновлён: ") + cleanNick;
    } else {
        g_ui.inlineFeedback = u8"Введите непустой ник";
    }
}

void ClearJoinPasswordBox() {
    if (g_ui.passwordInput.IsValid()) {
        g_ui.passwordInput->SetText(FText::GetEmpty());
    }
}

void ApplyPasswordToSessionManager() {
    if (g_ui.passwordInput.IsValid()) {
        coop::session_manager::SetJoinPassword(ToUtf8(g_ui.passwordInput->GetText().ToString()));
    }
}

const coop::net::lobby::LobbyRow* FindSelectedRow() {
    if (g_ui.cachedRows.empty()) return nullptr;
    for (const auto& r : g_ui.cachedRows) {
        if (r.lobbyId == g_ui.selectedLobbyId) return &r;
    }
    return nullptr;
}

void ConnectToLobbyRow(const coop::net::lobby::LobbyRow& rowCopy, const std::string& masterCopy) {
    if (coop::join_progress::Active()) {
        g_ui.inlineFeedback = u8"Подключение уже выполняется...";
        return;
    }
    const uint64_t nowMs = ue_wrap::bridge::MonotonicMs();
    if (!rowCopy.lobbyId.empty() && rowCopy.lobbyId == g_ui.lastConnectLobbyId &&
        g_ui.lastConnectClickMs != 0 && (nowMs - g_ui.lastConnectClickMs) < 1500ULL) {
        return;
    }
    const std::string ownId = coop::session_manager::OwnLobbyId();
    if (!ownId.empty() && rowCopy.lobbyId == ownId) {
        g_ui.inlineFeedback = u8"Нельзя подключиться к собственной сессии";
        return;
    }
    if (rowCopy.locked && g_ui.passwordInput.IsValid() &&
        ToUtf8(g_ui.passwordInput->GetText().ToString()).empty()) {
        g_ui.inlineFeedback = u8"Сервер защищён паролем [PASS] — введите пароль";
        return;
    }
    g_ui.lastConnectLobbyId = rowCopy.lobbyId;
    g_ui.lastConnectClickMs = nowMs;
    ApplyNicknameFromBox();
    ApplyPasswordToSessionManager();
    coop::net::Refusal refused{};
    const bool ok = coop::session_manager::JoinLobby(
        masterCopy, rowCopy.lobbyId, rowCopy.name,
        rowCopy.proto, rowCopy.game, rowCopy.gameBuild, &refused);
    ClearJoinPasswordBox();
    if (ok) {
        g_ui.inlineFeedback = std::string(u8"Подключение к ") + rowCopy.name + "...";
        SetOpen(false);
    } else {
        coop::session_manager::SetJoinPassword("");
        const auto& info = coop::net::Describe(refused.code);
        g_ui.inlineFeedback = std::string(info.id ? info.id : "ERR") + ": " +
            (refused.detail.empty() ? (info.text ? info.text : "busy") : refused.detail);
    }
}

void RebuildMasterTabs() {
    if (!g_ui.masterTabsRow.IsValid()) return;
    g_ui.masterTabsRow->ClearChildren();

    const auto slots = coop::net::master_slots::List();
    const int selIdx = coop::net::master_slots::SelectedIndex();
    g_ui.lastSelectedMasterIdx = selIdx;
    const PaletteBrushes* B = GetBrushes();

    for (size_t i = 0; i < slots.size(); ++i) {
        const int idx = static_cast<int>(i);
        const bool isSel = (idx == selIdx);
        const std::string lbl = slots[i].label + (isSel ? " *" : "");
        g_ui.masterTabsRow->AddSlot().AutoWidth().Padding(0.f, 0.f, 8.f, 0.f)
        [
            FramedBox(
                isSel ? &B->BorderOrange : &B->BorderGrey,
                isSel ? &B->SelectedBg : &B->RowBg,
                FMargin(0.f),
                SNew(SButton)
                .ButtonStyle(&FCoreStyle::Get().GetWidgetStyle<FButtonStyle>("NoBorder"))
                .ContentPadding(FMargin(18.f, 10.f))
                .OnClicked_Lambda([idx]() {
                    coop::net::master_slots::Select(idx);
                    RebuildMasterTabs();
                    coop::session_manager::Refresh();
                    g_ui.inlineFeedback = u8"Запрос списка серверов...";
                    return FReply::Handled();
                })
                [
                    SNew(STextBlock)
                    .Text(StdText(lbl))
                    .Font(VotvFont(17, true))
                    .ColorAndOpacity(isSel ? kColOrange : kColWhite)
                ]
            )
        ];
    }

    g_ui.masterTabsRow->AddSlot().FillWidth(1.0f);
    g_ui.masterTabsRow->AddSlot().AutoWidth()
    [
        MakeVotvBtn(u8"Обновить", &B->BorderOrange, &B->RowBg, kColOrange, []() {
            coop::session_manager::Refresh();
            g_ui.inlineFeedback = u8"Обновление списка серверов...";
            return FReply::Handled();
        }, 140.f, 17, FMargin(16.f, 10.f))
    ];
}

void RebuildDetailsPane() {
    if (!g_ui.detailsBox.IsValid()) return;
    g_ui.detailsBox->ClearChildren();

    const PaletteBrushes* B = GetBrushes();
    const coop::net::lobby::LobbyRow* row = FindSelectedRow();
    const std::string ownId = coop::session_manager::OwnLobbyId();

    auto AddKV = [thisSize = 15](TSharedPtr<SVerticalBox>& Box, const char* k, const std::string& v,
                                 const FSlateColor& col) {
        Box->AddSlot().AutoHeight().Padding(0.f, 3.f)
        [
            SNew(SHorizontalBox)
            + SHorizontalBox::Slot().AutoWidth().Padding(0.f, 0.f, 8.f, 0.f)
            [
                SNew(STextBlock)
                .Text(U8Text(k))
                .Font(VotvFont(thisSize))
                .ColorAndOpacity(kColDim)
            ]
            + SHorizontalBox::Slot().FillWidth(1.0f)
            [
                SNew(STextBlock)
                .Text(StdText(v))
                .Font(VotvFont(thisSize, true))
                .ColorAndOpacity(col)
                .AutoWrapText(true)
            ]
        ];
    };

    if (!row) {
        g_ui.detailsBox->AddSlot().AutoHeight().Padding(4.f)
        [
            SNew(STextBlock)
            .Text(U8Text(u8"Выберите сервер в списке слева, чтобы увидеть подробности и войти."))
            .Font(VotvFont(15))
            .ColorAndOpacity(kColDim)
            .AutoWrapText(true)
        ];
        return;
    }

    const bool isOwn = (!ownId.empty() && row->lobbyId == ownId);
    const bool protoOk = (row->proto <= 0 || row->proto == coop::net::kProtocolVersion);
    std::string verStr = !row->version.empty() ? row->version : (!row->game.empty() ? row->game : "0.9.0n");
    if (row->proto > 0) verStr += " (p" + std::to_string(row->proto) + ")";

    g_ui.detailsBox->AddSlot().AutoHeight().Padding(0.f, 0.f, 0.f, 6.f)
    [
        SNew(STextBlock)
        .Text(StdText(row->name.empty() ? std::string("Unnamed") : row->name))
        .Font(VotvFont(18, true))
        .ColorAndOpacity(isOwn ? kColOwn : kColOrange)
        .AutoWrapText(true)
    ];

    AddKV(g_ui.detailsBox, u8"Мир:", row->world.empty() ? "-" : row->world, kColWhite);
    AddKV(g_ui.detailsBox, u8"Игроки:",
          std::to_string(row->playersCur) + " / " + std::to_string(row->playersMax), kColAmber);
    AddKV(g_ui.detailsBox, u8"Сборка:", verStr, protoOk ? kColWhite : kColBad);
    AddKV(g_ui.detailsBox, u8"Пароль:", row->locked ? u8"Требуется" : u8"Открыт",
          row->locked ? kColAmber : kColOwn);
    AddKV(g_ui.detailsBox, u8"Канал:",
          row->direct ? u8"DIRECT (UDP) — поддерживается" : u8"P2P / ICE (Релей) — поддерживается",
          kColOwn);
    if (isOwn) {
        AddKV(g_ui.detailsBox, u8"Статус:", u8"Ваш запущенный сервер", kColOwn);
    }
}

void RebuildBrowserList() {
    if (!g_ui.browserListBox.IsValid()) return;
    g_ui.browserListBox->ClearChildren();

    const PaletteBrushes* B = GetBrushes();

    if (g_ui.cachedRows.empty()) {
        g_ui.browserListBox->AddSlot().Padding(14.f)
        [
            SNew(STextBlock)
            .Text(U8Text(u8"Нет активных серверов или список ещё загружается.\nНажмите «Обновить» или переключите мастер (USA / EU)."))
            .Font(VotvFont(16))
            .ColorAndOpacity(kColDim)
            .AutoWrapText(true)
        ];
        RebuildDetailsPane();
        return;
    }

    if (!FindSelectedRow()) {
        g_ui.selectedLobbyId = g_ui.cachedRows[0].lobbyId;
        for (const auto& r : g_ui.cachedRows) {
            if (r.proto <= 0 || r.proto == coop::net::kProtocolVersion) {
                g_ui.selectedLobbyId = r.lobbyId;
                break;
            }
        }
    }

    const std::string ownId = coop::session_manager::OwnLobbyId();
    for (size_t i = 0; i < g_ui.cachedRows.size(); ++i) {
        const auto& row = g_ui.cachedRows[i];
        const bool isOwn = (!ownId.empty() && row.lobbyId == ownId);
        const bool isSel = (row.lobbyId == g_ui.selectedLobbyId);
        const bool protoOk = (row.proto <= 0 || row.proto == coop::net::kProtocolVersion);

        std::string tags = row.direct ? "[DIRECT] " : "[P2P] ";
        if (row.locked) tags += "[PASS] ";
        if (isOwn) tags += "[ВАШ] ";

        const std::string line1 = tags + (row.name.empty() ? std::string("Unnamed") : row.name);
        std::string verStr = !row.version.empty() ? row.version : (!row.game.empty() ? row.game : "0.9.0n");
        if (row.proto > 0) verStr += " p" + std::to_string(row.proto);
        const std::string line2 =
            u8"Мир: " + (row.world.empty() ? std::string("-") : row.world) +
            u8"  |  Игроки: " + std::to_string(row.playersCur) + "/" + std::to_string(row.playersMax) +
            "  |  " + verStr;

        const bool even = (i % 2 == 0);
        const coop::net::lobby::LobbyRow rowCopy = row;
        const std::string masterCopy = g_ui.cachedMasterUrl;
        const FSlateBrush* rowFill = isSel ? &B->SelectedBg : (even ? &B->RowBg : &B->RowAltBg);
        const FSlateBrush* rowBorder = isSel ? &B->BorderOrange : &B->BorderGrey;

        g_ui.browserListBox->AddSlot().Padding(0.f, 0.f, 0.f, 6.f)
        [
            FramedBox(
                rowBorder, rowFill, FMargin(0.f),
                SNew(SHorizontalBox)
                + SHorizontalBox::Slot().FillWidth(1.0f).VAlign(VAlign_Center)
                [
                    SNew(SButton)
                    .ButtonStyle(&FCoreStyle::Get().GetWidgetStyle<FButtonStyle>("NoBorder"))
                    .ContentPadding(FMargin(14.f, 11.f))
                    .OnClicked_Lambda([id = row.lobbyId]() {
                        g_ui.selectedLobbyId = id;
                        RebuildBrowserList();
                        RebuildDetailsPane();
                        return FReply::Handled();
                    })
                    [
                        SNew(SVerticalBox)
                        + SVerticalBox::Slot().AutoHeight()
                        [
                            SNew(STextBlock)
                            .Text(StdText(line1))
                            .Font(VotvFont(17, true))
                            .ColorAndOpacity(isOwn ? kColOwn : (protoOk ? kColOwn : kColBad))
                        ]
                        + SVerticalBox::Slot().AutoHeight().Padding(0.f, 4.f, 0.f, 0.f)
                        [
                            SNew(STextBlock)
                            .Text(StdText(line2))
                            .Font(VotvFont(14))
                            .ColorAndOpacity(protoOk ? kColDim : kColBad)
                        ]
                    ]
                ]
                + SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(8.f, 6.f, 10.f, 6.f)
                [
                    MakeVotvBtn(
                        isOwn ? u8"Ваш" : u8"Войти",
                        protoOk ? &B->BorderGreen : &B->BorderAmber,
                        protoOk ? &B->ActiveGreenBg : &B->CellBg,
                        protoOk ? kColOwn : kColAmber,
                        [rowCopy, masterCopy]() {
                            g_ui.selectedLobbyId = rowCopy.lobbyId;
                            ConnectToLobbyRow(rowCopy, masterCopy);
                            return FReply::Handled();
                        }, 106.f, 16, FMargin(14.f, 9.f))
                ]
            )
        ];
    }

    RebuildDetailsPane();
}

ui::coop_touch_extras::Hooks MakeExtrasHooks() {
    ui::coop_touch_extras::Hooks h;
    h.Notify = [](const FString& msg) {
        g_ui.inlineFeedback = ToUtf8(msg);
    };
    h.RefreshUi = []() {
        g_ui.pendingExtrasRebuild = true;
    };
    h.FontOfSize = [](int sz) {
        return VotvFont(sz, false);
    };
    return h;
}

void RebuildExtrasTab(bool rescanSkins) {
    if (!g_ui.extrasBox.IsValid()) return;
    g_ui.extrasBox->ClearChildren();

    const ui::coop_touch_extras::Hooks hooks = MakeExtrasHooks();
    const bool isHosting = IsRunningSafe() && IsHostSafe();
    g_ui.lastExtrasHosting = isHosting;
    ui::coop_touch_extras::AppendCosmeticsSection(*g_ui.extrasBox, rescanSkins, hooks);
    if (isHosting) {
        ui::coop_touch_extras::AppendBanListSection(*g_ui.extrasBox, hooks);
        ui::coop_touch_extras::AppendServerSettingsSection(*g_ui.extrasBox, true, hooks);
    } else {
        g_ui.extrasBox->AddSlot().AutoHeight().Padding(0.f, 12.f, 0.f, 4.f)
        [
            SNew(STextBlock)
            .Text(U8Text(u8"Настройки сервера и бан-лист доступны только хосту запущенной сессии."))
            .Font(VotvFont(14))
            .ColorAndOpacity(kColDim)
            .AutoWrapText(true)
        ];
    }
}

void SubmitChatOrCommand() {
    if (!g_ui.chatInput.IsValid()) return;
    std::string msg = ToUtf8(g_ui.chatInput->GetText().ToString());
    while (!msg.empty() && (msg.front() == ' ' || msg.front() == '\t')) msg.erase(msg.begin());
    while (!msg.empty() && (msg.back() == ' ' || msg.back() == '\t')) msg.pop_back();
    g_ui.chatInput->SetText(FText::GetEmpty());
    if (FSlateApplication::IsInitialized()) {
        FSlateApplication::Get().ClearKeyboardFocus(EFocusCause::SetDirectly);
    }
    if (msg.empty()) return;
    if (msg[0] == '/') {
        coop::command_sync::Submit(msg.substr(1));
    } else {
        coop::chat_sync::QueueSend(msg);
    }
}

void RebuildSaveOptions(bool rescanDisk) {
    if (rescanDisk) {
        ue_wrap::save_browser::RefreshAsync();
    }
    if (rescanDisk || g_ui.saveOptions.empty()) {
        uint64_t rev = 0;
        g_ui.saveOptions = ScanHostSaveOptions(&rev);
        g_ui.lastSaveRev = rev;
        if (g_ui.selectedSaveIdx >= g_ui.saveOptions.size()) {
            g_ui.selectedSaveIdx = 0;
        }
    }
    if (!g_ui.hostSavesBox.IsValid()) return;
    g_ui.hostSavesBox->ClearChildren();

    const PaletteBrushes* B = GetBrushes();
    const std::string browserSt = ue_wrap::save_browser::Status();
    if (!browserSt.empty()) {
        g_ui.hostSavesBox->AddSlot().Padding(4.f, 2.f, 4.f, 6.f)
        [
            SNew(STextBlock)
            .Text(StdText(browserSt))
            .Font(VotvFont(14))
            .ColorAndOpacity(kColDim)
        ];
    }

    for (size_t i = 0; i < g_ui.saveOptions.size(); ++i) {
        const bool sel = (i == g_ui.selectedSaveIdx);
        const std::string lbl = (sel ? "> " : "  ") + g_ui.saveOptions[i].label;
        g_ui.hostSavesBox->AddSlot().Padding(0.f, 0.f, 0.f, 5.f)
        [
            FramedBox(
                sel ? &B->BorderOrange : &B->BorderDim,
                sel ? &B->SelectedBg : &B->RowBg,
                FMargin(0.f),
                SNew(SButton)
                .ButtonStyle(&FCoreStyle::Get().GetWidgetStyle<FButtonStyle>("NoBorder"))
                .ContentPadding(FMargin(14.f, 11.f))
                .OnClicked_Lambda([i]() {
                    g_ui.selectedSaveIdx = i;
                    RebuildSaveOptions(false);
                    return FReply::Handled();
                })
                [
                    SNew(STextBlock)
                    .Text(StdText(lbl))
                    .Font(VotvFont(16, sel))
                    .ColorAndOpacity(sel ? kColOrange : kColWhite)
                ]
            )
        ];
    }
}

void RebuildRosterAndChat(bool forceRoster, bool forceChat) {
    const PaletteBrushes* B = GetBrushes();

    if (forceRoster && g_ui.sessionHostHeaderBox.IsValid()) {
        const bool hostingHeader = IsRunningSafe() && IsHostSafe();
        std::string hostHeaderFp = hostingHeader ? "1|" : "0|";
        if (hostingHeader) {
            hostHeaderFp += coop::session_manager::ListedState() ? "1|" : "0|";
            hostHeaderFp += ToUtf8(ui::coop_touch_extras::FormatUpnpLine());
        }
        if (hostHeaderFp != g_ui.lastHostHeaderFp) {
            g_ui.lastHostHeaderFp = std::move(hostHeaderFp);
            g_ui.sessionHostHeaderBox->ClearChildren();
            if (hostingHeader) {
                g_ui.sessionHostHeaderBox->AddSlot().FillWidth(1.0f)
                [
                    ui::coop_touch_extras::BuildHostHeaderControls(MakeExtrasHooks())
                ];
            }
        }
    }

    if (forceRoster && g_ui.rosterListBox.IsValid()) {
        coop::roster::Snapshot rs;
        coop::roster::GetSnapshot(rs);
        const bool hostingNow = IsRunningSafe() && IsHostSafe();
        std::string rosterFp = std::to_string(rs.count) + "|" + (hostingNow ? "1" : "0");
        for (int i = 0; i < rs.count; ++i) {
            const auto& r = rs.rows[i];
            rosterFp += "|" + std::to_string(r.slot) + "#" + std::to_string(r.playerNo) + ":" +
                        std::string(r.nick) + ":" + (r.isHost ? "H" : "") + (r.isLocal ? "L" : "") +
                        ":" + std::to_string(static_cast<int>(r.linkKind)) + ":" + std::to_string(r.ping);
        }
        if (rosterFp != g_ui.lastRosterFp) {
            g_ui.lastRosterFp = std::move(rosterFp);
            g_ui.rosterListBox->ClearChildren();
            if (rs.count == 0) {
                g_ui.rosterListBox->AddSlot().Padding(10.f)
                [
                    SNew(STextBlock)
                    .Text(U8Text(u8"Нет активного подключения"))
                    .Font(VotvFont(15))
                    .ColorAndOpacity(kColDim)
                ];
            } else {
                const ui::coop_touch_extras::Hooks hooks = MakeExtrasHooks();
                for (int i = 0; i < rs.count; ++i) {
                    const auto& r = rs.rows[i];
                    char pingBuf[24] = {};
                    ui::link_format::FormatPing(r.ping, r.linkKind, pingBuf, sizeof(pingBuf));
                    const char* linkLbl = ui::link_format::LinkLabel(r.linkKind);
                    const std::string line = "#" + std::to_string(r.playerNo) + " " +
                        std::string(r.nick) +
                        (r.isHost ? " [HOST]" : "") +
                        (r.isLocal ? u8" [ВЫ]" : "") +
                        "  |  " + std::string(linkLbl ? linkLbl : "") + " " + std::string(pingBuf);
                    g_ui.rosterListBox->AddSlot().Padding(0.f, 0.f, 0.f, 4.f)
                    [
                        FramedBox(
                            r.isHost ? &B->BorderOrange : &B->BorderDim,
                            (i % 2 == 0) ? &B->RowBg : &B->RowAltBg,
                            FMargin(10.f, 7.f),
                            SNew(SHorizontalBox)
                            + SHorizontalBox::Slot().FillWidth(1.0f).VAlign(VAlign_Center)
                            [
                                SNew(STextBlock)
                                .Text(StdText(line))
                                .Font(VotvFont(15, r.isHost || r.isLocal))
                                .ColorAndOpacity(r.isHost ? kColAmber : kColWhite)
                                .AutoWrapText(true)
                            ]
                            + SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
                            [
                                (hostingNow && !r.isHost && !r.isLocal)
                                    ? ui::coop_touch_extras::BuildPeerModerationButtons(r.slot, hooks)
                                    : StaticCastSharedRef<SWidget>(SNew(SBox))
                            ]
                        )
                    ];
                }
            }
        }
    }

    if (g_ui.chatListBox.IsValid()) {
        coop::chat_feed::Snapshot snap;
        uint32_t gen = g_ui.lastChatGen;
        const bool snapshotNewer = coop::chat_feed::GetSnapshotIfNewer(snap, gen);
        if (snapshotNewer) {
            g_ui.lastChatGen = gen;
        }
        uint64_t newestKey = (snapshotNewer && snap.count > 0)
            ? snap.lines[snap.count - 1].key : g_ui.lastChatNewestKey;
        const bool contentChanged = snapshotNewer &&
            (newestKey != g_ui.lastChatNewestKey || snap.count != g_ui.lastChatCount);

        if (contentChanged || forceChat) {
            if (!snapshotNewer) {
                uint32_t tmpGen = 0;
                coop::chat_feed::GetSnapshotIfNewer(snap, tmpGen);
                newestKey = (snap.count > 0) ? snap.lines[snap.count - 1].key : 0;
            }
            const bool shouldScroll = (newestKey != g_ui.lastChatNewestKey) || forceChat;
            g_ui.lastChatNewestKey = newestKey;
            g_ui.lastChatCount = snap.count;
            g_ui.chatListBox->ClearChildren();
            if (snap.count == 0) {
                g_ui.chatListBox->AddSlot().Padding(8.f)
                [
                    SNew(STextBlock)
                    .Text(U8Text(u8"Чат пуст. Сообщения появятся здесь."))
                    .Font(VotvFont(15))
                    .ColorAndOpacity(kColDim)
                ];
            } else {
                for (int i = 0; i < snap.count; ++i) {
                    const FSlateColor col = snap.lines[i].action
                        ? FSlateColor(FLinearColor(0.70f, 0.86f, 0.98f, 1.0f))
                        : kColWhite;
                    g_ui.chatListBox->AddSlot().Padding(4.f, 3.f)
                    [
                        SNew(STextBlock)
                        .Text(StdText(std::string(snap.lines[i].text)))
                        .Font(VotvFont(16))
                        .ColorAndOpacity(col)
                        .AutoWrapText(true)
                    ];
                }
            }
            if (shouldScroll) {
                g_ui.chatListBox->ScrollToEnd();
            }
        }
    }
}

TSharedRef<SWidget> BuildBrowserTab() {
    const PaletteBrushes* B = GetBrushes();

    return SNew(SVerticalBox)
    + SVerticalBox::Slot().AutoHeight().Padding(0.f, 0.f, 0.f, 8.f)
    [
        SAssignNew(g_ui.masterTabsRow, SHorizontalBox)
    ]
    + SVerticalBox::Slot().FillHeight(1.0f)
    [
        SNew(SHorizontalBox)
        + SHorizontalBox::Slot().FillWidth(0.60f)
        [
            FramedBox(
                &B->BorderGrey, &B->BlackBg, FMargin(6.f),
                SAssignNew(g_ui.browserListBox, SScrollBox)
            )
        ]
        + SHorizontalBox::Slot().FillWidth(0.40f).Padding(10.f, 0.f, 0.f, 0.f)
        [
            SNew(SVerticalBox)
            + SVerticalBox::Slot().FillHeight(0.60f).Padding(0.f, 0.f, 0.f, 8.f)
            [
                FramedBox(
                    &B->BorderGrey, &B->PanelBg, FMargin(10.f),
                    SNew(SVerticalBox)
                    + SVerticalBox::Slot().AutoHeight().Padding(0.f, 0.f, 0.f, 6.f)
                    [
                        SNew(STextBlock)
                        .Text(U8Text(u8"Детали сервера"))
                        .Font(VotvFont(17, true))
                        .ColorAndOpacity(kColOrange)
                    ]
                    + SVerticalBox::Slot().FillHeight(1.0f)
                    [
                        FramedBox(
                            &B->BorderDim, &B->BlackBg, FMargin(10.f),
                            SAssignNew(g_ui.detailsBox, SVerticalBox)
                        )
                    ]
                )
            ]
            + SVerticalBox::Slot().FillHeight(0.40f)
            [
                FramedBox(
                    &B->BorderGrey, &B->PanelBg, FMargin(10.f),
                    SNew(SVerticalBox)
                    + SVerticalBox::Slot().AutoHeight().Padding(0.f, 0.f, 0.f, 6.f)
                    [
                        SNew(STextBlock)
                        .Text(U8Text(u8"Состояние сети"))
                        .Font(VotvFont(17, true))
                        .ColorAndOpacity(kColOrange)
                    ]
                    + SVerticalBox::Slot().FillHeight(1.0f)
                    [
                        FramedBox(
                            &B->BorderDim, &B->BlackBg, FMargin(10.f),
                            SNew(STextBlock)
                            .Font(VotvFont(15))
                            .ColorAndOpacity(kColWhite)
                            .AutoWrapText(true)
                            .Text_Lambda([]() {
                                const std::string st = coop::session_manager::Status() +
                                    u8"\nНик: " + coop::session_manager::Nickname() +
                                    u8"\nСерверов: " + std::to_string(g_ui.cachedRows.size());
                                return StdText(st);
                            })
                        )
                    ]
                )
            ]
        ]
    ];
}

TSharedRef<SWidget> BuildDirectTab() {
    const PaletteBrushes* B = GetBrushes();

    return FramedBox(
        &B->BorderGrey, &B->PanelBg, FMargin(18.f),
        SNew(SVerticalBox)
        + SVerticalBox::Slot().AutoHeight().Padding(0.f, 0.f, 0.f, 8.f)
        [
            SNew(STextBlock)
            .Text(U8Text(u8"Прямое подключение по IP:Порт (локальная Wi-Fi сеть или внешний IP)"))
            .Font(VotvFont(18, true))
            .ColorAndOpacity(kColOrange)
            .AutoWrapText(true)
        ]
        + SVerticalBox::Slot().AutoHeight().Padding(0.f, 6.f)
        [
            FramedBox(
                &B->BorderGrey, &B->BlackBg, FMargin(6.f),
                SAssignNew(g_ui.directAddrInput, SEditableTextBox)
                .Style(GetVotvEditableStyle())
                .Font(VotvFont(19, true))
                .Text(StdText(g_ui.directAddrText))
                .HintText(U8Text("192.168.0.105:47621"))
                .OnTextCommitted_Lambda([](const FText& /*T*/, ETextCommit::Type CommitType) {
                    if (CommitType == ETextCommit::OnEnter && FSlateApplication::IsInitialized()) {
                        FSlateApplication::Get().ClearKeyboardFocus(EFocusCause::SetDirectly);
                    }
                })
            )
        ]
        + SVerticalBox::Slot().AutoHeight().Padding(0.f, 12.f)
        [
            SNew(SHorizontalBox)
            + SHorizontalBox::Slot().AutoWidth().Padding(0.f, 0.f, 12.f, 0.f)
            [
                MakeVotvBtn(u8"Подключиться по IP", &B->BorderGreen, &B->ActiveGreenBg, kColOwn, []() {
                    ApplyNicknameFromBox();
                    ApplyPasswordToSessionManager();
                    const std::string rawAddr = g_ui.directAddrInput.IsValid()
                        ? ToUtf8(g_ui.directAddrInput->GetText().ToString()) : std::string();
                    SaveLastDirectAddr(rawAddr);
                    coop::net::Refusal refused{};
                    const bool ok = coop::session_manager::ConnectDirect(rawAddr, &refused);
                    ClearJoinPasswordBox();
                    coop::session_manager::SetJoinPassword("");
                    if (ok) {
                        g_ui.inlineFeedback = std::string(u8"Подключение к ") + rawAddr + "...";
                        SetOpen(false);
                    } else {
                        const auto& info = coop::net::Describe(refused.code);
                        g_ui.inlineFeedback = refused.detail.empty()
                            ? std::string(info.text ? info.text : "Bad address")
                            : refused.detail;
                    }
                    return FReply::Handled();
                }, 240.f, 18, FMargin(20.f, 12.f))
            ]
            + SHorizontalBox::Slot().AutoWidth()
            [
                MakeVotvBtn(u8"Отключиться", &B->BorderRed, &B->DestructiveBg, kColWhite, []() {
                    if (g_ui.cb.RequestStopSession) g_ui.cb.RequestStopSession();
                    g_ui.inlineFeedback = u8"Сессия остановлена";
                    return FReply::Handled();
                }, 170.f, 18, FMargin(18.f, 12.f))
            ]
        ]
        + SVerticalBox::Slot().FillHeight(1.0f).Padding(0.f, 14.f, 0.f, 0.f)
        [
            FramedBox(
                &B->BorderDim, &B->BlackBg, FMargin(14.f),
                SNew(STextBlock)
                .Text_Lambda([]() {
                    const std::string hint =
                        std::string(u8"Как подключить телефон к ПК:\n") +
                        u8"1. На ПК запустите VotV (Multivoid b292), откройте сервер.\n" +
                        u8"2. Введите локальный IPv4 адрес ПК (порт по умолчанию 47621) и нажмите «Подключиться по IP».\n" +
                        u8"3. Если сервер под паролем — заполните поле «Пароль входа» вверху.\n\n" +
                        u8"Для подключения с ПК на этот телефон используйте адрес телефона: " +
                        g_ui.localLanIp + ":" + std::to_string(coop::net::kDefaultPort);
                    return StdText(hint);
                })
                .Font(VotvFont(16))
                .ColorAndOpacity(kColDim)
                .AutoWrapText(true)
            )
        ]
    );
}

TSharedRef<SWidget> BuildHostTab() {
    const PaletteBrushes* B = GetBrushes();

    return SNew(SVerticalBox)
    + SVerticalBox::Slot().AutoHeight().Padding(0.f, 0.f, 0.f, 8.f)
    [
        FramedBox(
            &B->BorderGrey, &B->PanelBg, FMargin(10.f),
            SNew(SHorizontalBox)
            + SHorizontalBox::Slot().FillWidth(0.44f).Padding(0.f, 0.f, 10.f, 0.f)
            [
                SNew(SVerticalBox)
                + SVerticalBox::Slot().AutoHeight().Padding(0.f, 0.f, 0.f, 4.f)
                [
                    SNew(STextBlock).Text(U8Text(u8"Название сервера:")).Font(VotvFont(15)).ColorAndOpacity(kColDim)
                ]
                + SVerticalBox::Slot().AutoHeight()
                [
                    FramedBox(&B->BorderGrey, &B->BlackBg, FMargin(4.f),
                        SAssignNew(g_ui.hostNameInput, SEditableTextBox)
                        .Style(GetVotvEditableStyle())
                        .Text(U8Text("Android VotV"))
                        .Font(VotvFont(17))
                    )
                ]
            ]
            + SHorizontalBox::Slot().FillWidth(0.24f).Padding(0.f, 0.f, 10.f, 0.f)
            [
                SNew(SVerticalBox)
                + SVerticalBox::Slot().AutoHeight().Padding(0.f, 0.f, 0.f, 4.f)
                [
                    SNew(STextBlock).Text(U8Text(u8"Пароль (опц.):")).Font(VotvFont(15)).ColorAndOpacity(kColDim)
                ]
                + SVerticalBox::Slot().AutoHeight()
                [
                    FramedBox(&B->BorderGrey, &B->BlackBg, FMargin(4.f),
                        SAssignNew(g_ui.hostPassInput, SEditableTextBox)
                        .Style(GetVotvEditableStyle())
                        .IsPassword(true)
                        .HintText(U8Text(u8"без пароля"))
                        .Font(VotvFont(17))
                    )
                ]
            ]
            + SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Bottom).Padding(0.f, 0.f, 8.f, 0.f)
            [
                FramedBox(
                    &B->BorderOrange, &B->RowBg, FMargin(0.f),
                    SNew(SButton)
                    .ButtonStyle(&FCoreStyle::Get().GetWidgetStyle<FButtonStyle>("NoBorder"))
                    .ContentPadding(FMargin(14.f, 10.f))
                    .OnClicked_Lambda([]() {
                        if (g_ui.hostMaxPlayers == 2) g_ui.hostMaxPlayers = 4;
                        else if (g_ui.hostMaxPlayers == 4) g_ui.hostMaxPlayers = 8;
                        else g_ui.hostMaxPlayers = 2;
                        return FReply::Handled();
                    })
                    [
                        SNew(STextBlock)
                        .Font(VotvFont(16, true))
                        .ColorAndOpacity(kColAmber)
                        .Text_Lambda([]() {
                            return StdText(u8"Мест: " + std::to_string(g_ui.hostMaxPlayers));
                        })
                    ]
                )
            ]
            + SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Bottom)
            [
                FramedBox(
                    &B->BorderGrey, &B->RowBg, FMargin(0.f),
                    SNew(SButton)
                    .ButtonStyle(&FCoreStyle::Get().GetWidgetStyle<FButtonStyle>("NoBorder"))
                    .ContentPadding(FMargin(14.f, 10.f))
                    .OnClicked_Lambda([]() {
                        g_ui.hostReachMode = (g_ui.hostReachMode + 1) % 3;
                        return FReply::Handled();
                    })
                    [
                        SNew(STextBlock)
                        .Font(VotvFont(16, true))
                        .ColorAndOpacity_Lambda([]() {
                            if (g_ui.hostReachMode == 0) return kColOwn;
                            if (g_ui.hostReachMode == 1) return kColAmber;
                            return kColWhite;
                        })
                        .Text_Lambda([]() {
                            if (g_ui.hostReachMode == 0) return U8Text(u8"Режим: Онлайн P2P");
                            if (g_ui.hostReachMode == 1) return U8Text(u8"Режим: Онлайн DIRECT");
                            return U8Text(u8"Режим: Локалка (LAN)");
                        })
                    ]
                )
            ]
        )
    ]
    + SVerticalBox::Slot().AutoHeight().Padding(0.f, 2.f, 0.f, 6.f)
    [
        SNew(SHorizontalBox)
        + SHorizontalBox::Slot().FillWidth(1.0f).VAlign(VAlign_Center)
        [
            SNew(STextBlock)
            .Text(U8Text(u8"Выбор мира / сохранения для хоста:"))
            .Font(VotvFont(17, true))
            .ColorAndOpacity(kColOrange)
        ]
        + SHorizontalBox::Slot().AutoWidth()
        [
            MakeVotvBtn(u8"Обновить слоты", &B->BorderGrey, &B->RowBg, kColWhite, []() {
                RebuildSaveOptions(true);
                return FReply::Handled();
            }, 160.f, 16, FMargin(14.f, 8.f))
        ]
    ]
    + SVerticalBox::Slot().FillHeight(1.0f).Padding(0.f, 0.f, 0.f, 8.f)
    [
        FramedBox(&B->BorderGrey, &B->BlackBg, FMargin(6.f),
            SAssignNew(g_ui.hostSavesBox, SScrollBox)
        )
    ]
    + SVerticalBox::Slot().AutoHeight()
    [
        SNew(SHorizontalBox)
        + SHorizontalBox::Slot().AutoWidth().Padding(0.f, 0.f, 10.f, 0.f)
        [
            MakeVotvBtn(u8"Запустить сервер", &B->BorderGreen, &B->ActiveGreenBg, kColOwn, []() {
                if (IsRunningSafe()) {
                    g_ui.inlineFeedback = u8"Сначала остановите текущую сессию";
                    return FReply::Handled();
                }
                if (g_ui.selectedSaveIdx >= g_ui.saveOptions.size()) {
                    RebuildSaveOptions(true);
                }
                if (g_ui.saveOptions.empty()) return FReply::Handled();
                ApplyNicknameFromBox();
                const auto& opt = g_ui.saveOptions[g_ui.selectedSaveIdx];
                coop::session_manager::SaveChoice choice;
                choice.newGame = opt.isNewGame;
                choice.mode = opt.newMode;
                if (opt.isNewGame) {
                    choice.newName = "coop_host";
                    choice.nameIsDerived = true;
                } else {
                    choice.slot = opt.slotUtf8;
                }
                const std::string srvName = g_ui.hostNameInput.IsValid()
                    ? ToUtf8(g_ui.hostNameInput->GetText().ToString()) : std::string("Android VotV");
                const std::string pw = g_ui.hostPassInput.IsValid()
                    ? ToUtf8(g_ui.hostPassInput->GetText().ToString()) : std::string();
                coop::session::HostMode mode;
                if (g_ui.hostReachMode == 0) {
                    mode.reach = coop::session::Reachability::Brokered;
                    mode.listed = true;
                } else if (g_ui.hostReachMode == 1) {
                    mode.reach = coop::session::Reachability::Direct;
                    mode.listed = true;
                } else {
                    mode.reach = coop::session::Reachability::Direct;
                    mode.listed = false;
                }
                coop::net::Refusal refused{};
                const std::string masterUrl = coop::net::master_slots::Selected().url;
                const bool ok = coop::session_manager::HostWithSave(
                    choice, srvName.empty() ? std::string("Android VotV") : srvName,
                    !pw.empty(), pw, g_ui.hostMaxPlayers, masterUrl, mode, &refused);
                if (ok) {
                    g_ui.inlineFeedback = u8"Запуск мира и хоста...";
                    SetOpen(false);
                } else {
                    const auto& info = coop::net::Describe(refused.code);
                    g_ui.inlineFeedback = refused.detail.empty()
                        ? std::string(info.text ? info.text : "Host failed")
                        : refused.detail;
                }
                return FReply::Handled();
            }, 220.f, 18, FMargin(20.f, 11.f))
        ]
        + SHorizontalBox::Slot().AutoWidth().Padding(0.f, 0.f, 12.f, 0.f)
        [
            MakeVotvBtn(u8"Остановить", &B->BorderRed, &B->DestructiveBg, kColWhite, []() {
                if (g_ui.cb.RequestStopSession) g_ui.cb.RequestStopSession();
                g_ui.inlineFeedback = u8"Хост остановлен";
                return FReply::Handled();
            }, 150.f, 18, FMargin(16.f, 11.f))
        ]
        + SHorizontalBox::Slot().FillWidth(1.0f).VAlign(VAlign_Center)
        [
            SNew(STextBlock)
            .Font(VotvFont(15))
            .ColorAndOpacity(kColOwn)
            .AutoWrapText(true)
            .Text_Lambda([]() {
                std::string st = coop::session_manager::HostStatus();
                if (IsRunningSafe() && IsHostSafe()) {
                    const auto upnp = coop::net::upnp_mapper::GetStatus();
                    if (upnp.state != coop::net::upnp_mapper::State::Idle) {
                        if (upnp.state == coop::net::upnp_mapper::State::Mapped) {
                            st += std::string(" | UPnP: UDP ") + std::to_string(upnp.port) + u8" открыт";
                            if (!upnp.externalIp.empty()) st += " (" + upnp.externalIp + ")";
                        } else if (upnp.state == coop::net::upnp_mapper::State::Probing) {
                            st += u8" | UPnP: проверка роутера...";
                        } else if (upnp.state == coop::net::upnp_mapper::State::Unavailable) {
                            st += std::string(u8" | Локальный Wi-Fi: ") + g_ui.localLanIp + ":" +
                                  std::to_string(coop::net::kDefaultPort);
                        }
                    }
                }
                return StdText(st);
            })
        ]
    ];
}

TSharedRef<SWidget> BuildSessionTab() {
    const PaletteBrushes* B = GetBrushes();

    return SNew(SVerticalBox)
    + SVerticalBox::Slot().AutoHeight().Padding(0.f, 0.f, 0.f, 6.f)
    [
        FramedBox(
            &B->BorderGrey, &B->PanelBg, FMargin(12.f, 8.f),
            SNew(SVerticalBox)
            + SVerticalBox::Slot().AutoHeight()
            [
                SNew(SHorizontalBox)
                + SHorizontalBox::Slot().FillWidth(1.0f).VAlign(VAlign_Center)
                [
                    SNew(STextBlock)
                    .Font(VotvFont(18, true))
                    .ColorAndOpacity(kColAmber)
                    .Text_Lambda([]() {
                        if (!IsRunningSafe()) return U8Text(u8"Статус: нет активной сессии");
                        const std::string st = std::string(IsHostSafe() ? "HOST" : "CLIENT") +
                            u8"  |  Подключено пиров: " + std::to_string(ConnectedPeersSafe());
                        return StdText(st);
                    })
                ]
                + SHorizontalBox::Slot().AutoWidth()
                [
                    MakeVotvBtn(u8"Отключиться", &B->BorderRed, &B->DestructiveBg, kColWhite, []() {
                        if (g_ui.cb.RequestStopSession) g_ui.cb.RequestStopSession();
                        g_ui.inlineFeedback = u8"Отключено";
                        return FReply::Handled();
                    }, 160.f, 17, FMargin(16.f, 9.f))
                ]
            ]
            + SVerticalBox::Slot().AutoHeight().Padding(0.f, 6.f, 0.f, 0.f)
            [
                SAssignNew(g_ui.sessionHostHeaderBox, SHorizontalBox)
            ]
        )
    ]
    + SVerticalBox::Slot().FillHeight(1.0f).Padding(0.f, 0.f, 0.f, 8.f)
    [
        SNew(SHorizontalBox)
        + SHorizontalBox::Slot().FillWidth(0.38f)
        [
            FramedBox(
                &B->BorderGrey, &B->PanelBg, FMargin(10.f),
                SNew(SVerticalBox)
                + SVerticalBox::Slot().AutoHeight().Padding(0.f, 0.f, 0.f, 6.f)
                [
                    SNew(STextBlock).Text(U8Text(u8"Игроки в сессии:")).Font(VotvFont(17, true)).ColorAndOpacity(kColOrange)
                ]
                + SVerticalBox::Slot().FillHeight(1.0f)
                [
                    FramedBox(&B->BorderDim, &B->BlackBg, FMargin(6.f),
                        SAssignNew(g_ui.rosterListBox, SScrollBox)
                    )
                ]
            )
        ]
        + SHorizontalBox::Slot().FillWidth(0.62f).Padding(10.f, 0.f, 0.f, 0.f)
        [
            FramedBox(
                &B->BorderGrey, &B->PanelBg, FMargin(10.f),
                SNew(SVerticalBox)
                + SVerticalBox::Slot().AutoHeight().Padding(0.f, 0.f, 0.f, 6.f)
                [
                    SNew(STextBlock).Text(U8Text(u8"Чат и события:")).Font(VotvFont(17, true)).ColorAndOpacity(kColOrange)
                ]
                + SVerticalBox::Slot().FillHeight(1.0f).Padding(0.f, 0.f, 0.f, 8.f)
                [
                    FramedBox(&B->BorderDim, &B->BlackBg, FMargin(8.f),
                        SAssignNew(g_ui.chatListBox, SScrollBox)
                    )
                ]
                + SVerticalBox::Slot().AutoHeight()
                [
                    SNew(SHorizontalBox)
                    + SHorizontalBox::Slot().FillWidth(1.0f).Padding(0.f, 0.f, 8.f, 0.f)
                    [
                        FramedBox(&B->BorderGrey, &B->BlackBg, FMargin(4.f),
                            SAssignNew(g_ui.chatInput, SEditableTextBox)
                            .Style(GetVotvEditableStyle())
                            .Font(VotvFont(17))
                            .HintText(U8Text(u8"Сообщение в чат или /команда..."))
                            .OnTextCommitted_Lambda([](const FText& /*T*/, ETextCommit::Type CommitType) {
                                if (CommitType == ETextCommit::OnEnter) {
                                    SubmitChatOrCommand();
                                }
                            })
                        )
                    ]
                    + SHorizontalBox::Slot().AutoWidth()
                    [
                        MakeVotvBtn(u8"Отправить", &B->BorderOrange, &B->RowBg, kColOrange, []() {
                            SubmitChatOrCommand();
                            return FReply::Handled();
                        }, 150.f, 17, FMargin(16.f, 10.f))
                    ]
                ]
            )
        ]
    ];
}

TSharedRef<SWidget> BuildSettingsTab() {
    const PaletteBrushes* B = GetBrushes();
    return FramedBox(
        &B->BorderGrey, &B->PanelBg, FMargin(10.f),
        SNew(SScrollBox)
        + SScrollBox::Slot()
        [
            SAssignNew(g_ui.extrasBox, SVerticalBox)
        ]
    );
}

TSharedRef<SWidget> BuildMainPanel() {
    const PaletteBrushes* B = GetBrushes();

    auto MakeTabBtn = [B](const char* title, int tabIdx) {
        return SNew(SBorder)
            .BorderImage_Lambda([B, tabIdx]() {
                return g_ui.activeTab == tabIdx ? &B->BorderOrange : &B->BorderGrey;
            })
            .Padding(FMargin(2.f))
            [
                SNew(SBorder)
                .BorderImage_Lambda([B, tabIdx]() {
                    return g_ui.activeTab == tabIdx ? &B->SelectedBg : &B->RowBg;
                })
                [
                    SNew(SButton)
                    .ButtonStyle(&FCoreStyle::Get().GetWidgetStyle<FButtonStyle>("NoBorder"))
                    .ContentPadding(FMargin(10.f, 11.f))
                    .OnClicked_Lambda([tabIdx]() {
                        g_ui.activeTab = tabIdx;
                        coop::chat_feed::SetChatOpen(g_ui.open && tabIdx == 3 && IsRunningSafe());
                        if (tabIdx == 0) {
                            RebuildMasterTabs();
                            RebuildBrowserList();
                        } else if (tabIdx == 2) {
                            RebuildSaveOptions(true);
                        } else if (tabIdx == 3) {
                            RebuildRosterAndChat(true, true);
                        } else if (tabIdx == 4) {
                            RebuildExtrasTab(false);
                        }
                        return FReply::Handled();
                    })
                    [
                        SNew(STextBlock)
                        .Text(U8Text(title))
                        .Font(VotvFont(18, true))
                        .ColorAndOpacity_Lambda([tabIdx]() {
                            return g_ui.activeTab == tabIdx ? kColOrange : kColWhite;
                        })
                        .Justification(ETextJustify::Center)
                    ]
                ]
            ];
    };

    return FramedBox(
        &B->BorderGrey, &B->PanelBg, FMargin(12.f),
        SNew(SVerticalBox)
        // Top Header
        + SVerticalBox::Slot().AutoHeight().Padding(0.f, 0.f, 0.f, 8.f)
        [
            FramedBox(
                &B->BorderGrey, &B->HeaderBg, FMargin(12.f, 8.f),
                SNew(SHorizontalBox)
                + SHorizontalBox::Slot().FillWidth(1.0f).VAlign(VAlign_Center)
                [
                    SNew(STextBlock)
                    .Text_Lambda([]() {
                        return StdText(coop::session_manager::DisplayVersion() +
                                       CoopU8(u8" — Мультиплеер", " — Multiplayer"));
                    })
                    .Font(VotvFont(21, true))
                    .ColorAndOpacity(kColWhite)
                ]
                + SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0.f, 0.f, 14.f, 0.f)
                [
                    SNew(STextBlock)
                    .Font(VotvFont(16, true))
                    .ColorAndOpacity(kColAmber)
                    .Text_Lambda([]() {
                        const std::string ipLine = "IP: " + g_ui.localLanIp + ":" +
                            std::to_string(coop::net::kDefaultPort);
                        return StdText(ipLine);
                    })
                ]
                + SHorizontalBox::Slot().AutoWidth()
                [
                    MakeVotvBtn("X", &B->BorderRed, &B->DestructiveBg, kColWhite, []() {
                        SetOpen(false);
                        return FReply::Handled();
                    }, 56.f, 18, FMargin(12.f, 6.f))
                ]
            )
        ]
        // Nick & Join Password row
        + SVerticalBox::Slot().AutoHeight().Padding(0.f, 0.f, 0.f, 8.f)
        [
            FramedBox(
                &B->BorderDim, &B->RowAltBg, FMargin(10.f, 7.f),
                SNew(SHorizontalBox)
                + SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0.f, 0.f, 8.f, 0.f)
                [
                    SNew(STextBlock).Text(U8Text(u8"Ник:")).Font(VotvFont(16, true)).ColorAndOpacity(kColWhite)
                ]
                + SHorizontalBox::Slot().FillWidth(0.45f).Padding(0.f, 0.f, 8.f, 0.f)
                [
                    FramedBox(&B->BorderGrey, &B->BlackBg, FMargin(2.f),
                        SAssignNew(g_ui.nickInput, SEditableTextBox)
                        .Style(GetVotvEditableStyle())
                        .Text(StdText(coop::session_manager::Nickname()))
                        .Font(VotvFont(17))
                        .OnTextCommitted_Lambda([](const FText& /*T*/, ETextCommit::Type CommitType) {
                            if (CommitType == ETextCommit::OnEnter) {
                                ApplyNicknameFromBox();
                                if (FSlateApplication::IsInitialized()) {
                                    FSlateApplication::Get().ClearKeyboardFocus(EFocusCause::SetDirectly);
                                }
                            }
                        })
                    )
                ]
                + SHorizontalBox::Slot().AutoWidth().Padding(0.f, 0.f, 14.f, 0.f)
                [
                    MakeVotvBtn(u8"Ок", &B->BorderOrange, &B->RowBg, kColOrange, []() {
                        ApplyNicknameFromBox();
                        return FReply::Handled();
                    }, 68.f, 16, FMargin(12.f, 8.f))
                ]
                + SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0.f, 0.f, 8.f, 0.f)
                [
                    SNew(STextBlock)
                    .Text_Lambda([]() {
                        const auto* row = FindSelectedRow();
                        const bool needPw = (row && row->locked);
                        return U8Text(needPw ? u8"Пароль [PASS]:" : u8"Пароль входа:");
                    })
                    .Font(VotvFont(16, true))
                    .ColorAndOpacity_Lambda([]() {
                        const auto* row = FindSelectedRow();
                        return (row && row->locked) ? kColAmber : kColWhite;
                    })
                ]
                + SHorizontalBox::Slot().FillWidth(0.40f)
                [
                    FramedBox(&B->BorderGrey, &B->BlackBg, FMargin(2.f),
                        SAssignNew(g_ui.passwordInput, SEditableTextBox)
                        .Style(GetVotvEditableStyle())
                        .IsPassword(true)
                        .HintText(U8Text(u8"если сервер под паролем"))
                        .Font(VotvFont(17))
                        .OnTextCommitted_Lambda([](const FText& /*T*/, ETextCommit::Type CommitType) {
                            if (CommitType == ETextCommit::OnEnter && FSlateApplication::IsInitialized()) {
                                FSlateApplication::Get().ClearKeyboardFocus(EFocusCause::SetDirectly);
                            }
                        })
                    )
                ]
            )
        ]
        // Navigation Tabs
        + SVerticalBox::Slot().AutoHeight().Padding(0.f, 0.f, 0.f, 8.f)
        [
            SNew(SHorizontalBox)
            + SHorizontalBox::Slot().FillWidth(1.0f).Padding(0.f, 0.f, 6.f, 0.f)[MakeTabBtn(u8"Серверы (Онлайн)", 0)]
            + SHorizontalBox::Slot().FillWidth(0.85f).Padding(0.f, 0.f, 6.f, 0.f)[MakeTabBtn(u8"Прямой IP", 1)]
            + SHorizontalBox::Slot().FillWidth(1.0f).Padding(0.f, 0.f, 6.f, 0.f)[MakeTabBtn(u8"Создать сервер", 2)]
            + SHorizontalBox::Slot().FillWidth(1.0f).Padding(0.f, 0.f, 6.f, 0.f)[MakeTabBtn(u8"Сессия и Чат", 3)]
            + SHorizontalBox::Slot().FillWidth(1.0f)[MakeTabBtn(u8"Настройки / Скины", 4)]
        ]
        // Active Tab Body
        + SVerticalBox::Slot().FillHeight(1.0f)
        [
            SNew(SWidgetSwitcher)
            .WidgetIndex_Lambda([]() { return g_ui.activeTab; })
            + SWidgetSwitcher::Slot()[BuildBrowserTab()]
            + SWidgetSwitcher::Slot()[BuildDirectTab()]
            + SWidgetSwitcher::Slot()[BuildHostTab()]
            + SWidgetSwitcher::Slot()[BuildSessionTab()]
            + SWidgetSwitcher::Slot()[BuildSettingsTab()]
        ]
        // Footer (VotV: Back bottom-left, status middle, primary action bottom-right)
        + SVerticalBox::Slot().AutoHeight().Padding(0.f, 8.f, 0.f, 0.f)
        [
            SNew(SHorizontalBox)
            + SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0.f, 0.f, 12.f, 0.f)
            [
                MakeVotvBtn(u8"Назад", &B->BorderGrey, &B->RowBg, kColWhite, []() {
                    SetOpen(false);
                    return FReply::Handled();
                }, 130.f, 17, FMargin(16.f, 10.f))
            ]
            + SHorizontalBox::Slot().FillWidth(1.0f).VAlign(VAlign_Center)
            [
                SNew(STextBlock)
                .Font(VotvFont(15))
                .ColorAndOpacity(kColAmber)
                .Text_Lambda([]() { return StdText(g_ui.inlineFeedback); })
                .AutoWrapText(true)
            ]
            + SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(12.f, 0.f, 0.f, 0.f)
            [
                SNew(SBox)
                .Visibility_Lambda([]() {
                    return (g_ui.activeTab == 0 && FindSelectedRow() != nullptr)
                        ? EVisibility::Visible : EVisibility::Collapsed;
                })
                [
                    MakeVotvBtn(u8"Войти на выбранный", &B->BorderOrange, &B->SelectedBg, kColOrange, []() {
                        if (const auto* row = FindSelectedRow()) {
                            ConnectToLobbyRow(*row, g_ui.cachedMasterUrl);
                        }
                        return FReply::Handled();
                    }, 220.f, 17, FMargin(18.f, 10.f))
                ]
            ]
        ]
    );
}

void BuildOverlayTree() {
    const PaletteBrushes* B = GetBrushes();
    g_ui.builtWithVotvFont = g_ui.votvFontObject.IsValid();
    g_ui.lastHostHeaderFp.clear();
    g_ui.lastRosterFp.clear();

    g_ui.badgeWidget = SNew(SBorder)
        .BorderImage_Lambda([B]() {
            if (coop::join_progress::Active()) return &B->BorderAmber;
            if (IsRunningSafe()) return &B->BorderGreen;
            return &B->BorderGrey;
        })
        .Padding(FMargin(2.f))
        [
            SNew(SBorder)
            .BorderImage_Lambda([B]() {
                if (coop::join_progress::Active()) return &B->AmberBg;
                if (IsRunningSafe()) return &B->ActiveGreenBg;
                return &B->PanelBg;
            })
            [
                SNew(SButton)
                .ButtonStyle(&FCoreStyle::Get().GetWidgetStyle<FButtonStyle>("NoBorder"))
                .ContentPadding(FMargin(10.f, 5.f))
                .OnClicked_Lambda([]() {
                    const bool nextOpen = !g_ui.open;
                    if (nextOpen && IsRunningSafe() && (g_ui.activeTab == 0 || g_ui.activeTab == 1)) {
                        g_ui.activeTab = 3;
                    }
                    UE_LOGI("coop_touch_ui: HUD pill clicked -> open=%d running=%d tab=%d",
                            nextOpen ? 1 : 0, IsRunningSafe() ? 1 : 0, g_ui.activeTab);
                    SetOpen(nextOpen);
                    return FReply::Handled();
                })
                [
                    SNew(STextBlock)
                    .Font(VotvFont(13, true))
                    .ColorAndOpacity_Lambda([]() {
                        if (coop::join_progress::Active()) return kColYellow;
                        if (IsRunningSafe()) return kColOwn;
                        return kColOrange;
                    })
                    .Text_Lambda([]() { return FText::FromString(BadgeLabel()); })
                ]
            ]
        ];

    g_ui.tgBadgeWidget = SNew(SBorder)
        .BorderImage(&B->BorderTg)
        .Padding(FMargin(2.f))
        [
            SNew(SBorder)
            .BorderImage(&B->TgBg)
            [
                SNew(SButton)
                .ButtonStyle(&FCoreStyle::Get().GetWidgetStyle<FButtonStyle>("NoBorder"))
                .ContentPadding(FMargin(10.f, 5.f))
                .OnClicked_Lambda([]() {
                    UE_LOGI("coop_touch_ui: top Telegram pill clicked");
                    VotVMobileLinks::OpenExternalUrl(kTelegramUrl);
                    return FReply::Handled();
                })
                [
                    SNew(STextBlock)
                    .Font(VotvFont(13, true))
                    .ColorAndOpacity(kColTg)
                    .Text(U8Text("TELEGRAM"))
                ]
            ]
        ];

    g_ui.backdropWidget = SNew(SBorder)
        .BorderImage(&B->ScrimBg);

    g_ui.supportBackdropWidget = SNew(SButton)
        .ButtonStyle(&FCoreStyle::Get().GetWidgetStyle<FButtonStyle>("NoBorder"))
        .ContentPadding(FMargin(0.f))
        .OnClicked_Lambda([]() {
            g_ui.supportOpen = false;
            return FReply::Handled();
        })
        [
            SNew(SBorder)
            .BorderImage(&B->ScrimBg)
        ];

    auto MakeDynamicSupportBtn = [B](TFunction<FText()> textFn, const FSlateBrush* borderBrush,
                                     const FSlateBrush* fillBrush, const FSlateColor& textColor,
                                     TFunction<FReply()> onClick) -> TSharedRef<SWidget> {
        return FramedBox(
            borderBrush, fillBrush, FMargin(0.f),
            SNew(SButton)
            .ButtonStyle(&FCoreStyle::Get().GetWidgetStyle<FButtonStyle>("NoBorder"))
            .ContentPadding(FMargin(18.f, 11.f))
            .OnClicked_Lambda([onClick]() { return onClick(); })
            [
                SNew(STextBlock)
                .Text_Lambda([textFn]() { return textFn(); })
                .Font(VotvFont(17, true))
                .ColorAndOpacity(textColor)
                .Justification(ETextJustify::Center)
                .ShadowOffset(FVector2D(1.5f, 1.5f))
                .ShadowColorAndOpacity(FLinearColor(0.f, 0.f, 0.f, 0.85f))
            ]
        );
    };

    g_ui.supportModalWidget = SNew(SBox)
        .MinDesiredWidth(520.f)
        .MaxDesiredWidth(640.f)
        [
            FramedBox(
                &B->BorderSupport, &B->PanelBg, FMargin(0.f),
                SNew(SVerticalBox)
                + SVerticalBox::Slot().AutoHeight()
                [
                    SNew(SBorder)
                    .BorderImage(&B->HeaderBg)
                    .Padding(FMargin(18.f, 12.f))
                    [
                        SNew(SHorizontalBox)
                        + SHorizontalBox::Slot().FillWidth(1.0f).VAlign(VAlign_Center)
                        [
                            SNew(STextBlock)
                            .Font(VotvFont(20, true))
                            .ColorAndOpacity(kColSupport)
                            .Text_Lambda([]() {
                                return U8Text(CoopU8(u8"ПОДДЕРЖАТЬ ПОРТ", "SUPPORT THE PORT"));
                            })
                        ]
                        + SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
                        [
                            MakeVotvBtn("X", &B->BorderGrey, &B->RowBg, kColWhite, []() {
                                g_ui.supportOpen = false;
                                return FReply::Handled();
                            }, 46.f, 16, FMargin(10.f, 5.f))
                        ]
                    ]
                ]
                + SVerticalBox::Slot().AutoHeight().Padding(FMargin(18.f, 14.f, 18.f, 12.f))
                [
                    SNew(STextBlock)
                    .Font(VotvFont(15, false))
                    .ColorAndOpacity(kColWhite)
                    .AutoWrapText(true)
                    .Text_Lambda([]() {
                        return U8Text(CoopU8(
                            u8"Android-порт и русский перевод Voices of the Void полностью бесплатны.\n"
                            u8"Если проект нравится — подписывайтесь на Telegram-канал обновлений "
                            u8"или добровольно поддержите разработку.\n\n"
                            u8"Оригинальная игра принадлежит mrdrnose / EternityDev (BYOA).",
                            "This Android port and RU localization of Voices of the Void are completely free.\n"
                            "If you enjoy the project, join the Telegram channel for updates "
                            "or voluntarily support development.\n\n"
                            "Voices of the Void belongs to mrdrnose / EternityDev (BYOA)."));
                    })
                ]
                + SVerticalBox::Slot().AutoHeight().Padding(FMargin(18.f, 4.f, 18.f, 8.f))
                [
                    MakeDynamicSupportBtn(
                        []() { return U8Text(CoopU8(u8"Boosty (РФ / карты)", "Boosty (RU / Cards)")); },
                        &B->BorderOrange, &B->AmberBg, kColOrange, []() {
                            UE_LOGI("coop_touch_ui: support modal -> Boosty clicked");
                            VotVMobileLinks::OpenExternalUrl(kBoostyUrl);
                            return FReply::Handled();
                        })
                ]
                + SVerticalBox::Slot().AutoHeight().Padding(FMargin(18.f, 4.f, 18.f, 8.f))
                [
                    MakeDynamicSupportBtn(
                        []() { return U8Text(CoopU8(u8"Ko-fi (Global / зарубежные карты)", "Ko-fi (Global)")); },
                        &B->BorderSupport, &B->SupportBg, kColSupport, []() {
                            UE_LOGI("coop_touch_ui: support modal -> Ko-fi clicked");
                            VotVMobileLinks::OpenExternalUrl(kKofiUrl);
                            return FReply::Handled();
                        })
                ]
                + SVerticalBox::Slot().AutoHeight().Padding(FMargin(18.f, 4.f, 18.f, 12.f))
                [
                    MakeDynamicSupportBtn(
                        []() { return U8Text(CoopU8(u8"Telegram-канал (@votv_android_ru)", "Telegram Channel (@votv_android_ru)")); },
                        &B->BorderTg, &B->TgBg, kColTg, []() {
                            UE_LOGI("coop_touch_ui: support modal -> Telegram clicked");
                            VotVMobileLinks::OpenExternalUrl(kTelegramUrl);
                            return FReply::Handled();
                        })
                ]
                + SVerticalBox::Slot().AutoHeight().Padding(FMargin(18.f, 0.f, 18.f, 14.f))
                [
                    SNew(SHorizontalBox)
                    + SHorizontalBox::Slot().FillWidth(1.0f).VAlign(VAlign_Center).Padding(0.f, 0.f, 12.f, 0.f)
                    [
                        SNew(STextBlock)
                        .Font(VotvFont(12, false))
                        .ColorAndOpacity(kColDim)
                        .AutoWrapText(true)
                        .Text(U8Text("t.me/votv_android_ru  |  boosty.to/votv_android_port_ru  |  ko-fi.com/votvandroidru"))
                    ]
                    + SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
                    [
                        MakeDynamicSupportBtn(
                            []() { return U8Text(CoopU8(u8"Закрыть", "Close")); },
                            &B->BorderGrey, &B->RowBg, kColWhite, []() {
                                g_ui.supportOpen = false;
                                return FReply::Handled();
                            })
                    ]
                ]
            )
        ];

    g_ui.panelWidget = BuildMainPanel();

    g_ui.statusBannerWidget = FramedBox(
        &B->BorderOrange, &B->PanelBg, FMargin(18.f, 12.f),
        SNew(SHorizontalBox)
        + SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0.f, 0.f, 16.f, 0.f)
        [
            SNew(STextBlock)
            .Font(VotvFont(17, true))
            .ColorAndOpacity(kColAmber)
            .Text_Lambda([]() {
                const auto v = coop::join_progress::Snapshot();
                if (v.mode == coop::join_progress::Mode::Host) {
                    return StdText(std::string(u8"Запуск сервера -> ") + v.host);
                }
                std::string s = std::string(coop::join_progress::PhaseName(v.phase)) +
                                " -> " + v.host;
                if (v.totalBytes > 0) {
                    s += " (" + std::to_string(v.doneBytes / 1024) + "/" +
                         std::to_string(v.totalBytes / 1024) + " KB)";
                } else if (v.total > 0) {
                    s += " (" + std::to_string(v.applied) + "/" +
                         std::to_string(v.total) + " props)";
                }
                return StdText(s);
            })
        ]
        + SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
        [
            SNew(SBox)
            .Visibility_Lambda([]() {
                const auto v = coop::join_progress::Snapshot();
                return (v.mode == coop::join_progress::Mode::Host)
                    ? EVisibility::Collapsed : EVisibility::Visible;
            })
            [
                MakeVotvBtn(u8"Отмена", &B->BorderRed, &B->DestructiveBg, kColWhite, []() {
                    coop::join_progress::RequestCancel();
                    return FReply::Handled();
                }, 120.f, 16, FMargin(14.f, 8.f))
            ]
        ]
    );

    g_ui.noticeModalWidget = FramedBox(
        &B->BorderRed, &B->DestructiveBg, FMargin(18.f, 12.f),
        SNew(SHorizontalBox)
        + SHorizontalBox::Slot().FillWidth(1.0f).VAlign(VAlign_Center).Padding(0.f, 0.f, 14.f, 0.f)
        [
            SNew(SBox).MaxDesiredWidth(900.f)
            [
                SNew(STextBlock)
                .Font(VotvFont(16))
                .ColorAndOpacity(kColWhite)
                .AutoWrapText(true)
                .Text_Lambda([]() {
                    coop::join_progress::Notice n{};
                    if (!coop::join_progress::PeekNotice(n)) return FText::GetEmpty();
                    const auto& info = coop::net::Describe(n.code);
                    std::string msg = std::string("[") + (info.id ? info.id : "ERR") + "] " +
                        (info.text ? info.text : "");
                    if (!n.detail.empty()) msg += " (" + n.detail + ")";
                    if (n.code == coop::net::EndReason::Timeout) {
                        const std::string directHint = g_ui.directAddrText.empty()
                            ? std::string("192.168.0.x:47621") : g_ui.directAddrText;
                        msg += std::string(u8"\nЕсли ПК и телефон в одном Wi-Fi — используйте «Прямой IP» (") +
                               directHint + u8").";
                    }
                    return StdText(msg);
                })
            ]
        ]
        + SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
        [
            MakeVotvBtn("OK", &B->BorderGrey, &B->RowBg, kColWhite, []() {
                coop::join_progress::ClearNotice();
                return FReply::Handled();
            }, 90.f, 16, FMargin(14.f, 8.f))
        ]
    );

    ui::coop_touch_hud::Callbacks hudCb;
    hudCb.GetFont = []() { return VotvFont(14, false); };
    hudCb.IsPanelOpen = []() { return g_ui.open || g_ui.supportOpen; };
    hudCb.IsSessionRunning = []() { return IsRunningSafe(); };

    g_ui.rootOverlay = SNew(SOverlay)
        // Non-interactive world nameplates, chat bubbles & top-left chat feed
        + SOverlay::Slot()
        .HAlign(HAlign_Fill)
        .VAlign(VAlign_Fill)
        [
            ui::coop_touch_hud::CreatePassiveHudWidget(hudCb)
        ]
        // Dim scrim behind fullscreen Multiplayer UI
        + SOverlay::Slot()
        .HAlign(HAlign_Fill)
        .VAlign(VAlign_Fill)
        [
            SNew(SBox)
            .Visibility_Lambda([]() {
                return g_ui.open ? EVisibility::Visible : EVisibility::Collapsed;
            })
            [
                g_ui.backdropWidget.ToSharedRef()
            ]
        ]
        // Quick-access top tabs (Multiplayer + menu-only Telegram pill; hidden in Settings/Layout Editor)
        + SOverlay::Slot()
        .HAlign(HAlign_Left)
        .VAlign(VAlign_Top)
        .Padding(FMargin(152.f, 6.f, 0.f, 0.f))
        [
            SNew(SBox)
            .Visibility_Lambda([]() {
                if (g_ui.open || g_ui.supportOpen || VotVMobileInputGuard::IsSettingsOrLayoutUiOpen()) {
                    return EVisibility::Collapsed;
                }
                return EVisibility::Visible;
            })
            [
                SNew(SHorizontalBox)
                + SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
                [
                    g_ui.badgeWidget.ToSharedRef()
                ]
                + SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(FMargin(8.f, 0.f, 0.f, 0.f))
                [
                    SNew(SBox)
                    .Visibility_Lambda([]() {
                        return IsMainOrPauseRootVisible()
                            ? EVisibility::Visible : EVisibility::Collapsed;
                    })
                    [
                        g_ui.tgBadgeWidget.ToSharedRef()
                    ]
                ]
            ]
        ]
        // Main phone-sized VotV Multiplayer Screen (auto-scales smoothly at high HudScale)
        + SOverlay::Slot()
        .HAlign(HAlign_Fill)
        .VAlign(VAlign_Fill)
        .Padding(FMargin(18.f, 12.f, 18.f, 12.f))
        [
            SNew(SBox)
            .Visibility_Lambda([]() {
                return g_ui.open ? EVisibility::Visible : EVisibility::Collapsed;
            })
            [
                SNew(SDPIScaler)
                .DPIScale_Lambda([]() -> float {
                    if (!g_ui.rootOverlay.IsValid()) return 1.0f;
                    const FVector2D sz = g_ui.rootOverlay->GetCachedGeometry().GetLocalSize();
                    if (sz.X <= 10.f || sz.Y <= 10.f) return 1.0f;
                    float scale = 1.0f;
                    if (sz.Y < 540.f) scale = FMath::Min(scale, sz.Y / 540.f);
                    if (sz.X < 900.f) scale = FMath::Min(scale, sz.X / 900.f);
                    return FMath::Clamp(scale, 0.52f, 1.0f);
                })
                [
                    g_ui.panelWidget.ToSharedRef()
                ]
            ]
        ]
        // Dim scrim behind optional Support Port modal
        + SOverlay::Slot()
        .HAlign(HAlign_Fill)
        .VAlign(VAlign_Fill)
        [
            SNew(SBox)
            .Visibility_Lambda([]() {
                return g_ui.supportOpen ? EVisibility::Visible : EVisibility::Collapsed;
            })
            [
                g_ui.supportBackdropWidget.ToSharedRef()
            ]
        ]
        // Centered Support Port modal (Boosty / Ko-fi / Telegram)
        + SOverlay::Slot()
        .HAlign(HAlign_Center)
        .VAlign(VAlign_Center)
        .Padding(FMargin(18.f, 12.f, 18.f, 12.f))
        [
            SNew(SBox)
            .Visibility_Lambda([]() {
                return g_ui.supportOpen ? EVisibility::Visible : EVisibility::Collapsed;
            })
            [
                SNew(SDPIScaler)
                .DPIScale_Lambda([]() -> float {
                    if (!g_ui.rootOverlay.IsValid()) return 1.0f;
                    const FVector2D sz = g_ui.rootOverlay->GetCachedGeometry().GetLocalSize();
                    if (sz.X <= 10.f || sz.Y <= 10.f) return 1.0f;
                    float scale = 1.0f;
                    if (sz.Y < 500.f) scale = FMath::Min(scale, sz.Y / 500.f);
                    if (sz.X < 700.f) scale = FMath::Min(scale, sz.X / 700.f);
                    return FMath::Clamp(scale, 0.55f, 1.0f);
                })
                [
                    g_ui.supportModalWidget.ToSharedRef()
                ]
            ]
        ]
        // Join Progress banner
        + SOverlay::Slot()
        .HAlign(HAlign_Center)
        .VAlign(VAlign_Bottom)
        .Padding(FMargin(0.f, 0.f, 0.f, 64.f))
        [
            SNew(SBox)
            .Visibility_Lambda([]() {
                return coop::join_progress::Active() ? EVisibility::Visible : EVisibility::Collapsed;
            })
            [
                g_ui.statusBannerWidget.ToSharedRef()
            ]
        ]
        // Error notice banner
        + SOverlay::Slot()
        .HAlign(HAlign_Center)
        .VAlign(VAlign_Top)
        .Padding(FMargin(0.f, 70.f, 0.f, 0.f))
        [
            SNew(SBox)
            .Visibility_Lambda([]() {
                return coop::join_progress::NoticePending()
                    ? EVisibility::Visible : EVisibility::Collapsed;
            })
            [
                g_ui.noticeModalWidget.ToSharedRef()
            ]
        ]
#if UE_BUILD_SHIPPING
        // Shipping FPS readout (stat fps is compiled out in Shipping builds)
        + SOverlay::Slot()
        .HAlign(HAlign_Right)
        .VAlign(VAlign_Top)
        .Padding(FMargin(0.f, 6.f, 12.f, 0.f))
        [
            SNew(SBorder)
            .Visibility(EVisibility::HitTestInvisible)
            .BorderImage(&B->BlackBg)
            .Padding(FMargin(8.f, 3.f))
            [
                SNew(STextBlock)
                .Font(VotvFont(15, true))
                .ShadowOffset(FVector2D(1.f, 1.f))
                .ShadowColorAndOpacity(FLinearColor(0.f, 0.f, 0.f, 0.9f))
                .ColorAndOpacity_Lambda([]() {
                    if (g_ui.emaFps >= 25.0) return kColOwn;
                    if (g_ui.emaFps >= 18.0) return kColAmber;
                    return kColBad;
                })
                .Text_Lambda([]() {
                    if (g_ui.emaFps <= 0.5) return FText::GetEmpty();
                    char buf[32];
                    std::snprintf(buf, sizeof(buf), "%.1f FPS", g_ui.emaFps);
                    return StdText(std::string(buf));
                })
            ]
        ]
#endif
        ;

    RebuildMasterTabs();
    RebuildBrowserList();
    RebuildSaveOptions(true);
}

void EnsureAttachedToViewport() {
    if (!GEngine || !GEngine->GameViewport) return;
    UGameViewportClient* CurVp = GEngine->GameViewport;
    if (g_ui.viewport.Get() == CurVp && g_ui.rootOverlay.IsValid()) return;

    if (!g_ui.rootOverlay.IsValid()) {
        BuildOverlayTree();
    }
    CurVp->AddViewportWidgetContent(g_ui.rootOverlay.ToSharedRef(), 185);
    g_ui.viewport = CurVp;
    UE_LOGI("coop_touch_ui: attached VotV-styled Slate overlay to GameViewport (z=185 votvFont=%d)",
            g_ui.votvFontObject.IsValid() ? 1 : 0);
}

void RebuildOverlayTree() {
    std::string savedNick = g_ui.nickInput.IsValid() ? ToUtf8(g_ui.nickInput->GetText().ToString()) : "";
    std::string savedPass = g_ui.passwordInput.IsValid() ? ToUtf8(g_ui.passwordInput->GetText().ToString()) : "";
    std::string savedDirect = g_ui.directAddrInput.IsValid() ? ToUtf8(g_ui.directAddrInput->GetText().ToString()) : g_ui.directAddrText;
    std::string savedHostName = g_ui.hostNameInput.IsValid() ? ToUtf8(g_ui.hostNameInput->GetText().ToString()) : "Android VotV";
    std::string savedHostPass = g_ui.hostPassInput.IsValid() ? ToUtf8(g_ui.hostPassInput->GetText().ToString()) : "";

    UGameViewportClient* CurVp = g_ui.viewport.Get();
    if (CurVp && g_ui.rootOverlay.IsValid()) {
        CurVp->RemoveViewportWidgetContent(g_ui.rootOverlay.ToSharedRef());
    }
    g_ui.viewport.Reset();
    g_ui.rootOverlay.Reset();
    g_ui.backdropWidget.Reset();
    g_ui.supportBackdropWidget.Reset();
    g_ui.badgeWidget.Reset();
    g_ui.tgBadgeWidget.Reset();
    g_ui.panelWidget.Reset();
    g_ui.supportModalWidget.Reset();
    g_ui.statusBannerWidget.Reset();
    g_ui.noticeModalWidget.Reset();
    g_ui.masterTabsRow.Reset();
    g_ui.browserListBox.Reset();
    g_ui.detailsBox.Reset();
    g_ui.hostSavesBox.Reset();
    g_ui.rosterListBox.Reset();
    g_ui.chatListBox.Reset();
    g_ui.directAddrText = savedDirect;

    EnsureAttachedToViewport();

    if (!savedNick.empty() && g_ui.nickInput.IsValid()) g_ui.nickInput->SetText(StdText(savedNick));
    if (!savedPass.empty() && g_ui.passwordInput.IsValid()) g_ui.passwordInput->SetText(StdText(savedPass));
    if (!savedHostName.empty() && g_ui.hostNameInput.IsValid()) g_ui.hostNameInput->SetText(StdText(savedHostName));
    if (!savedHostPass.empty() && g_ui.hostPassInput.IsValid()) g_ui.hostPassInput->SetText(StdText(savedHostPass));
    if (g_ui.activeTab == 3) RebuildRosterAndChat(true);
}

UObject* ReadObjectProp(UObject* Owner, const TCHAR* PropName) {
    if (!Owner) return nullptr;
    if (UUserWidget* UW = Cast<UUserWidget>(Owner)) {
        if (UWidget* W = UW->GetWidgetFromName(PropName)) return W;
    }
    if (FObjectPropertyBase* Prop = FindFProperty<FObjectPropertyBase>(Owner->GetClass(), PropName)) {
        return Prop->GetObjectPropertyValue_InContainer(Owner);
    }
    return nullptr;
}

bool IsMenuRootVisible(UUserWidget* Menu) {
    if (!IsValid(Menu) || Menu->IsPendingKillOrUnreachable()) return false;
    if (!Menu->IsInViewport() || !Menu->IsVisible()) return false;
    if (UWidgetSwitcher* Switcher = Cast<UWidgetSwitcher>(ReadObjectProp(Menu, TEXT("switcher_widgets")))) {
        if (Switcher->GetActiveWidgetIndex() != 0) return false;
    }
    return true;
}

bool IsMainOrPauseRootVisible() {
    if (IsMenuRootVisible(g_ui.hookedMainMenu.Get())) return true;
    UUserWidget* PauseMenu = g_ui.hookedPauseMenu.Get();
    if (!IsValid(PauseMenu)) {
        PauseMenu = Cast<UUserWidget>(reinterpret_cast<UObject*>(coop::multiplayer_menu::PauseMenu()));
    }
    return IsMenuRootVisible(PauseMenu);
}

bool ReadBoolProp(UObject* Owner, const TCHAR* PropName, bool DefaultVal = false) {
    if (!Owner) return DefaultVal;
    if (FBoolProperty* Prop = FindFProperty<FBoolProperty>(Owner->GetClass(), PropName)) {
        return Prop->GetPropertyValue_InContainer(Owner);
    }
    return DefaultVal;
}

UTextBlock* FindFirstTextBlock(UWidget* Root, int Depth = 0) {
    if (!Root || Depth > 4) return nullptr;
    if (UTextBlock* TB = Cast<UTextBlock>(Root)) return TB;
    if (UPanelWidget* P = Cast<UPanelWidget>(Root)) {
        const int32 N = P->GetChildrenCount();
        for (int32 i = 0; i < N; ++i) {
            if (UTextBlock* Found = FindFirstTextBlock(P->GetChildAt(i), Depth + 1)) {
                return Found;
            }
        }
    }
    return nullptr;
}

struct VBoxChildSnapshot {
    UWidget* Child = nullptr;
    FMargin Padding;
    TEnumAsByte<EHorizontalAlignment> HAlign = HAlign_Fill;
    TEnumAsByte<EVerticalAlignment> VAlign = VAlign_Fill;
    FSlateChildSize Size{ESlateSizeRule::Automatic};
};

void ApplyVBoxSlotLayout(UVerticalBoxSlot* Dst, const VBoxChildSnapshot& Src) {
    if (!Dst) return;
    Dst->SetPadding(Src.Padding);
    Dst->SetHorizontalAlignment(Src.HAlign);
    Dst->SetVerticalAlignment(Src.VAlign);
    Dst->SetSize(Src.Size);
}

bool InsertWidgetInVBox(UVerticalBox* VBox, UWidget* NewWidget, int32 InsertIdx,
                        const VBoxChildSnapshot& TemplateLayout) {
    if (!VBox || !NewWidget) return false;
    const int32 N = VBox->GetChildrenCount();
    TArray<VBoxChildSnapshot> Saved;
    Saved.Reserve(N);
    for (int32 i = 0; i < N; ++i) {
        UWidget* C = VBox->GetChildAt(i);
        if (!C || C == NewWidget) continue;
        VBoxChildSnapshot Snap;
        Snap.Child = C;
        if (UVerticalBoxSlot* S = Cast<UVerticalBoxSlot>(C->Slot)) {
            Snap.Padding = S->Padding;
            Snap.HAlign = S->HorizontalAlignment;
            Snap.VAlign = S->VerticalAlignment;
            Snap.Size = S->Size;
        }
        Saved.Add(Snap);
    }

    const int32 ClampedIdx = FMath::Clamp(InsertIdx, 0, Saved.Num());
    VBox->ClearChildren();
    for (int32 i = 0; i < Saved.Num(); ++i) {
        if (i == ClampedIdx) {
            if (UVerticalBoxSlot* NS = Cast<UVerticalBoxSlot>(VBox->AddChildToVerticalBox(NewWidget))) {
                ApplyVBoxSlotLayout(NS, TemplateLayout);
            }
        }
        if (UVerticalBoxSlot* CS = Cast<UVerticalBoxSlot>(VBox->AddChildToVerticalBox(Saved[i].Child))) {
            ApplyVBoxSlotLayout(CS, Saved[i]);
        }
    }
    if (ClampedIdx >= Saved.Num()) {
        if (UVerticalBoxSlot* NS = Cast<UVerticalBoxSlot>(VBox->AddChildToVerticalBox(NewWidget))) {
            ApplyVBoxSlotLayout(NS, TemplateLayout);
        }
    }
    return true;
}

ETextJustify::Type GetTextJustify(UTextLayoutWidget* W) {
    if (!W) return ETextJustify::Left;
    if (FByteProperty* Prop = FindFProperty<FByteProperty>(UTextLayoutWidget::StaticClass(), TEXT("Justification"))) {
        return static_cast<ETextJustify::Type>(Prop->GetPropertyValue_InContainer(W));
    }
    return ETextJustify::Left;
}

UButton* InjectMultiplayerButtonAbove(UUserWidget* Menu, UButton* RefBtn, const char* LabelUtf8,
                                      UVotVMobileSettingsHook* HookObj) {
    if (!Menu || !RefBtn || !HookObj) return nullptr;
    UVerticalBox* VBox = Cast<UVerticalBox>(RefBtn->GetParent());
    if (!VBox) return nullptr;

    UButton* MpBtn = NewObject<UButton>(VBox);
    UTextBlock* MpTxt = MpBtn ? NewObject<UTextBlock>(MpBtn) : nullptr;
    if (!MpBtn || !MpTxt) return nullptr;

    MpBtn->SetStyle(RefBtn->WidgetStyle);
    MpBtn->SetColorAndOpacity(RefBtn->ColorAndOpacity);
    MpBtn->SetBackgroundColor(RefBtn->BackgroundColor);
    MpBtn->SetClickMethod(EButtonClickMethod::DownAndUp);
    MpBtn->SetTouchMethod(EButtonTouchMethod::DownAndUp);
    MpBtn->SetVisibility(ESlateVisibility::Visible);

    UTextBlock* RefTxt = FindFirstTextBlock(RefBtn);
    if (RefTxt) {
        if (!g_ui.votvFontObject.IsValid() && RefTxt->Font.FontObject) {
            g_ui.votvFontObject = RefTxt->Font.FontObject;
        }
        MpTxt->SetFont(RefTxt->Font);
        MpTxt->SetColorAndOpacity(FSlateColor(FLinearColor::White));
        MpTxt->SetShadowOffset(RefTxt->ShadowOffset);
        MpTxt->SetShadowColorAndOpacity(RefTxt->ShadowColorAndOpacity);
        MpTxt->SetJustification(GetTextJustify(RefTxt));
    } else {
        MpTxt->SetFont(VotvFont(18, false));
        MpTxt->SetColorAndOpacity(FSlateColor(FLinearColor::White));
        MpTxt->SetShadowOffset(FVector2D(2.f, 2.f));
        MpTxt->SetShadowColorAndOpacity(FLinearColor::Black);
        MpTxt->SetJustification(ETextJustify::Left);
    }
    MpTxt->SetText(U8Text(LabelUtf8));

    MpBtn->SetContent(MpTxt);
    if (UButtonSlot* BS = Cast<UButtonSlot>(MpTxt->Slot)) {
        if (UButtonSlot* RefBS = RefTxt ? Cast<UButtonSlot>(RefTxt->Slot) : nullptr) {
            BS->SetPadding(RefBS->Padding);
            BS->SetHorizontalAlignment(RefBS->HorizontalAlignment);
            BS->SetVerticalAlignment(RefBS->VerticalAlignment);
        } else {
            BS->SetPadding(FMargin(0.f));
            BS->SetHorizontalAlignment(HAlign_Fill);
            BS->SetVerticalAlignment(VAlign_Center);
        }
    }

    MpBtn->OnClicked.RemoveDynamic(HookObj, &UVotVMobileSettingsHook::HandleClicked);
    MpBtn->OnClicked.AddDynamic(HookObj, &UVotVMobileSettingsHook::HandleClicked);

    VBoxChildSnapshot TemplateLayout;
    if (UVerticalBoxSlot* RS = Cast<UVerticalBoxSlot>(RefBtn->Slot)) {
        TemplateLayout.Padding = RS->Padding;
        TemplateLayout.HAlign = RS->HorizontalAlignment;
        TemplateLayout.VAlign = RS->VerticalAlignment;
        TemplateLayout.Size = RS->Size;
    }
    int32 TargetIdx = VBox->GetChildIndex(RefBtn);
    if (TargetIdx < 0) TargetIdx = 0;
    InsertWidgetInVBox(VBox, MpBtn, TargetIdx, TemplateLayout);
    return MpBtn;
}

UButton* InjectMenuButtonBeforeLastVisible(UUserWidget* Menu, UButton* RefBtn, const char* LabelUtf8,
                                           UVotVMobileSettingsHook* HookObj, const FLinearColor& TextColor,
                                           UButton* PreferredBottomAnchor = nullptr) {
    if (!Menu || !RefBtn || !HookObj) return nullptr;
    UVerticalBox* VBox = Cast<UVerticalBox>(RefBtn->GetParent());
    if (!VBox) return nullptr;

    int32 TargetIdx = -1;
    if (PreferredBottomAnchor && PreferredBottomAnchor->GetParent() == VBox) {
        const ESlateVisibility Vis = PreferredBottomAnchor->GetVisibility();
        if (Vis != ESlateVisibility::Collapsed && Vis != ESlateVisibility::Hidden) {
            TargetIdx = VBox->GetChildIndex(PreferredBottomAnchor);
        }
    }
    if (TargetIdx < 0) {
        for (int32 i = VBox->GetChildrenCount() - 1; i >= 0; --i) {
            if (UButton* CandBtn = Cast<UButton>(VBox->GetChildAt(i))) {
                const ESlateVisibility Vis = CandBtn->GetVisibility();
                if (Vis != ESlateVisibility::Collapsed && Vis != ESlateVisibility::Hidden) {
                    TargetIdx = i;
                    break;
                }
            }
        }
    }
    if (TargetIdx < 0) return nullptr;

    UButton* Btn = NewObject<UButton>(VBox);
    UTextBlock* Txt = Btn ? NewObject<UTextBlock>(Btn) : nullptr;
    if (!Btn || !Txt) return nullptr;

    Btn->SetStyle(RefBtn->WidgetStyle);
    Btn->SetColorAndOpacity(RefBtn->ColorAndOpacity);
    Btn->SetBackgroundColor(RefBtn->BackgroundColor);
    Btn->SetClickMethod(EButtonClickMethod::DownAndUp);
    Btn->SetTouchMethod(EButtonTouchMethod::DownAndUp);
    Btn->SetVisibility(ESlateVisibility::Visible);

    UTextBlock* RefTxt = FindFirstTextBlock(RefBtn);
    if (RefTxt) {
        Txt->SetFont(RefTxt->Font);
        Txt->SetColorAndOpacity(FSlateColor(TextColor));
        Txt->SetShadowOffset(RefTxt->ShadowOffset);
        Txt->SetShadowColorAndOpacity(RefTxt->ShadowColorAndOpacity);
        Txt->SetJustification(GetTextJustify(RefTxt));
    } else {
        Txt->SetFont(VotvFont(18, false));
        Txt->SetColorAndOpacity(FSlateColor(TextColor));
        Txt->SetShadowOffset(FVector2D(2.f, 2.f));
        Txt->SetShadowColorAndOpacity(FLinearColor::Black);
        Txt->SetJustification(ETextJustify::Left);
    }
    Txt->SetText(U8Text(LabelUtf8));

    Btn->SetContent(Txt);
    if (UButtonSlot* BS = Cast<UButtonSlot>(Txt->Slot)) {
        if (UButtonSlot* RefBS = RefTxt ? Cast<UButtonSlot>(RefTxt->Slot) : nullptr) {
            BS->SetPadding(RefBS->Padding);
            BS->SetHorizontalAlignment(RefBS->HorizontalAlignment);
            BS->SetVerticalAlignment(RefBS->VerticalAlignment);
        } else {
            BS->SetPadding(FMargin(0.f));
            BS->SetHorizontalAlignment(HAlign_Fill);
            BS->SetVerticalAlignment(VAlign_Center);
        }
    }

    Btn->OnClicked.RemoveDynamic(HookObj, &UVotVMobileSettingsHook::HandleClicked);
    Btn->OnClicked.AddDynamic(HookObj, &UVotVMobileSettingsHook::HandleClicked);

    VBoxChildSnapshot TemplateLayout;
    if (UVerticalBoxSlot* RS = Cast<UVerticalBoxSlot>(RefBtn->Slot)) {
        TemplateLayout.Padding = RS->Padding;
        TemplateLayout.HAlign = RS->HorizontalAlignment;
        TemplateLayout.VAlign = RS->VerticalAlignment;
        TemplateLayout.Size = RS->Size;
    }
    InsertWidgetInVBox(VBox, Btn, TargetIdx, TemplateLayout);
    return Btn;
}

void AttachMenuWidget(UUserWidget* Menu) {
    if (!IsValid(Menu) || Menu->IsPendingKillOrUnreachable() || !Menu->IsInViewport()) return;
    if (!Menu->GetClass()->GetName().StartsWith(TEXT("ui_menu"))) return;

    const bool bIsPause = ReadBoolProp(Menu, TEXT("isPause"), false);
    UTextBlock* TxtVer = Cast<UTextBlock>(ReadObjectProp(Menu, TEXT("txt_version")));
    if (!g_ui.votvFontObject.IsValid() && TxtVer && TxtVer->Font.FontObject) {
        g_ui.votvFontObject = TxtVer->Font.FontObject;
    }

    const bool bIsRu = IsCoopRussian();
    if (!bIsPause) {
        UButton* BtnStart = Cast<UButton>(ReadObjectProp(Menu, TEXT("button_start")));
        if (g_ui.hookedMainMenu.Get() != Menu || !g_ui.mainMpBtn.IsValid() || !g_ui.mainMpBtn->GetParent()) {
            if (BtnStart) {
                if (UButton* Created = InjectMultiplayerButtonAbove(
                        Menu, BtnStart, CoopU8(u8"Мультиплеер", "Multiplayer"), g_ui.mainMenuHook.Get())) {
                    g_ui.hookedMainMenu = Menu;
                    g_ui.mainMpBtn = Created;
                    g_ui.lastMainMpBtnRussian = bIsRu;
                    UE_LOGI("coop_touch_ui: injected 'Multiplayer' UButton into MainMenu=%p", Menu);
                }
            }
        } else if (g_ui.lastMainMpBtnRussian != bIsRu) {
            if (UTextBlock* MpTxt = FindFirstTextBlock(g_ui.mainMpBtn.Get())) {
                MpTxt->SetText(U8Text(CoopU8(u8"Мультиплеер", "Multiplayer")));
            }
            g_ui.lastMainMpBtnRussian = bIsRu;
        }

        if (Menu->IsVisible() && BtnStart && g_ui.supportMenuHook.IsValid() &&
            (g_ui.hookedMainMenu.Get() != Menu || !g_ui.mainSupportBtn.IsValid() || !g_ui.mainSupportBtn->GetParent())) {
            if (UButton* Created = InjectMenuButtonBeforeLastVisible(
                    Menu, BtnStart, CoopU8(u8"Поддержать порт", "Support Port"),
                    g_ui.supportMenuHook.Get(), VotvSrgb(0xFF, 0xCC, 0x66))) {
                g_ui.hookedMainMenu = Menu;
                g_ui.mainSupportBtn = Created;
                g_ui.lastMainSupportBtnRussian = bIsRu;
                UE_LOGI("coop_touch_ui: injected 'Support Port' UButton into MainMenu=%p", Menu);
            }
        } else if (g_ui.mainSupportBtn.IsValid() && g_ui.lastMainSupportBtnRussian != bIsRu) {
            if (UTextBlock* SupTxt = FindFirstTextBlock(g_ui.mainSupportBtn.Get())) {
                SupTxt->SetText(U8Text(CoopU8(u8"Поддержать порт", "Support Port")));
            }
            g_ui.lastMainSupportBtnRussian = bIsRu;
        }

        if (TxtVer && (g_ui.hookedVerMenu.Get() != Menu || !g_ui.mainVerTxt.IsValid() || !g_ui.mainVerTxt->GetParent())) {
            UPanelWidget* RowPanel = TxtVer->GetParent();
            UVerticalBox* VBox = RowPanel ? Cast<UVerticalBox>(RowPanel->GetParent()) : nullptr;
            if (VBox) {
                UTextBlock* VerTxt = NewObject<UTextBlock>(VBox);
                if (VerTxt) {
                    VerTxt->SetFont(TxtVer->Font);
                    VerTxt->SetShadowOffset(TxtVer->ShadowOffset);
                    VerTxt->SetShadowColorAndOpacity(TxtVer->ShadowColorAndOpacity);
                    VerTxt->SetJustification(GetTextJustify(TxtVer));
                    bool outdated = false;
                    std::string line = coop::session_manager::LatestVersionLine(&outdated);
                    if (line.empty()) line = coop::session_manager::DisplayVersion();
                    VerTxt->SetText(StdText(line));
                    VerTxt->SetColorAndOpacity(FSlateColor(outdated ? VotvSrgb(0xFF, 0xBC, 0x00) : VotvSrgb(0xFF, 0xFF, 0xFF)));

                    VBoxChildSnapshot TemplateLayout;
                    if (UVerticalBoxSlot* RS = Cast<UVerticalBoxSlot>(RowPanel->Slot)) {
                        TemplateLayout.Padding = RS->Padding;
                        TemplateLayout.HAlign = RS->HorizontalAlignment;
                        TemplateLayout.VAlign = RS->VerticalAlignment;
                        TemplateLayout.Size = RS->Size;
                    }
                    InsertWidgetInVBox(VBox, VerTxt, 0, TemplateLayout);
                    g_ui.hookedVerMenu = Menu;
                    g_ui.mainVerTxt = VerTxt;
                    g_ui.lastVerLine = line;
                    g_ui.lastVerOutdated = outdated;
                    UE_LOGI("coop_touch_ui: injected version label '%s' above txt_version", line.c_str());
                }
            }
        } else if (g_ui.mainVerTxt.IsValid()) {
            bool outdated = false;
            std::string line = coop::session_manager::LatestVersionLine(&outdated);
            if (line.empty()) line = coop::session_manager::DisplayVersion();
            if (line != g_ui.lastVerLine) {
                g_ui.lastVerLine = line;
                g_ui.mainVerTxt->SetText(StdText(line));
            }
            if (outdated != g_ui.lastVerOutdated) {
                g_ui.lastVerOutdated = outdated;
                g_ui.mainVerTxt->SetColorAndOpacity(FSlateColor(outdated ? VotvSrgb(0xFF, 0xBC, 0x00) : VotvSrgb(0xFF, 0xFF, 0xFF)));
            }
        }
    } else {
        const TCHAR* AnchorNames[] = {
            TEXT("button_Save"),
            TEXT("button_settings"),
            TEXT("button_Menu"),
            TEXT("button_resume")
        };
        UButton* AnchorBtn = nullptr;
        for (const TCHAR* Name : AnchorNames) {
            if (UButton* Cand = Cast<UButton>(ReadObjectProp(Menu, Name))) {
                if (Cast<UVerticalBox>(Cand->GetParent())) {
                    AnchorBtn = Cand;
                    break;
                }
            }
        }

        if (g_ui.hookedPauseMenu.Get() != Menu || !g_ui.pauseMpBtn.IsValid() || !g_ui.pauseMpBtn->GetParent()) {
            if (AnchorBtn) {
                if (UButton* Created = InjectMultiplayerButtonAbove(
                        Menu, AnchorBtn, CoopU8(u8"Мультиплеер", "Multiplayer"), g_ui.pauseMenuHook.Get())) {
                    g_ui.hookedPauseMenu = Menu;
                    g_ui.pauseMpBtn = Created;
                    g_ui.lastPauseMpBtnRussian = bIsRu;
                    UE_LOGI("coop_touch_ui: injected 'Multiplayer' UButton into PauseMenu=%p", Menu);
                }
            }
        } else if (g_ui.lastPauseMpBtnRussian != bIsRu) {
            if (UTextBlock* MpTxt = FindFirstTextBlock(g_ui.pauseMpBtn.Get())) {
                MpTxt->SetText(U8Text(CoopU8(u8"Мультиплеер", "Multiplayer")));
            }
            g_ui.lastPauseMpBtnRussian = bIsRu;
        }

        if (AnchorBtn && g_ui.supportMenuHook.IsValid() &&
            (g_ui.hookedPauseMenu.Get() != Menu || !g_ui.pauseSupportBtn.IsValid() || !g_ui.pauseSupportBtn->GetParent())) {
            UButton* BtnMenu = Cast<UButton>(ReadObjectProp(Menu, TEXT("button_Menu")));
            if (BtnMenu || Menu->IsVisible()) {
                if (UButton* Created = InjectMenuButtonBeforeLastVisible(
                        Menu, AnchorBtn, CoopU8(u8"Поддержать порт", "Support Port"),
                        g_ui.supportMenuHook.Get(), VotvSrgb(0xFF, 0xCC, 0x66), BtnMenu)) {
                    g_ui.hookedPauseMenu = Menu;
                    g_ui.pauseSupportBtn = Created;
                    g_ui.lastPauseSupportBtnRussian = bIsRu;
                    UE_LOGI("coop_touch_ui: injected 'Support Port' UButton into PauseMenu=%p", Menu);
                }
            }
        } else if (g_ui.pauseSupportBtn.IsValid() && g_ui.lastPauseSupportBtnRussian != bIsRu) {
            if (UTextBlock* SupTxt = FindFirstTextBlock(g_ui.pauseSupportBtn.Get())) {
                SupTxt->SetText(U8Text(CoopU8(u8"Поддержать порт", "Support Port")));
            }
            g_ui.lastPauseSupportBtnRussian = bIsRu;
        }
    }
}

void PollMenuWidgets(uint64_t nowMs) {
    if (!ue_wrap::game_thread::IsGameThread()) return;

    if (!g_ui.votvFontObject.IsValid() && g_ui.fontProbeAttempts < 4 &&
        (g_ui.lastFontProbeMs == 0 || (nowMs - g_ui.lastFontProbeMs) >= 2000ULL)) {
        g_ui.lastFontProbeMs = nowMs;
        ++g_ui.fontProbeAttempts;
        if (UObject* FontUi = LoadObject<UObject>(nullptr, TEXT("/Game/main/fonts/font_ui.font_ui"))) {
            g_ui.votvFontObject = FontUi;
        } else if (UObject* FontTerm = LoadObject<UObject>(nullptr, TEXT("/Game/main/fonts/font_terminal.font_terminal"))) {
            g_ui.votvFontObject = FontTerm;
        }
    }

    if (nowMs - g_ui.lastMenuPollMs >= 250ULL) {
        g_ui.lastMenuPollMs = nowMs;

        if (!g_ui.mainMenuHook.IsValid()) {
            g_ui.mainMenuHook.Reset(NewObject<UVotVMobileSettingsHook>(GetTransientPackage()));
            g_ui.mainMenuHook->OnClickedCallback = []() {
                if (!g_ui.initialized) return;
                UE_LOGI("coop_touch_ui: MainMenu 'Мультиплеер' clicked (tab=%d)", g_ui.activeTab);
                SetOpen(true);
            };
        }
        if (!g_ui.pauseMenuHook.IsValid()) {
            g_ui.pauseMenuHook.Reset(NewObject<UVotVMobileSettingsHook>(GetTransientPackage()));
            g_ui.pauseMenuHook->OnClickedCallback = []() {
                if (!g_ui.initialized) return;
                if (IsRunningSafe()) g_ui.activeTab = 3;
                UE_LOGI("coop_touch_ui: PauseMenu 'Мультиплеер' clicked (running=%d -> tab=%d)",
                        IsRunningSafe() ? 1 : 0, g_ui.activeTab);
                SetOpen(true);
            };
        }
        if (!g_ui.supportMenuHook.IsValid()) {
            g_ui.supportMenuHook.Reset(NewObject<UVotVMobileSettingsHook>(GetTransientPackage()));
            g_ui.supportMenuHook->OnClickedCallback = []() {
                if (!g_ui.initialized) return;
                UE_LOGI("coop_touch_ui: Menu 'Поддержать порт' clicked");
                g_ui.open = false;
                g_ui.supportOpen = true;
            };
        }

        if (ue_wrap::world_identity::CurrentWorldKind() == ue_wrap::world_identity::WorldKind::Gameplay) {
            UUserWidget* PauseMenu = Cast<UUserWidget>(
                reinterpret_cast<UObject*>(coop::multiplayer_menu::GamemodeMenu()));
            if (PauseMenu) {
                AttachMenuWidget(PauseMenu);
            }
        } else if (g_ui.hookedMainMenu.IsValid() && g_ui.mainMpBtn.IsValid() && g_ui.mainMpBtn->GetParent() &&
                   g_ui.hookedMainMenu->IsInViewport()) {
            AttachMenuWidget(g_ui.hookedMainMenu.Get());
        } else {
            for (TObjectIterator<UUserWidget> It; It; ++It) {
                AttachMenuWidget(*It);
            }
        }
    }

    if (g_ui.votvFontObject.IsValid() && g_ui.rootOverlay.IsValid() && !g_ui.builtWithVotvFont) {
        UE_LOGI("coop_touch_ui: VotV pixel font ready -> rebuilding Slate overlay");
        RebuildOverlayTree();
    }
}

}  // namespace

void Init(const HostCallbacks& cb) {
    if (g_ui.initialized) return;
    g_ui.cb = cb;
    g_ui.localLanIp = DetectLocalLanIp();
    LoadLastDirectAddr();
    coop::net::master_slots::Init();
    VotVMobileInputGuard::SetCoopOverlayHitTest(&HitTestPoint);
    VotVMobileInputGuard::SetCoopOverlayOpenFn(&IsOpen);
    VotVMobileInputGuard::SetCoopPauseMenuOpenFn(&IsPauseMenuOpen);
    VotVMobileInputGuard::SetCoopPauseMenuCloseFn(&TryClosePauseMenu);
    g_ui.initialized = true;
    UE_LOGI("coop_touch_ui: initialized (lanIp=%s)", g_ui.localLanIp.c_str());
}

void Tick() {
    if (!g_ui.initialized) return;

#if UE_BUILD_SHIPPING
    const double nowSec = FPlatformTime::Seconds();
    if (g_ui.prevFrameSec > 0.0) {
        const double dt = nowSec - g_ui.prevFrameSec;
        if (dt > 0.001 && dt < 2.0) {
            const double instFps = 1.0 / dt;
            g_ui.emaFps = (g_ui.emaFps <= 0.0) ? instFps : (g_ui.emaFps * 0.88 + instFps * 0.12);
        }
    }
    g_ui.prevFrameSec = nowSec;
#endif

    const uint64_t nowMs = ue_wrap::bridge::MonotonicMs();
    PollMenuWidgets(nowMs);
    EnsureAttachedToViewport();

    const bool runningNow = IsRunningSafe();
    ui::coop_touch_hud::TickUnread(runningNow, g_ui.open && g_ui.activeTab == 3);
    if (ui::coop_touch_extras::TickSkinResolve(g_ui.open && g_ui.activeTab == 4)) {
        g_ui.pendingExtrasRebuild = true;
    }

    if (nowMs - g_ui.lastIpProbeMs >= 5000ULL) {
        g_ui.lastIpProbeMs = nowMs;
        g_ui.localLanIp = DetectLocalLanIp();
    }

    const bool noticeNow = coop::join_progress::NoticePending();
    if (noticeNow && !g_ui.lastNoticePending) {
        ClearJoinPasswordBox();
        coop::session_manager::SetJoinPassword("");
        coop::join_progress::Notice n{};
        if (coop::join_progress::PeekNotice(n)) {
            const auto& info = coop::net::Describe(n.code);
            g_ui.inlineFeedback = std::string("[") + (info.id ? info.id : "ERR") + "] " +
                                  (info.text ? info.text : "");
        }
    }
    g_ui.lastNoticePending = noticeNow;

    if (g_ui.open) {
        const uint64_t gen = coop::session_manager::RowsGeneration();
        if (gen != g_ui.lastRowsGen) {
            g_ui.lastRowsGen = gen;
            coop::session_manager::CopyRows(g_ui.cachedRows, &g_ui.cachedMasterUrl);
            if (g_ui.activeTab == 0) {
                RebuildBrowserList();
            }
        }
        const int selIdx = coop::net::master_slots::SelectedIndex();
        if (selIdx != g_ui.lastSelectedMasterIdx) {
            RebuildMasterTabs();
        }
        if (g_ui.activeTab == 2) {
            std::vector<ue_wrap::save_browser::SaveInfo> tmpSaves;
            const uint64_t rev = ue_wrap::save_browser::CopySaves(tmpSaves);
            if (rev != g_ui.lastSaveRev) {
                RebuildSaveOptions(false);
            }
        }
        if (g_ui.activeTab == 4 && ((runningNow && IsHostSafe()) != g_ui.lastExtrasHosting)) {
            g_ui.pendingExtrasRebuild = true;
        }
        if (g_ui.pendingExtrasRebuild) {
            g_ui.pendingExtrasRebuild = false;
            const bool rescan = g_ui.needRescanSkins;
            g_ui.needRescanSkins = false;
            if (g_ui.activeTab == 4) {
                RebuildExtrasTab(rescan);
            } else if (g_ui.activeTab == 3) {
                RebuildRosterAndChat(true, false);
            }
        }
        if (g_ui.activeTab == 3) {
            const bool doRoster = (nowMs - g_ui.lastRosterRebuildMs) >= 1000ULL;
            if (doRoster) g_ui.lastRosterRebuildMs = nowMs;
            RebuildRosterAndChat(doRoster, false);
        }
    }
}

void Shutdown() {
    if (!g_ui.initialized) return;
    VotVMobileInputGuard::SetCoopOverlayHitTest(nullptr);
    VotVMobileInputGuard::SetCoopOverlayOpenFn(nullptr);
    VotVMobileInputGuard::SetCoopPauseMenuOpenFn(nullptr);
    VotVMobileInputGuard::SetCoopPauseMenuCloseFn(nullptr);
    coop::chat_feed::SetChatOpen(false);
    g_ui.open = false;
    g_ui.supportOpen = false;
#if UE_BUILD_SHIPPING
    g_ui.prevFrameSec = 0.0;
    g_ui.emaFps = 0.0;
#endif
    g_ui.nickInput.Reset();
    g_ui.passwordInput.Reset();
    g_ui.directAddrInput.Reset();
    g_ui.hostNameInput.Reset();
    g_ui.hostPassInput.Reset();
    g_ui.chatInput.Reset();
    g_ui.masterTabsRow.Reset();
    g_ui.browserListBox.Reset();
    g_ui.detailsBox.Reset();
    g_ui.hostSavesBox.Reset();
    g_ui.rosterListBox.Reset();
    g_ui.chatListBox.Reset();
    g_ui.sessionHostHeaderBox.Reset();
    g_ui.extrasBox.Reset();
    if (g_ui.viewport.IsValid() && g_ui.rootOverlay.IsValid()) {
        g_ui.viewport->RemoveViewportWidgetContent(g_ui.rootOverlay.ToSharedRef());
    }
    g_ui.mainMenuHook.Reset();
    g_ui.pauseMenuHook.Reset();
    g_ui.supportMenuHook.Reset();
    g_ui.hookedMainMenu.Reset();
    g_ui.mainMpBtn.Reset();
    g_ui.mainSupportBtn.Reset();
    g_ui.hookedPauseMenu.Reset();
    g_ui.pauseMpBtn.Reset();
    g_ui.pauseSupportBtn.Reset();
    g_ui.hookedVerMenu.Reset();
    g_ui.mainVerTxt.Reset();
    g_ui.votvFontObject.Reset();
    g_ui.viewport.Reset();
    g_ui.rootOverlay.Reset();
    g_ui.backdropWidget.Reset();
    g_ui.supportBackdropWidget.Reset();
    g_ui.badgeWidget.Reset();
    g_ui.tgBadgeWidget.Reset();
    g_ui.panelWidget.Reset();
    g_ui.supportModalWidget.Reset();
    g_ui.statusBannerWidget.Reset();
    g_ui.noticeModalWidget.Reset();
    g_ui.initialized = false;
}

bool IsOpen() { return g_ui.open || g_ui.supportOpen; }

bool IsPauseMenuOpen() {
    UUserWidget* Menu = g_ui.hookedPauseMenu.Get();
    if (!IsValid(Menu)) {
        Menu = Cast<UUserWidget>(reinterpret_cast<UObject*>(coop::multiplayer_menu::PauseMenu()));
    }
    return IsValid(Menu) && Menu->IsInViewport() && Menu->IsVisible();
}

bool TryClosePauseMenu() {
    if (!ue_wrap::game_thread::IsGameThread()) return false;
    if (g_ui.supportOpen) {
        g_ui.supportOpen = false;
        UE_LOGI("coop_touch_ui: TryClosePauseMenu closed Support Port modal");
        return true;
    }
    UUserWidget* Menu = g_ui.hookedPauseMenu.Get();
    if (!IsValid(Menu)) {
        Menu = Cast<UUserWidget>(reinterpret_cast<UObject*>(coop::multiplayer_menu::PauseMenu()));
    }
    if (!IsValid(Menu) || !Menu->IsInViewport() || !Menu->IsVisible()) return false;

    auto RestoreMenuFocus = [Menu]() {
        if (UWorld* W = Menu->GetWorld()) {
            if (APlayerController* PC = W->GetFirstPlayerController()) {
                FInputModeUIOnly Mode;
                Mode.SetWidgetToFocus(Menu->TakeWidget());
                PC->SetInputMode(Mode);
            }
        }
    };

    UWidgetSwitcher* Switcher = Cast<UWidgetSwitcher>(ReadObjectProp(Menu, TEXT("switcher_widgets")));
    if (UObject* SubWidget = ReadObjectProp(Menu, TEXT("widgetEnter"))) {
        if (IsValid(SubWidget)) {
            bool closedViaResume = false;
            if (UFunction* SubResumeFn = SubWidget->FindFunction(TEXT("resume"))) {
                if (SubResumeFn->ParmsSize == 0) {
                    SubWidget->ProcessEvent(SubResumeFn, nullptr);
                    closedViaResume = true;
                }
            }
            if (!closedViaResume) {
                if (UButton* SubBack = Cast<UButton>(ReadObjectProp(SubWidget, TEXT("button_back")))) {
                    SubBack->OnClicked.Broadcast();
                } else if (Switcher) {
                    Switcher->SetActiveWidgetIndex(0);
                }
            }
            if (!Switcher || Switcher->GetActiveWidgetIndex() == 0) {
                if (FObjectProperty* Prop = FindFProperty<FObjectProperty>(Menu->GetClass(), TEXT("widgetEnter"))) {
                    Prop->SetObjectPropertyValue_InContainer(Menu, nullptr);
                }
                RestoreMenuFocus();
            }
            UE_LOGI("coop_touch_ui: TryClosePauseMenu closed submenu widgetEnter=%p (switcherIdx=%d) on %p",
                    SubWidget, Switcher ? Switcher->GetActiveWidgetIndex() : -1, Menu);
            return true;
        }
    }

    if (Switcher && Switcher->GetActiveWidgetIndex() != 0) {
        if (UButton* BtnBack = Cast<UButton>(ReadObjectProp(Menu, TEXT("button_back")))) {
            BtnBack->OnClicked.Broadcast();
        } else {
            Switcher->SetActiveWidgetIndex(0);
        }
        RestoreMenuFocus();
        UE_LOGI("coop_touch_ui: TryClosePauseMenu returned switcher_widgets to root on %p", Menu);
        return true;
    }

    if (UWidget* ExitConfirm = Cast<UWidget>(ReadObjectProp(Menu, TEXT("umg_exitConfirm")))) {
        if (IsValid(ExitConfirm) && ExitConfirm->IsVisible()) {
            ExitConfirm->SetVisibility(ESlateVisibility::Collapsed);
            RestoreMenuFocus();
            UE_LOGI("coop_touch_ui: TryClosePauseMenu hid umg_exitConfirm on %p", Menu);
            return true;
        }
    }

    if (UButton* BtnResume = Cast<UButton>(ReadObjectProp(Menu, TEXT("button_resume")))) {
        BtnResume->OnClicked.Broadcast();
        UE_LOGI("coop_touch_ui: TryClosePauseMenu clicked button_resume on %p", Menu);
        return true;
    }
    if (UFunction* ResumeFn = Menu->FindFunction(TEXT("resume"))) {
        if (ResumeFn->ParmsSize == 0) {
            Menu->ProcessEvent(ResumeFn, nullptr);
            UE_LOGI("coop_touch_ui: TryClosePauseMenu invoked resume() on %p", Menu);
            return true;
        }
    }
    return false;
}

void SetOpen(bool open) {
    g_ui.open = open;
    if (open) {
        g_ui.supportOpen = false;
    } else {
        g_ui.supportOpen = false;
    }
    coop::chat_feed::SetChatOpen(open && g_ui.activeTab == 3 && IsRunningSafe());
    if (!open) {
        if (FSlateApplication::IsInitialized()) {
            FSlateApplication::Get().ClearKeyboardFocus(EFocusCause::SetDirectly);
        }
        return;
    }
    if (!g_ui.autoRefreshedOnce) {
        g_ui.autoRefreshedOnce = true;
        coop::session_manager::Refresh();
    }
    if (g_ui.activeTab == 0) {
        RebuildMasterTabs();
        RebuildBrowserList();
    } else if (g_ui.activeTab == 2) {
        RebuildSaveOptions(true);
    } else if (g_ui.activeTab == 3) {
        RebuildRosterAndChat(true, true);
    } else if (g_ui.activeTab == 4) {
        RebuildExtrasTab(false);
    }
}

}  // namespace ui::coop_touch_ui
