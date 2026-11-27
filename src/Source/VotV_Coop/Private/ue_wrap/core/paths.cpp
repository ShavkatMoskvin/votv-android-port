// ue_wrap/core/paths.cpp -- writable Android/desktop MultiVoid storage roots.

#include "ue_wrap/core/paths.h"

#include "CoreMinimal.h"
#include "Misc/Paths.h"
#include "ue_wrap/core/ue_bridge.h"

#if defined(__ANDROID__)
  #include <sys/stat.h>
  #include <unistd.h>
extern FString GInternalFilePath;
extern FString GExternalFilePath;
#endif

namespace ue_wrap::paths {

namespace {

std::wstring FromFStringDir(const FString& s) {
    if (s.IsEmpty()) return {};
    const TCHAR* ptr = *s;
    const int32 len = s.Len();
    std::wstring out = ue_wrap::bridge::UeCharsToWide(
        reinterpret_cast<const ue_wrap::reflection::UeChar*>(ptr),
        static_cast<size_t>(len));
    while (!out.empty() && (out.back() == L'/' || out.back() == L'\\')) {
        out.pop_back();
    }
    return out;
}

#if defined(__ANDROID__)
std::wstring AndroidSavedRoot() {
    if (!GExternalFilePath.IsEmpty()) {
        std::wstring ext = FromFStringDir(GExternalFilePath);
        if (!ext.empty()) {
            return ext + L"/UE4Game/VotV/VotV/Saved";
        }
    }
    if (!GInternalFilePath.IsEmpty()) {
        std::wstring intl = FromFStringDir(GInternalFilePath);
        if (!intl.empty()) {
            return intl + L"/UE4Game/VotV/VotV/Saved";
        }
    }
    return {};
}
#endif

}  // namespace

std::wstring ExeDir() {
    std::wstring base;
#if defined(__ANDROID__)
    base = AndroidSavedRoot();
    if (base.empty() && !GExternalFilePath.IsEmpty()) {
        base = FromFStringDir(GExternalFilePath);
    }
    if (base.empty() && !GInternalFilePath.IsEmpty()) {
        base = FromFStringDir(GInternalFilePath);
    }
#else
    if (!FPaths::ProjectSavedDir().IsEmpty()) {
        base = FromFStringDir(FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir()));
    }
#endif
    if (base.empty()) return {};
    const std::wstring dir = base +
#if defined(_WIN32)
        L"\\MultiVoid";
#else
        L"/MultiVoid";
#endif
    ue_wrap::bridge::EnsureDirTreeWide(dir);
    return dir;
}

std::wstring ProfileDir() {
#if defined(__ANDROID__)
    if (!GInternalFilePath.IsEmpty()) {
        const std::wstring base = FromFStringDir(GInternalFilePath);
        if (!base.empty()) {
            const std::wstring dir = base + L"/MultiVoid";
            ue_wrap::bridge::EnsureDirTreeWide(dir);
            return dir;
        }
    }
#endif
    return ExeDir();
}

std::wstring SaveGamesDir() {
#if defined(__ANDROID__)
    const std::wstring root = AndroidSavedRoot();
    if (!root.empty()) {
        return root + L"/SaveGames";
    }
#endif
    if (FPaths::ProjectSavedDir().IsEmpty()) return {};
    const FString dir = FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir() / TEXT("SaveGames"));
    return FromFStringDir(dir);
}

}  // namespace ue_wrap::paths
