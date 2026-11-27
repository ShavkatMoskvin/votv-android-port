// coop/server_profile/server_profile.cpp -- the hosted server's folder: Android POSIX/bridge port.

#include "coop/server_profile/server_profile.h"

#include "coop/config/config.h"
#include "coop/config/config_registry.h"
#include "coop/mod_data/legacy_note.h"

#include "ue_wrap/core/log.h"
#include "ue_wrap/core/paths.h"
#include "ue_wrap/core/ue_bridge.h"

namespace coop::server_profile {
namespace {

constexpr size_t kMaxIdBytes = 24;
constexpr const char* kFallbackId = "server";

bool IsDeviceName(std::string_view s) {
    if (s == "con" || s == "prn" || s == "aux" || s == "nul") return true;
    if (s.size() == 4 && (s.substr(0, 3) == "com" || s.substr(0, 3) == "lpt")) {
        return s[3] >= '1' && s[3] <= '9';
    }
    return false;
}

bool IsIdByte(char c) {
    return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-';
}

}  // namespace

std::wstring ServersDir() {
    const std::wstring data = ue_wrap::paths::ModDataDir();
    if (data.empty()) return {};
#if defined(_WIN32)
    return data + L"\\multivoid_servers";
#else
    return data + L"/multivoid_servers";
#endif
}

bool IsValidId(std::string_view id) {
    if (id.empty() || id.size() > kMaxIdBytes) return false;
    if (id.front() == '-' || id.back() == '-') return false;
    for (char c : id) {
        if (!IsIdByte(c)) return false;
    }
    return !IsDeviceName(id);
}

std::string IdFromName(std::string_view nameUtf8) {
    std::string out;
    bool pendingDash = false;
    for (unsigned char u : nameUtf8) {
        char c = 0;
        if (u >= 'A' && u <= 'Z') c = static_cast<char>(u + ('a' - 'A'));
        else if ((u >= 'a' && u <= 'z') || (u >= '0' && u <= '9')) c = static_cast<char>(u);
        if (c == 0) {
            pendingDash = true;
            continue;
        }
        if (pendingDash && !out.empty()) out.push_back('-');
        pendingDash = false;
        out.push_back(c);
    }
    if (out.size() > kMaxIdBytes) out.resize(kMaxIdBytes);
    while (!out.empty() && out.back() == '-') out.pop_back();
    if (out.empty()) return kFallbackId;
    if (IsDeviceName(out)) out += "-server";
    return out;
}

HostingId IdForHosting(std::string_view hostNickUtf8) {
    HostingId h;
    h.rowText = coop::config::ResolveString(coop::config_registry::rows::net_server);
    if (h.rowText.empty()) {
        h.id = IdFromName(hostNickUtf8);
        h.fromNick = true;
    } else if (IsValidId(h.rowText)) {
        h.id = h.rowText;
    } else {
        h.id = IdFromName(h.rowText);
        h.handTyped = true;
    }
    return h;
}

std::wstring EnsureHosted(std::string_view hostNickUtf8) {
    coop::legacy_note::Once(coop::legacy_note::LegacyFile::Servers, L"multivoid_servers");

    const HostingId h = IdForHosting(hostNickUtf8);
    const std::string& id = h.id;

    if (h.fromNick) {
        switch (coop::config::SetValue(coop::config_registry::rows::net_server, id.c_str())) {
        case coop::config::SetResult::Saved:
            UE_LOGI("server: net.server set to '%s' (the first host start)", id.c_str());
            break;
        case coop::config::SetResult::HeldNotSaved:
            UE_LOGW("server: net.server='%s' could not be saved to multivoid.ini; this session uses it",
                    id.c_str());
            break;
        case coop::config::SetResult::Refused:
            UE_LOGE("server: net.server='%s' was refused by the config -- no server folder this session",
                    id.c_str());
            return {};
        }
    }
    if (h.handTyped) {
        UE_LOGW("server: net.server='%s' is not a server id (a-z, 0-9 and '-', at most 24); hosting '%s' "
                "-- write that in multivoid.ini to silence this",
                h.rowText.c_str(), id.c_str());
    }

    const std::wstring root = ServersDir();
    if (root.empty()) {
        UE_LOGE("server: the mod has no data folder, so no server folder for '%s' -- this session's "
                "server stores live in memory and are not saved",
                id.c_str());
        return {};
    }

    const std::wstring wid = ue_wrap::bridge::Utf8ToWideLossy(id.data(), id.size());
    const wchar_t sep = ue_wrap::bridge::PathSeparatorChar() == '/' ? L'/' : L'\\';
    const std::wstring dir =
        (root.back() == L'/' || root.back() == L'\\') ? (root + wid) : (root + sep + wid);

    bool wasDir = false;
    uint64_t sz = 0;
    int64_t ms = 0, mns = 0;
    const bool existed = ue_wrap::bridge::StatWidePath(dir, wasDir, sz, ms, mns) && wasDir;

    ue_wrap::bridge::EnsureDirTreeWide(dir);
    bool isDir = false;
    if (!ue_wrap::bridge::StatWidePath(dir, isDir, sz, ms, mns) || !isDir) {
        UE_LOGE("server: could not create %s -- this session's server stores will not persist",
                ue_wrap::bridge::WideToUtf8(dir).c_str());
        return {};
    }
    UE_LOGI("server: hosting '%s' at %s (%s)", id.c_str(),
            ue_wrap::bridge::WideToUtf8(dir).c_str(), existed ? "existing" : "created");
    return dir;
}

}  // namespace coop::server_profile
