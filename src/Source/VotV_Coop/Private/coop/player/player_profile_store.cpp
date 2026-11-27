// coop/player/player_profile_store.cpp -- see coop/player/player_profile_store.h (Android bridge file I/O).

#include "coop/player/player_profile_store.h"

#include "coop/net/blob_chunks.h"
#include "coop/save/save_transfer.h"
#include "coop/session/player_handshake.h"
#include "coop/text/utf8_codec.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/paths.h"
#include "ue_wrap/core/ue_bridge.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <unordered_map>
#include <unordered_set>

namespace coop::player_profile_store {
namespace {

struct Held {
    std::vector<uint8_t> blob;
    std::string          nick;
    uint64_t             hash = 0;
    bool                 changed = false;
    std::vector<uint8_t> atGather;
    std::string          nickAtGather;
    bool                 uncut = false;
};
std::unordered_map<std::string, Held> g_held;
std::unordered_set<std::string> g_quarantined;

std::wstring g_setSlot;
uint32_t g_heldForSerial = 0;

std::wstring JoinPath(const std::wstring& dir, const std::wstring& leaf) {
    if (dir.empty()) return {};
    const wchar_t sep = ue_wrap::bridge::PathSeparatorChar() == '/' ? L'/' : L'\\';
    return (dir.back() == L'/' || dir.back() == L'\\') ? (dir + leaf) : (dir + sep + leaf);
}

bool PathExists(const std::wstring& p, bool* outIsDir = nullptr) {
    bool isDir = false;
    uint64_t sz = 0;
    int64_t s = 0, ns = 0;
    if (!ue_wrap::bridge::StatWidePath(p, isDir, sz, s, ns)) return false;
    if (outIsDir) *outIsDir = isDir;
    return true;
}

void DropHeldOfAnotherWorld() {
    const uint32_t serial = coop::save_transfer::HostSlotSerial();
    if (serial == g_heldForSerial) return;
    if (!g_held.empty()) {
        UE_LOGI("player_profile: another world was loaded to host -- %zu held profile(s) of the "
                "previous one dropped", g_held.size());
    }
    g_held.clear();
    g_quarantined.clear();
    g_setSlot = coop::save_transfer::HostSlot();
    g_heldForSerial = serial;
}

std::wstring SlotDir(const std::wstring& slot) {
    if (slot.empty() || slot == L"." || slot == L".." ||
        slot.find_first_of(L"\\/:*?\"<>|") != std::wstring::npos) {
        return {};
    }
    const std::wstring base = ue_wrap::paths::ExeDir();
    if (base.empty()) return {};
    return JoinPath(JoinPath(base, L"coop_players"), slot);
}

std::wstring PlayerFilePath(const std::string& guid) {
    if (!coop::player_handshake::IsValidGuid(guid)) return {};
    const std::wstring dir = SlotDir(g_setSlot);
    if (dir.empty()) return {};
    return JoinPath(dir, std::wstring(guid.begin(), guid.end()) + L".json");
}

bool IsProfileFileName(std::wstring name) {
    if (name.size() > 4 && name.compare(name.size() - 4, 4, L".bak") == 0) name.resize(name.size() - 4);
    if (name.size() != 32 + 5 || name.compare(32, 5, L".json") != 0) return false;
    std::string guid;
    for (size_t i = 0; i < 32; ++i) {
        if (name[i] > 0x7F) return false;
        guid.push_back(static_cast<char>(name[i]));
    }
    return coop::player_handshake::IsValidGuid(guid);
}

bool ProfileFilesIn(const std::wstring& dir, std::vector<std::wstring>& outNames) {
    outNames.clear();
    std::vector<ue_wrap::bridge::DirEntryInfo> entries;
    if (!ue_wrap::bridge::ListDirWide(dir, entries)) return false;
    for (const auto& de : entries) {
        if (de.isRegular && IsProfileFileName(de.name)) {
            outNames.push_back(de.name);
        }
    }
    return true;
}

std::string Hex(const std::vector<uint8_t>& b) {
    static const char k[] = "0123456789abcdef";
    std::string s;
    s.reserve(b.size() * 2);
    for (uint8_t c : b) { s.push_back(k[c >> 4]); s.push_back(k[c & 0xF]); }
    return s;
}

bool UnHex(const std::string& s, std::vector<uint8_t>& out) {
    if (s.size() & 1) return false;
    auto nib = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    out.clear();
    out.reserve(s.size() / 2);
    for (size_t i = 0; i < s.size(); i += 2) {
        const int hi = nib(s[i]), lo = nib(s[i + 1]);
        if (hi < 0 || lo < 0) return false;
        out.push_back(static_cast<uint8_t>((hi << 4) | lo));
    }
    return true;
}

bool JsonStr(const std::string& doc, const char* key, std::string& out) {
    std::string needle = std::string("\"") + key + "\":\"";
    const size_t k = doc.find(needle);
    if (k == std::string::npos) return false;
    const size_t v = k + needle.size();
    const size_t e = doc.find('"', v);
    if (e == std::string::npos) return false;
    out = doc.substr(v, e - v);
    return true;
}

bool ParseBlobFile(const std::wstring& file, std::vector<uint8_t>& outBlob) {
    bool isDir = false;
    uint64_t sz = 0;
    int64_t ms = 0, mns = 0;
    if (file.empty() || !ue_wrap::bridge::StatWidePath(file, isDir, sz, ms, mns) || isDir) {
        return false;
    }
    std::FILE* f = ue_wrap::bridge::OpenWideFile(file, "rb");
    if (!f) return false;
    std::string doc;
    doc.resize(static_cast<size_t>(sz));
    if (sz > 0) {
        const size_t nread = std::fread(doc.data(), 1, doc.size(), f);
        doc.resize(nread);
    }
    std::fclose(f);

    std::string magic;
    if (!JsonStr(doc, "magic", magic) || magic != "VCPI") {
        UE_LOGW("player_profile: '%s' missing/bad magic -- treating as corrupt",
                ue_wrap::bridge::WideToUtf8(file).c_str());
        return false;
    }
    std::string blobHex, fnvHex;
    if (!JsonStr(doc, "blob", blobHex) || !JsonStr(doc, "fnv", fnvHex)) return false;
    std::vector<uint8_t> blob;
    if (!UnHex(blobHex, blob)) {
        UE_LOGW("player_profile: '%s' blob hex unparseable -- corrupt",
                ue_wrap::bridge::WideToUtf8(file).c_str());
        return false;
    }
    char want[17] = {};
    std::snprintf(want, sizeof(want), "%016llx",
                  static_cast<unsigned long long>(coop::blob_chunks::Fnv64(blob)));
    if (fnvHex != want) {
        UE_LOGW("player_profile: '%s' FNV mismatch (have %s, stored %s) -- corrupt/tampered",
                ue_wrap::bridge::WideToUtf8(file).c_str(), want, fnvHex.c_str());
        return false;
    }
    outBlob = std::move(blob);
    return true;
}

bool ReadFile(const std::string& guid, std::vector<uint8_t>& outBlob) {
    const std::wstring file = PlayerFilePath(guid);
    if (file.empty()) return false;
    if (ParseBlobFile(file, outBlob)) return true;
    const std::wstring bak = file + L".bak";
    if (ParseBlobFile(bak, outBlob)) {
        UE_LOGW("player_profile: recovered guid=%s inventory from .bak (primary corrupt)",
                guid.c_str());
        return true;
    }
    return false;
}

bool WriteFile(const std::string& guid, const std::vector<uint8_t>& blob, const std::string& nickJson) {
    const std::wstring file = PlayerFilePath(guid);
    if (file.empty()) return false;
    if (PathExists(file)) {
        ue_wrap::bridge::CopyFileWide(file, file + L".bak");
    }
    const uint64_t fnv = coop::blob_chunks::Fnv64(blob);
    const long long epoch = std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    char fnvhex[17] = {};
    std::snprintf(fnvhex, sizeof(fnvhex), "%016llx", static_cast<unsigned long long>(fnv));
    std::string json = "{\"magic\":\"VCPI\",\"ver\":1,\"fnv\":\"";
    json += fnvhex;
    json += "\",\"nick\":\"";
    json += nickJson;
    json += "\",\"lastSeen\":";
    json += std::to_string(epoch);
    json += ",\"blob\":\"";
    json += Hex(blob);
    json += "\"}\n";
    const std::wstring tmp = file + L".part";
    std::FILE* f = ue_wrap::bridge::OpenWideFile(tmp, "wb");
    if (!f) {
        UE_LOGE("player_profile: write failed ('%s')", ue_wrap::bridge::WideToUtf8(tmp).c_str());
        return false;
    }
    const size_t written = std::fwrite(json.data(), 1, json.size(), f);
    std::fclose(f);
    if (written != json.size()) {
        UE_LOGE("player_profile: short write ('%s')", ue_wrap::bridge::WideToUtf8(tmp).c_str());
        return false;
    }
    int err = 0;
    if (!ue_wrap::bridge::RenameWideFile(tmp, file, true, &err)) {
        UE_LOGE("player_profile: rename('%s') failed errno=%d",
                ue_wrap::bridge::WideToUtf8(file).c_str(), err);
        return false;
    }
    return true;
}

bool FollowWrittenSlot(const std::wstring& written) {
    if (written == g_setSlot) return true;
    const std::wstring to = SlotDir(written);
    if (!to.empty()) ue_wrap::bridge::EnsureDirTreeWide(to);
    bool toIsDir = false;
    if (to.empty() || !PathExists(to, &toIsDir) || !toIsDir) {
        UE_LOGW("player_profile: the profile directory of the slot '%s' could not be made -- "
                "nothing cut, everything stays for the next save",
                ue_wrap::bridge::WideToUtf8(written).c_str());
        return false;
    }
    if (g_setSlot.empty()) {
        UE_LOGI("player_profile: the world was saved to '%s' and no slot was known for it -- its "
                "profiles stand there from now on, the directory taken as it is",
                ue_wrap::bridge::WideToUtf8(written).c_str());
        g_setSlot = written;
        return true;
    }
    const std::wstring from = SlotDir(g_setSlot);
    bool fromIsDir = false;
    const bool fromExists = !from.empty() && PathExists(from, &fromIsDir);
    if (fromExists && !fromIsDir) {
        UE_LOGE("player_profile: '%s' is not a directory -- nothing cut",
                ue_wrap::bridge::WideToUtf8(from).c_str());
        return false;
    }
    if (from == to) {
        g_setSlot = written;
        return true;
    }
    std::vector<std::wstring> setNames, thereNames;
    if ((fromExists && !ProfileFilesIn(from, setNames)) || !ProfileFilesIn(to, thereNames)) {
        UE_LOGE("player_profile: the profiles under '%s' or '%s' could not be listed -- nothing cut",
                ue_wrap::bridge::WideToUtf8(g_setSlot).c_str(),
                ue_wrap::bridge::WideToUtf8(written).c_str());
        return false;
    }
    auto folded = [](std::wstring name) {
        for (wchar_t& c : name) {
            if (c >= L'A' && c <= L'Z') c = static_cast<wchar_t>(c - L'A' + L'a');
        }
        return name;
    };
    std::unordered_set<std::wstring> copiedFolded;
    for (const std::wstring& leaf : setNames) {
        if (!ue_wrap::bridge::CopyFileWide(JoinPath(from, leaf), JoinPath(to, leaf))) {
            UE_LOGE("player_profile: copying '%s' beside slot '%s' failed -- nothing cut",
                    ue_wrap::bridge::WideToUtf8(leaf).c_str(),
                    ue_wrap::bridge::WideToUtf8(written).c_str());
            return false;
        }
        copiedFolded.insert(folded(leaf));
    }
    size_t removed = 0;
    for (const std::wstring& stale : thereNames) {
        if (!copiedFolded.count(folded(stale)) && ue_wrap::bridge::RemoveWideFile(JoinPath(to, stale))) {
            ++removed;
        }
    }
    UE_LOGI("player_profile: the world was saved to '%s', its profiles stood under '%s' -- %zu "
            "file(s) copied, %zu stale removed",
            ue_wrap::bridge::WideToUtf8(written).c_str(),
            ue_wrap::bridge::WideToUtf8(g_setSlot).c_str(), setNames.size(), removed);
    g_setSlot = written;
    return true;
}

}  // namespace

std::string NickForJson(const std::wstring& nick) {
    std::string s = coop::text::CapUtf8Bytes(coop::text::ToUtf8(nick), coop::text::kNickMaxBytes);
    s.erase(std::remove_if(s.begin(), s.end(),
                           [](char c) { return c == '"' || c == '\\'; }),
            s.end());
    return s;
}

bool Put(const std::string& guid, std::vector<uint8_t> blob, const std::string& nickJson) {
    if (!coop::player_handshake::IsValidGuid(guid)) return false;
    DropHeldOfAnotherWorld();
    if (g_quarantined.count(guid)) return false;
    const uint64_t hash = coop::blob_chunks::Fnv64(blob);
    Held& h = g_held[guid];
    if (h.hash == hash && h.blob == blob) return false;
    h.blob = std::move(blob);
    h.nick = nickJson;
    h.hash = hash;
    h.changed = true;
    return true;
}

Found Get(const std::string& guid, std::vector<uint8_t>& outBlob) {
    DropHeldOfAnotherWorld();
    const auto it = g_held.find(guid);
    if (it != g_held.end()) { outBlob = it->second.blob; return Found::Yes; }
    if (ReadFile(guid, outBlob)) return Found::Yes;
    const std::wstring file = PlayerFilePath(guid);
    const bool onDisk = !file.empty() && (PathExists(file) || PathExists(file + L".bak"));
    return onDisk ? Found::Unreadable : Found::Absent;
}

void Quarantine(const std::string& guid) {
    DropHeldOfAnotherWorld();
    g_held.erase(guid);
    if (g_quarantined.insert(guid).second) {
        UE_LOGE("player_profile: the stored profile of guid=%s did NOT read -- quarantined",
                guid.c_str());
    }
}

size_t ForgetSlot(const std::wstring& slot) {
    const std::wstring dir = SlotDir(slot);
    size_t removed = 0;
    bool isDir = false;
    std::vector<std::wstring> files;
    if (!dir.empty() && PathExists(dir, &isDir) && isDir) {
        ProfileFilesIn(dir, files);
        for (const std::wstring& leaf : files) {
            if (ue_wrap::bridge::RemoveWideFile(JoinPath(dir, leaf))) ++removed;
        }
    }
    if (removed) {
        UE_LOGI("player_profile: the save '%s' is new -- %zu old profile file(s) removed",
                ue_wrap::bridge::WideToUtf8(slot).c_str(), removed);
    }
    return removed;
}

bool AnythingPending() {
    DropHeldOfAnotherWorld();
    for (const auto& [guid, h] : g_held) {
        if (h.changed || h.uncut) return true;
    }
    return false;
}

void MarkWorldGathered() {
    DropHeldOfAnotherWorld();
    for (auto& [guid, h] : g_held) {
        if (!h.changed) continue;
        h.atGather = h.blob;
        h.nickAtGather = h.nick;
        h.uncut = true;
        h.changed = false;
    }
}

size_t CutToDisk(const std::wstring& writtenSlot) {
    DropHeldOfAnotherWorld();
    if (!FollowWrittenSlot(writtenSlot)) return 0;
    size_t written = 0;
    bool dirReady = false;
    for (auto it = g_held.begin(); it != g_held.end();) {
        Held& h = it->second;
        if (h.uncut) {
            if (!dirReady) {
                const std::wstring dir = SlotDir(g_setSlot);
                if (!dir.empty()) ue_wrap::bridge::EnsureDirTreeWide(dir);
                bool isDir = false;
                if (dir.empty() || !PathExists(dir, &isDir) || !isDir) {
                    UE_LOGW("player_profile: profile dir could not be made -- keeping uncut");
                    return 0;
                }
                dirReady = true;
            }
            if (WriteFile(it->first, h.atGather, h.nickAtGather)) {
                h.uncut = false;
                h.atGather = {};
                ++written;
            }
        }
        if (!h.uncut && !h.changed) it = g_held.erase(it);
        else ++it;
    }
    return written;
}

void NoteLegacyFolder() {}

}  // namespace coop::player_profile_store
