// coop/save/save_guard.cpp -- see coop/save/save_guard.h (Android bridge file I/O).

#include "coop/save/save_guard.h"

#include "coop/session/shutdown.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/paths.h"
#include "ue_wrap/core/ue_bridge.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <ctime>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace coop::save_guard {

std::wstring SaveGamesDir() {
    return ue_wrap::paths::SaveGamesDir();
}

namespace {

std::atomic<bool> g_done{false};
std::mutex g_workerMu;
std::thread g_worker;
constexpr int kKeepBackups = 3;

std::wstring JoinPath(const std::wstring& dir, const std::wstring& leaf) {
    if (dir.empty()) return {};
    const wchar_t sep = ue_wrap::bridge::PathSeparatorChar() == '/' ? L'/' : L'\\';
    return (dir.back() == L'/' || dir.back() == L'\\') ? (dir + leaf) : (dir + sep + leaf);
}

std::wstring TimestampNow() {
    const std::time_t t = std::time(nullptr);
    std::tm tm{};
#if defined(_WIN32)
    localtime_s(&tm, &t);
#else
    localtime_r(&t, &tm);
#endif
    char buf[32] = {};
    std::snprintf(buf, sizeof(buf), "%04d%02d%02d_%02d%02d%02d",
                  tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
                  tm.tm_hour, tm.tm_min, tm.tm_sec);
    return ue_wrap::bridge::Utf8ToWideLossy(buf, std::strlen(buf));
}

void PruneOld(const std::wstring& backupRoot) {
    std::vector<ue_wrap::bridge::DirEntryInfo> entries;
    if (!ue_wrap::bridge::ListDirWide(backupRoot, entries)) return;
    std::vector<std::wstring> dirs;
    for (const auto& de : entries) {
        if (de.isDir) dirs.push_back(JoinPath(backupRoot, de.name));
    }
    if (dirs.size() <= static_cast<size_t>(kKeepBackups)) return;
    std::sort(dirs.begin(), dirs.end());
    const size_t toRemove = dirs.size() - static_cast<size_t>(kKeepBackups);
    for (size_t i = 0; i < toRemove; ++i) {
        ue_wrap::bridge::RemoveTreeWide(dirs[i]);
    }
}

bool ShouldSkipBackupName(const std::wstring& name) {
    if (name == L"coop_backup") return true;
    return name.rfind(L"zcoop_", 0) == 0;
}

bool EndsWithSav(const std::wstring& name) {
    return ue_wrap::bridge::WideCaseEndsWith(name, L".sav");
}

void RunBackupWorker() {
    const std::wstring src = SaveGamesDir();
    if (src.empty()) {
        UE_LOGW("save_guard: SaveGames dir unresolved -- skipping pre-session save backup");
        return;
    }
    bool isDir = false;
    uint64_t unusedSz = 0;
    int64_t ms = 0, mns = 0;
    if (!ue_wrap::bridge::StatWidePath(src, isDir, unusedSz, ms, mns) || !isDir) {
        UE_LOGW("save_guard: SaveGames dir '%s' not found -- skipping backup",
                ue_wrap::bridge::WideToUtf8(src).c_str());
        return;
    }

    const std::wstring backupRoot = JoinPath(src, L"coop_backup");
    const std::wstring dst = JoinPath(backupRoot, TimestampNow());
    ue_wrap::bridge::EnsureDirTreeWide(dst);
    bool dstIsDir = false;
    if (!ue_wrap::bridge::StatWidePath(dst, dstIsDir, unusedSz, ms, mns) || !dstIsDir) {
        UE_LOGW("save_guard: cannot create backup dir '%s' -- skipping",
                ue_wrap::bridge::WideToUtf8(dst).c_str());
        return;
    }

    std::vector<ue_wrap::bridge::DirEntryInfo> entries;
    if (!ue_wrap::bridge::ListDirWide(src, entries)) return;

    size_t files = 0;
    uint64_t bytes = 0;
    for (const auto& de : entries) {
        if (coop::shutdown::IsShuttingDown()) {
            UE_LOGW("save_guard: shutdown signaled mid-backup -- stopping early");
            break;
        }
        if (ShouldSkipBackupName(de.name) || !de.isRegular || !EndsWithSav(de.name)) continue;
        const std::wstring sp = JoinPath(src, de.name);
        const std::wstring dp = JoinPath(dst, de.name);
        if (ue_wrap::bridge::CopyFileWide(sp, dp)) {
            ++files;
            bytes += de.size;
        } else {
            UE_LOGW("save_guard: copy of '%s' failed -- backup may be incomplete",
                    ue_wrap::bridge::WideToUtf8(de.name).c_str());
        }
    }

    UE_LOGI("save_guard: pre-session save backup -> '%s' (%zu .sav file(s), %.1f MB)",
            ue_wrap::bridge::WideToUtf8(dst).c_str(), files,
            static_cast<double>(bytes) / (1024.0 * 1024.0));
    PruneOld(backupRoot);
}

}  // namespace

void BackupSaveOnSessionStart() {
    if (coop::shutdown::IsShuttingDown()) return;
    bool expected = false;
    if (!g_done.compare_exchange_strong(expected, true)) return;

    std::lock_guard<std::mutex> lk(g_workerMu);
    if (g_worker.joinable()) g_worker.join();
    g_worker = std::thread(&RunBackupWorker);
}

void Shutdown() {
    std::lock_guard<std::mutex> lk(g_workerMu);
    if (g_worker.joinable()) g_worker.join();
}

}  // namespace coop::save_guard
