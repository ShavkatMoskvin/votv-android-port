// ue_wrap/core/paths_b292.cpp -- b292 path helpers for Android.

#include "ue_wrap/core/paths.h"

#include "ue_wrap/core/log.h"
#include "ue_wrap/core/ue_bridge.h"

#include <errno.h>
#include <string>
#include <sys/stat.h>

namespace ue_wrap::paths {

namespace {

void EnsureDirRecursive(const std::string& dir) {
    if (dir.empty()) return;
    std::string cur;
    cur.reserve(dir.size());
    for (size_t i = 0; i < dir.size(); ++i) {
        cur.push_back(dir[i]);
        if (dir[i] == '/' && cur.size() > 1) {
            ::mkdir(cur.c_str(), 0755);
        }
    }
    ::mkdir(cur.c_str(), 0755);
}

}  // namespace

std::wstring ModDataDir() {
    static const std::wstring dir = []() -> std::wstring {
        std::wstring d = ExeDir();
        while (!d.empty() && (d.back() == L'/' || d.back() == L'\\')) d.pop_back();
        if (!d.empty()) {
            EnsureDirRecursive(ue_wrap::bridge::WideToUtf8(d));
            UE_LOGI("paths: the mod's data folder is %ls", d.c_str());
        } else {
            UE_LOGW("paths: ModDataDir empty (ExeDir unavailable)");
        }
        return d;
    }();
    return dir;
}

bool ExistsBesideExe(const wchar_t* name, std::wstring* pathOut) {
    (void)name;
    (void)pathOut;
    // ModDataDir() == ExeDir() on Android, so any file there is the mod's own.
    return false;
}

std::wstring Ue4ssModulePath() {
    return {};
}

std::wstring Ue4ssDir() {
    return {};
}

}  // namespace ue_wrap::paths
