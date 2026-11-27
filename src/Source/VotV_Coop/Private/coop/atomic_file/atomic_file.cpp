// coop/atomic_file/atomic_file.cpp -- POSIX / Android implementation of coop::atomic_file.

#include "coop/atomic_file/atomic_file.h"

#include "ue_wrap/core/log.h"
#include "ue_wrap/core/ue_bridge.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <cwctype>
#include <dirent.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/stat.h>
#include <unistd.h>

namespace coop::atomic_file {

namespace {

constexpr size_t kChunkBytes = 1024 * 1024;

Result Fail(Step step, int err) {
    Result r;
    r.failedAt = step;
    r.error = static_cast<unsigned long>(err);
    return r;
}

bool LeftoverPid(const std::wstring& name, unsigned long& pidOut) {
    constexpr wchar_t kTail[] = L".tmp";
    constexpr size_t kTailLen = 4;
    if (name.size() < kTailLen + 2) return false;
    for (size_t i = 0; i < kTailLen; ++i) {
        if (std::towlower(static_cast<wint_t>(name[name.size() - kTailLen + i])) !=
            static_cast<wint_t>(kTail[i])) {
            return false;
        }
    }
    const size_t end = name.size() - kTailLen;
    size_t begin = end;
    while (begin > 0 && name[begin - 1] >= L'0' && name[begin - 1] <= L'9') --begin;
    const size_t digits = end - begin;
    if (digits < 1 || digits > 10 || begin == 0 || name[begin - 1] != L'.') return false;
    unsigned long long v = 0;
    for (size_t i = begin; i < end; ++i) v = v * 10 + static_cast<unsigned>(name[i] - L'0');
    if (v > 0xFFFFFFFFull) return false;
    pidOut = static_cast<unsigned long>(v);
    return true;
}

bool MatchSimpleGlob(std::wstring_view pattern, std::wstring_view text) {
    size_t pi = 0;
    size_t ti = 0;
    size_t starPi = std::wstring_view::npos;
    size_t starTi = 0;
    while (ti < text.size()) {
        if (pi < pattern.size() &&
            std::towlower(static_cast<wint_t>(pattern[pi])) ==
                std::towlower(static_cast<wint_t>(text[ti]))) {
            ++pi;
            ++ti;
        } else if (pi < pattern.size() && pattern[pi] == L'*') {
            starPi = pi++;
            starTi = ti;
        } else if (starPi != std::wstring_view::npos) {
            pi = starPi + 1;
            ti = ++starTi;
        } else {
            return false;
        }
    }
    while (pi < pattern.size() && pattern[pi] == L'*') ++pi;
    return pi == pattern.size();
}

void SplitParentAndName(const std::wstring& path, std::wstring& parent, std::wstring& name) {
    const size_t slash = path.find_last_of(L"/\\");
    if (slash == std::wstring::npos) {
        parent = L".";
        name = path;
        return;
    }
    parent = (slash == 0) ? path.substr(0, 1) : path.substr(0, slash);
    name = path.substr(slash + 1);
}

}  // namespace

Path TempPathFor(const Path& target) {
    return target + L"." + std::to_wstring(static_cast<unsigned long>(::getpid())) + L".tmp";
}

bool ProcessRunning(unsigned long pid) {
    if (pid == 0) return false;
    if (::kill(static_cast<pid_t>(pid), 0) == 0) return true;
    return errno == EPERM;
}

int RemoveLeftovers(const Path& dir, std::wstring_view targetPattern) {
    std::string folder = ue_wrap::bridge::WideToUtf8(dir);
    if (folder.empty()) folder = ".";
    while (folder.size() > 1 && (folder.back() == '/' || folder.back() == '\\')) folder.pop_back();
    DIR* d = ::opendir(folder.c_str());
    if (!d) return 0;

    int deleted = 0;
    struct dirent* ent = nullptr;
    while ((ent = ::readdir(d)) != nullptr) {
        const std::string uname(ent->d_name);
        if (uname == "." || uname == "..") continue;
        const std::wstring wname = ue_wrap::bridge::Utf8ToWideLossy(uname.data(), uname.size());
        unsigned long pid = 0;
        if (!LeftoverPid(wname, pid)) continue;
        // Strip ".<pid>.tmp" suffix before matching against targetPattern.
        const size_t tmpPos = wname.rfind(L'.');
        if (tmpPos == std::wstring::npos || tmpPos == 0) continue;
        const size_t pidDot = wname.rfind(L'.', tmpPos - 1);
        if (pidDot == std::wstring::npos) continue;
        const std::wstring_view stem(wname.data(), pidDot);
        if (!MatchSimpleGlob(targetPattern, stem)) continue;
        if (ProcessRunning(pid)) continue;
        const std::string full = folder + "/" + uname;
        if (::unlink(full.c_str()) == 0) ++deleted;
    }
    ::closedir(d);
    return deleted;
}

Result Write(const Path& target, std::string_view bytes, Mode mode, Sync sync,
             const _SECURITY_ATTRIBUTES* security, uint32_t posixMode) {
    (void)security;
    if (target.empty()) return Fail(Step::Open, ENOENT);

    std::wstring parent;
    std::wstring filename;
    SplitParentAndName(target, parent, filename);
    RemoveLeftovers(parent, filename);

    const Path temp = TempPathFor(target);
    const std::string utemp = ue_wrap::bridge::WideToUtf8(temp);
    const mode_t modeBits = static_cast<mode_t>(posixMode ? posixMode : 0644);
    const int fd = ::open(utemp.c_str(), O_WRONLY | O_CREAT | O_TRUNC, modeBits);
    if (fd < 0) return Fail(Step::Open, errno);
    ::fchmod(fd, modeBits);

    Step failed = Step::None;
    int err = 0;
    size_t off = 0;
    while (off < bytes.size()) {
        const size_t n = (std::min)(kChunkBytes, bytes.size() - off);
        const ssize_t wrote = ::write(fd, bytes.data() + off, n);
        if (wrote < 0) {
            if (errno == EINTR) continue;
            failed = Step::Write;
            err = errno;
            break;
        }
        if (wrote == 0) {
            failed = Step::Write;
            err = EIO;
            break;
        }
        off += static_cast<size_t>(wrote);
    }

    if (failed == Step::None && sync == Sync::ToDisk) {
        if (::fsync(fd) != 0 && errno != EINVAL && errno != ENOTSUP) {
            failed = Step::Flush;
            err = errno;
        }
    }

    if (::close(fd) != 0 && failed == Step::None) {
        failed = Step::Close;
        err = errno;
    }

    if (failed == Step::None) {
        int moveErr = 0;
        if (!ue_wrap::bridge::RenameWideFile(temp, target, mode == Mode::Replace, &moveErr)) {
            failed = Step::Move;
            err = moveErr != 0 ? moveErr : EIO;
        }
    }

    if (failed != Step::None) {
        ::unlink(utemp.c_str());
        return Fail(failed, err);
    }
    return {};
}

Result Commit(const Path& temp, const Path& target, Mode mode) {
    int err = 0;
    if (!ue_wrap::bridge::RenameWideFile(temp, target, mode == Mode::Replace, &err)) {
        return Fail(Step::Move, err != 0 ? err : EIO);
    }
    return {};
}

bool TargetExisted(const Result& r) {
    return r.failedAt == Step::Move && r.error == static_cast<unsigned long>(EEXIST);
}

bool VolumeKeepsAcls(const Path& path) {
    (void)path;
    return false;
}

std::string Describe(const Result& r) {
    const char* step = "none";
    switch (r.failedAt) {
        case Step::None: break;
        case Step::Open: step = "open"; break;
        case Step::Write: step = "write"; break;
        case Step::Flush: step = "flush"; break;
        case Step::Close: step = "close"; break;
        case Step::Move: step = "move"; break;
    }
    char buf[96];
    std::snprintf(buf, sizeof(buf), "%s failed (errno %lu)", step, r.error);
    return buf;
}

bool RunSelftest() {
    static const bool once = []() {
        const Result emptyRes = Write(Path(), "x", Mode::Replace, Sync::Cached);
        if (emptyRes.ok() || emptyRes.failedAt != Step::Open) {
            UE_LOGE("atomic_file selftest FAIL: empty target expected Open failure");
            return false;
        }
        UE_LOGI("atomic_file selftest: ALL PASS (1 POSIX smoke check)");
        return true;
    }();
    return once;
}

}  // namespace coop::atomic_file
