// ue_wrap/core/ue_bridge.h -- internal portability helpers between MultiVoid's
// UTF-32 std::wstring API (on Clang/Android) and UE4.27's UTF-16 TCHAR / POSIX runtime.
// Pure C++17 + standard POSIX/Android headers (no UE4 CoreMinimal.h required).

#pragma once

#include "ue_wrap/core/reflection.h"

#include <chrono>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <cwchar>
#include <cwctype>
#include <string>
#include <thread>
#include <vector>

#if defined(_WIN32)
  #ifndef WIN32_LEAN_AND_MEAN
    #define WIN32_LEAN_AND_MEAN
  #endif
  #include <windows.h>
#else
  #include <dirent.h>
  #include <dlfcn.h>
  #include <pthread.h>
  #include <sys/stat.h>
  #include <unistd.h>
#endif

namespace ue_wrap::bridge {

inline int AsciiCaseCmp(const char* a, const char* b) {
    if (!a) return b ? -1 : 0;
    if (!b) return 1;
#if defined(_WIN32)
    return _stricmp(a, b);
#else
    return ::strcasecmp(a, b);
#endif
}

inline int AsciiNCaseCmp(const char* a, const char* b, size_t n) {
    if (!a) return b ? -1 : 0;
    if (!b) return 1;
#if defined(_WIN32)
    return _strnicmp(a, b, n);
#else
    return ::strncasecmp(a, b, n);
#endif
}

inline int WideCaseCmp(const wchar_t* a, const wchar_t* b) {
    if (!a) return b ? -1 : 0;
    if (!b) return 1;
#if defined(_WIN32)
    return ::_wcsicmp(a, b);
#else
    for (;;) {
        const wchar_t ca = static_cast<wchar_t>(std::towlower(static_cast<wint_t>(*a)));
        const wchar_t cb = static_cast<wchar_t>(std::towlower(static_cast<wint_t>(*b)));
        if (ca != cb || ca == L'\0') {
            return (ca < cb) ? -1 : (ca > cb ? 1 : 0);
        }
        ++a;
        ++b;
    }
#endif
}

inline int WideNCaseCmp(const wchar_t* a, const wchar_t* b, size_t n) {
    if (n == 0) return 0;
    if (!a) return b ? -1 : 0;
    if (!b) return 1;
#if defined(_WIN32)
    return ::_wcsnicmp(a, b, n);
#else
    for (size_t i = 0; i < n; ++i) {
        const wchar_t ca = static_cast<wchar_t>(std::towlower(static_cast<wint_t>(a[i])));
        const wchar_t cb = static_cast<wchar_t>(std::towlower(static_cast<wint_t>(b[i])));
        if (ca != cb || ca == L'\0') {
            return (ca < cb) ? -1 : (ca > cb ? 1 : 0);
        }
    }
    return 0;
#endif
}

inline bool WideCaseEndsWith(const std::wstring& s, const wchar_t* suffix) {
    if (!suffix) return false;
    const size_t slen = std::wcslen(suffix);
    if (s.size() < slen) return false;
    return WideNCaseCmp(s.c_str() + (s.size() - slen), suffix, slen) == 0;
}

inline bool WideCaseContains(const wchar_t* hay, const wchar_t* needle) {
    if (!hay || !needle) return false;
    const size_t nlen = std::wcslen(needle);
    if (nlen == 0) return true;
    const size_t hlen = std::wcslen(hay);
    if (hlen < nlen) return false;
    for (size_t i = 0; i <= hlen - nlen; ++i) {
        if (WideNCaseCmp(hay + i, needle, nlen) == 0) return true;
    }
    return false;
}

inline std::wstring NormalizePlatformPath(const std::wstring& path) {
#if defined(_WIN32)
    return path;
#else
    std::wstring out = path;
    for (wchar_t& ch : out) {
        if (ch == L'\\') ch = L'/';
    }
    return out;
#endif
}

// Convert UE4 UeChar (UTF-16 char16_t on Android, wchar_t on Windows) to std::wstring.
inline std::wstring UeCharsToWide(const ue_wrap::reflection::UeChar* data, size_t count) {
    if (!data || count == 0) return {};
#if defined(_WIN32)
    return std::wstring(data, count);
#else
    std::wstring out;
    out.reserve(count);
    for (size_t i = 0; i < count; ++i) {
        const uint16_t u0 = static_cast<uint16_t>(data[i]);
        if (u0 >= 0xD800u && u0 <= 0xDBFFu && i + 1 < count) {
            const uint16_t u1 = static_cast<uint16_t>(data[i + 1]);
            if (u1 >= 0xDC00u && u1 <= 0xDFFFu) {
                const uint32_t cp =
                    0x10000u + ((static_cast<uint32_t>(u0 - 0xD800u) << 10) |
                                static_cast<uint32_t>(u1 - 0xDC00u));
                out.push_back(static_cast<wchar_t>(cp));
                ++i;
                continue;
            }
        }
        out.push_back(static_cast<wchar_t>(u0));
    }
    return out;
#endif
}

// Convert std::wstring (UTF-32 on Android, UTF-16 on Windows) to UE4 UeChar string.
inline std::basic_string<ue_wrap::reflection::UeChar> WideToUeString(const std::wstring& s) {
#if defined(_WIN32)
    return s;
#else
    std::basic_string<ue_wrap::reflection::UeChar> out;
    out.reserve(s.size());
    for (wchar_t wc : s) {
        const uint32_t cp = static_cast<uint32_t>(wc);
        if (cp <= 0xFFFFu) {
            out.push_back(static_cast<ue_wrap::reflection::UeChar>(cp));
        } else if (cp <= 0x10FFFFu) {
            const uint32_t v = cp - 0x10000u;
            out.push_back(static_cast<ue_wrap::reflection::UeChar>(0xD800u + (v >> 10)));
            out.push_back(static_cast<ue_wrap::reflection::UeChar>(0xDC00u + (v & 0x3FFu)));
        } else {
            out.push_back(static_cast<ue_wrap::reflection::UeChar>(0xFFFDu));
        }
    }
    return out;
#endif
}

// Owning UTF-16 buffer paired with reflection::FString for stack-frame inputs.
struct ScopedFString {
    std::basic_string<ue_wrap::reflection::UeChar> storage;
    explicit ScopedFString(const std::wstring& s) : storage(WideToUeString(s)) {}
    explicit ScopedFString(const wchar_t* s) : storage(WideToUeString(s ? std::wstring(s) : std::wstring())) {}
    ue_wrap::reflection::FString View() {
        if (storage.empty()) {
            return ue_wrap::reflection::FString{nullptr, 0, 0};
        }
        const int32_t n = static_cast<int32_t>(storage.size()) + 1;
        return ue_wrap::reflection::FString{storage.data(), n, n};
    }
};

inline std::wstring FromEngineFString(const ue_wrap::reflection::FString& fs) {
    if (!fs.Data || fs.Num <= 1) return {};
    return UeCharsToWide(fs.Data, static_cast<size_t>(fs.Num - 1));
}

// Convert std::wstring to UTF-8 (lossy on invalid codepoints).
inline std::string WideToUtf8(const std::wstring& s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        uint32_t cp = static_cast<uint32_t>(s[i]);
#if defined(_WIN32)
        if (cp >= 0xD800u && cp <= 0xDBFFu && i + 1 < s.size()) {
            const uint32_t u1 = static_cast<uint32_t>(s[i + 1]);
            if (u1 >= 0xDC00u && u1 <= 0xDFFFu) {
                cp = 0x10000u + (((cp - 0xD800u) << 10) | (u1 - 0xDC00u));
                ++i;
            } else {
                cp = 0xFFFDu;
            }
        } else if (cp >= 0xDC00u && cp <= 0xDFFFu) {
            cp = 0xFFFDu;
        }
#else
        if ((cp >= 0xD800u && cp <= 0xDFFFu) || cp > 0x10FFFFu) cp = 0xFFFDu;
#endif
        if (cp < 0x80u) {
            out.push_back(static_cast<char>(cp));
        } else if (cp < 0x800u) {
            out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        } else if (cp < 0x10000u) {
            out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
            out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        } else {
            out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
            out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        }
    }
    return out;
}

// Convert UTF-8 to std::wstring (lossy, replaces invalid bytes with U+FFFD).
inline std::wstring Utf8ToWideLossy(const char* p, size_t n) {
    std::wstring out;
    if (!p || n == 0) return out;
    out.reserve(n);
    auto appendCp = [&out](uint32_t cp) {
#if defined(_WIN32)
        if (cp <= 0xFFFFu) {
            out.push_back(static_cast<wchar_t>(cp));
        } else {
            const uint32_t v = cp - 0x10000u;
            out.push_back(static_cast<wchar_t>(0xD800u + (v >> 10)));
            out.push_back(static_cast<wchar_t>(0xDC00u + (v & 0x3FFu)));
        }
#else
        out.push_back(static_cast<wchar_t>(cp));
#endif
    };
    const auto* s = reinterpret_cast<const uint8_t*>(p);
    size_t i = 0;
    while (i < n) {
        const uint8_t c0 = s[i];
        if (c0 < 0x80u) {
            appendCp(c0);
            ++i;
            continue;
        }
        uint32_t cp = 0xFFFDu;
        size_t need = 0;
        uint32_t minCp = 0;
        if ((c0 & 0xE0u) == 0xC0u) {
            cp = c0 & 0x1Fu; need = 2; minCp = 0x80u;
        } else if ((c0 & 0xF0u) == 0xE0u) {
            cp = c0 & 0x0Fu; need = 3; minCp = 0x800u;
        } else if ((c0 & 0xF8u) == 0xF0u) {
            cp = c0 & 0x07u; need = 4; minCp = 0x10000u;
        } else {
            appendCp(0xFFFDu);
            ++i;
            continue;
        }
        if (i + need > n) {
            appendCp(0xFFFDu);
            ++i;
            continue;
        }
        bool ok = true;
        for (size_t k = 1; k < need; ++k) {
            const uint8_t ck = s[i + k];
            if ((ck & 0xC0u) != 0x80u) { ok = false; break; }
            cp = (cp << 6) | (ck & 0x3Fu);
        }
        if (!ok || cp < minCp || cp > 0x10FFFFu || (cp >= 0xD800u && cp <= 0xDFFFu)) {
            appendCp(0xFFFDu);
            ++i;
            continue;
        }
        appendCp(cp);
        i += need;
    }
    return out;
}

inline unsigned long long MonotonicNs() {
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    return static_cast<unsigned long long>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(now).count());
}

inline unsigned long long MonotonicMs() {
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    return static_cast<unsigned long long>(
        std::chrono::duration_cast<std::chrono::milliseconds>(now).count());
}

inline void SleepMs(unsigned long ms) {
    std::this_thread::sleep_for(std::chrono::milliseconds(ms));
}

inline unsigned long CurrentThreadIdUL() {
#if defined(_WIN32)
    return ::GetCurrentThreadId();
#else
    thread_local unsigned long t_tid = 0;
    if (t_tid == 0) {
        t_tid = static_cast<unsigned long>(::gettid());
    }
    return t_tid;
#endif
}

inline std::FILE* OpenWideFile(const std::wstring& path, const char* mode, int* errnoOut = nullptr) {
    if (errnoOut) *errnoOut = 0;
#if defined(_WIN32)
    const std::wstring wmode(mode, mode + std::strlen(mode));
    std::FILE* f = nullptr;
    const errno_t rc = ::_wfopen_s(&f, path.c_str(), wmode.c_str());
    if (errnoOut) *errnoOut = rc;
    return rc == 0 ? f : nullptr;
#else
    const std::string upath = WideToUtf8(NormalizePlatformPath(path));
    std::FILE* f = std::fopen(upath.c_str(), mode);
    if (!f && errnoOut) *errnoOut = errno;
    return f;
#endif
}

inline bool RemoveWideFile(const std::wstring& path) {
#if defined(_WIN32)
    return ::DeleteFileW(path.c_str()) != 0;
#else
    return ::unlink(WideToUtf8(NormalizePlatformPath(path)).c_str()) == 0;
#endif
}

inline bool RenameWideFile(const std::wstring& from, const std::wstring& to,
                           bool replaceExisting, int* errnoOut = nullptr) {
    if (errnoOut) *errnoOut = 0;
#if defined(_WIN32)
    const DWORD flags = MOVEFILE_WRITE_THROUGH | (replaceExisting ? MOVEFILE_REPLACE_EXISTING : 0);
    if (::MoveFileExW(from.c_str(), to.c_str(), flags)) return true;
    if (errnoOut) *errnoOut = static_cast<int>(::GetLastError());
    return false;
#else
    const std::string ufrom = WideToUtf8(NormalizePlatformPath(from));
    const std::string uto = WideToUtf8(NormalizePlatformPath(to));
    if (!replaceExisting) {
        if (::link(ufrom.c_str(), uto.c_str()) == 0) {
            ::unlink(ufrom.c_str());
            return true;
        }
        if (errnoOut) *errnoOut = errno;
        if (errno == EEXIST) return false;
        // Fallback when link() is unsupported on filesystem (e.g. FAT/FUSE).
        struct stat st{};
        if (::stat(uto.c_str(), &st) == 0) {
            if (errnoOut) *errnoOut = EEXIST;
            return false;
        }
    }
    if (std::rename(ufrom.c_str(), uto.c_str()) == 0) return true;
    if (errnoOut) *errnoOut = errno;
    return false;
#endif
}

inline void EnsureDirTreeWide(const std::wstring& dirPath) {
#if !defined(_WIN32)
    const std::string u = WideToUtf8(NormalizePlatformPath(dirPath));
    if (u.empty()) return;
    std::string cur;
    cur.reserve(u.size());
    for (size_t i = 0; i < u.size(); ++i) {
        cur.push_back(u[i]);
        if (u[i] == '/' && cur.size() > 1) {
            ::mkdir(cur.c_str(), 0755);
        }
    }
    if (cur.back() != '/') ::mkdir(cur.c_str(), 0755);
#else
    (void)dirPath;
#endif
}

inline char PathSeparatorChar() {
#if defined(_WIN32)
    return '\\';
#else
    return '/';
#endif
}

struct DirEntryInfo {
    std::wstring name;
    bool isDir = false;
    bool isRegular = false;
    uint64_t size = 0;
    int64_t mtimeSec = 0;
    int64_t mtimeNs = 0;
};

inline bool StatWidePath(const std::wstring& path, bool& outIsDir, uint64_t& outSize,
                         int64_t& outMtimeSec, int64_t& outMtimeNs) {
    outIsDir = false;
    outSize = 0;
    outMtimeSec = 0;
    outMtimeNs = 0;
#if defined(_WIN32)
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (!::GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fad)) return false;
    outIsDir = (fad.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    outSize = (static_cast<uint64_t>(fad.nFileSizeHigh) << 32) | fad.nFileSizeLow;
    const int64_t ft = (static_cast<int64_t>(fad.ftLastWriteTime.dwHighDateTime) << 32) |
                       fad.ftLastWriteTime.dwLowDateTime;
    // 100ns ticks from 1601-01-01 -> Unix epoch sec/ns.
    const int64_t unix100ns = ft - 116444736000000000LL;
    outMtimeSec = unix100ns / 10000000LL;
    outMtimeNs = (unix100ns % 10000000LL) * 100LL;
    return true;
#else
    struct stat st{};
    if (::stat(WideToUtf8(NormalizePlatformPath(path)).c_str(), &st) != 0) return false;
    outIsDir = S_ISDIR(st.st_mode);
    outSize = static_cast<uint64_t>(st.st_size > 0 ? st.st_size : 0);
#if defined(__APPLE__)
    outMtimeSec = static_cast<int64_t>(st.st_mtimespec.tv_sec);
    outMtimeNs = static_cast<int64_t>(st.st_mtimespec.tv_nsec);
#else
    outMtimeSec = static_cast<int64_t>(st.st_mtim.tv_sec);
    outMtimeNs = static_cast<int64_t>(st.st_mtim.tv_nsec);
#endif
    return true;
#endif
}

inline bool ListDirWide(const std::wstring& dir, std::vector<DirEntryInfo>& out) {
    out.clear();
#if defined(_WIN32)
    WIN32_FIND_DATAW fd{};
    const std::wstring pat = dir + L"\\*";
    HANDLE h = ::FindFirstFileW(pat.c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return false;
    do {
        if (std::wcscmp(fd.cFileName, L".") == 0 || std::wcscmp(fd.cFileName, L"..") == 0) continue;
        DirEntryInfo e;
        e.name = fd.cFileName;
        e.isDir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        e.isRegular = !e.isDir;
        e.size = (static_cast<uint64_t>(fd.nFileSizeHigh) << 32) | fd.nFileSizeLow;
        const int64_t ft = (static_cast<int64_t>(fd.ftLastWriteTime.dwHighDateTime) << 32) |
                           fd.ftLastWriteTime.dwLowDateTime;
        const int64_t unix100ns = ft - 116444736000000000LL;
        e.mtimeSec = unix100ns / 10000000LL;
        e.mtimeNs = (unix100ns % 10000000LL) * 100LL;
        out.push_back(std::move(e));
    } while (::FindNextFileW(h, &fd));
    ::FindClose(h);
    return true;
#else
    const std::string udir = WideToUtf8(NormalizePlatformPath(dir));
    DIR* d = ::opendir(udir.c_str());
    if (!d) return false;
    while (struct dirent* ent = ::readdir(d)) {
        if (ent->d_name[0] == '\0' || std::strcmp(ent->d_name, ".") == 0 ||
            std::strcmp(ent->d_name, "..") == 0)
            continue;
        DirEntryInfo e;
        e.name = Utf8ToWideLossy(ent->d_name, std::strlen(ent->d_name));
        struct stat st{};
        const std::string ufull = udir + "/" + ent->d_name;
        if (::stat(ufull.c_str(), &st) == 0) {
            e.isDir = S_ISDIR(st.st_mode);
            e.isRegular = S_ISREG(st.st_mode);
            e.size = static_cast<uint64_t>(st.st_size > 0 ? st.st_size : 0);
#if defined(__APPLE__)
            e.mtimeSec = static_cast<int64_t>(st.st_mtimespec.tv_sec);
            e.mtimeNs = static_cast<int64_t>(st.st_mtimespec.tv_nsec);
#else
            e.mtimeSec = static_cast<int64_t>(st.st_mtim.tv_sec);
            e.mtimeNs = static_cast<int64_t>(st.st_mtim.tv_nsec);
#endif
        }
        out.push_back(std::move(e));
    }
    ::closedir(d);
    return true;
#endif
}

inline bool CopyFileWide(const std::wstring& src, const std::wstring& dst) {
    std::FILE* in = OpenWideFile(src, "rb");
    if (!in) return false;
    std::FILE* out = OpenWideFile(dst, "wb");
    if (!out) {
        std::fclose(in);
        return false;
    }
    uint8_t buf[16384];
    bool ok = true;
    for (;;) {
        const size_t n = std::fread(buf, 1, sizeof(buf), in);
        if (n > 0) {
            if (std::fwrite(buf, 1, n, out) != n) { ok = false; break; }
        }
        if (n < sizeof(buf)) {
            if (std::ferror(in)) ok = false;
            break;
        }
    }
    if (std::fflush(out) != 0) ok = false;
    std::fclose(out);
    std::fclose(in);
    return ok;
}

inline bool RemoveTreeWide(const std::wstring& path) {
    bool isDir = false;
    uint64_t sz = 0;
    int64_t s = 0, ns = 0;
    if (!StatWidePath(path, isDir, sz, s, ns)) return false;
    if (!isDir) return RemoveWideFile(path);
    std::vector<DirEntryInfo> kids;
    if (ListDirWide(path, kids)) {
        const wchar_t sep =
#if defined(_WIN32)
            L'\\';
#else
            L'/';
#endif
        for (const DirEntryInfo& k : kids) RemoveTreeWide(path + sep + k.name);
    }
#if defined(_WIN32)
    return ::RemoveDirectoryW(path.c_str()) != 0;
#else
    return ::rmdir(WideToUtf8(path).c_str()) == 0;
#endif
}

}  // namespace ue_wrap::bridge
