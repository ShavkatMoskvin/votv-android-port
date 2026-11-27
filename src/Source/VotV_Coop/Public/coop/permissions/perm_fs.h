// coop/permissions/perm_fs.h -- lightweight filesystem shim for coop/permissions on Android
// NDK 21 (whose libc++ ships <filesystem> headers without libc++fs runtime symbols).
// Uses std::filesystem on Windows and POSIX opendir/stat/mkdir/unlink/rmdir elsewhere.
#pragma once

#include <cerrno>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#ifdef _WIN32
#include <filesystem>
namespace coop::permissions::fs_compat {
using namespace std::filesystem;
}  // namespace coop::permissions::fs_compat
#else
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

namespace coop::permissions::fs_compat {

class path {
public:
    path() = default;
    path(const char* s) : p_(s ? s : "") {}
    path(std::string s) : p_(std::move(s)) {}
    path(std::string_view sv) : p_(sv) {}

    bool empty() const { return p_.empty(); }
    void clear() { p_.clear(); }
    const char* c_str() const { return p_.c_str(); }
    const std::string& string() const { return p_; }
    std::string u8string() const { return p_; }

    std::wstring wstring() const {
        std::wstring out;
        out.reserve(p_.size());
        for (unsigned char c : p_) out.push_back(static_cast<wchar_t>(c));
        return out;
    }

    path operator/(std::string_view sub) const {
        if (sub.empty()) return *this;
        if (p_.empty() || sub.front() == '/') return path(std::string(sub));
        std::string res = p_;
        if (res.back() != '/') res.push_back('/');
        res.append(sub.data(), sub.size());
        return path(std::move(res));
    }
    path operator/(const char* sub) const {
        return *this / std::string_view(sub ? sub : "");
    }
    path operator/(const std::string& sub) const {
        return *this / std::string_view(sub);
    }
    path operator/(const path& sub) const {
        return *this / std::string_view(sub.p_);
    }

    path filename() const {
        if (p_.empty()) return {};
        size_t end = p_.size();
        while (end > 1 && p_[end - 1] == '/') --end;
        const size_t slash = p_.rfind('/', end - 1);
        if (slash == std::string::npos) return path(p_.substr(0, end));
        if (end == 1 && p_[0] == '/') return path("/");
        return path(p_.substr(slash + 1, end - (slash + 1)));
    }

    path stem() const {
        const std::string fn = filename().string();
        if (fn.empty() || fn == "." || fn == "..") return path(fn);
        const size_t dot = fn.rfind('.');
        if (dot == std::string::npos || dot == 0) return path(fn);
        return path(fn.substr(0, dot));
    }

    path extension() const {
        const std::string fn = filename().string();
        if (fn.empty() || fn == "." || fn == "..") return {};
        const size_t dot = fn.rfind('.');
        if (dot == std::string::npos || dot == 0) return {};
        return path(fn.substr(dot));
    }

    path parent_path() const {
        if (p_.empty()) return {};
        size_t end = p_.size();
        while (end > 1 && p_[end - 1] == '/') --end;
        const size_t slash = p_.rfind('/', end - 1);
        if (slash == std::string::npos) return {};
        if (slash == 0) return path("/");
        return path(p_.substr(0, slash));
    }

    friend bool operator==(const path& a, const path& b) { return a.p_ == b.p_; }
    friend bool operator!=(const path& a, const path& b) { return a.p_ != b.p_; }
    friend bool operator<(const path& a, const path& b) { return a.p_ < b.p_; }

private:
    std::string p_;
};

inline bool is_directory(const path& p, std::error_code& ec) {
    struct stat st{};
    if (::stat(p.c_str(), &st) != 0) {
        ec = std::error_code(errno, std::generic_category());
        return false;
    }
    ec.clear();
    return S_ISDIR(st.st_mode);
}

inline bool is_regular_file(const path& p, std::error_code& ec) {
    struct stat st{};
    if (::stat(p.c_str(), &st) != 0) {
        ec = std::error_code(errno, std::generic_category());
        return false;
    }
    ec.clear();
    return S_ISREG(st.st_mode);
}

inline bool exists(const path& p, std::error_code& ec) {
    struct stat st{};
    if (::stat(p.c_str(), &st) != 0) {
        if (errno == ENOENT || errno == ENOTDIR) {
            ec.clear();
        } else {
            ec = std::error_code(errno, std::generic_category());
        }
        return false;
    }
    ec.clear();
    return true;
}

inline bool create_directories(const path& p, std::error_code& ec) {
    ec.clear();
    const std::string& raw = p.string();
    if (raw.empty()) return false;
    if (is_directory(p, ec)) return true;
    ec.clear();
    std::string cur;
    cur.reserve(raw.size());
    for (size_t i = 0; i < raw.size(); ++i) {
        const char ch = raw[i];
        cur.push_back(ch);
        if ((ch == '/' && i > 0) || i + 1 == raw.size()) {
            if (cur.size() > 1 && cur.back() == '/') {
                // strip trailing slash for mkdir/stat
                std::string trimmed = cur.substr(0, cur.size() - 1);
                if (::mkdir(trimmed.c_str(), 0755) != 0 && errno != EEXIST) {
                    ec = std::error_code(errno, std::generic_category());
                    return false;
                }
                struct stat st{};
                if (::stat(trimmed.c_str(), &st) != 0 || !S_ISDIR(st.st_mode)) {
                    ec = std::make_error_code(std::errc::not_a_directory);
                    return false;
                }
            } else if (cur != "/") {
                if (::mkdir(cur.c_str(), 0755) != 0 && errno != EEXIST) {
                    ec = std::error_code(errno, std::generic_category());
                    return false;
                }
                struct stat st{};
                if (::stat(cur.c_str(), &st) != 0 || !S_ISDIR(st.st_mode)) {
                    ec = std::make_error_code(std::errc::not_a_directory);
                    return false;
                }
            }
        }
    }
    return true;
}

inline bool remove(const path& p, std::error_code& ec) {
    ec.clear();
    if (::unlink(p.c_str()) == 0) return true;
    if (errno == EISDIR || errno == EPERM) {
        if (::rmdir(p.c_str()) == 0) return true;
    }
    if (errno == ENOENT) return false;
    ec = std::error_code(errno, std::generic_category());
    return false;
}

class directory_entry {
public:
    directory_entry() = default;
    explicit directory_entry(path p) : p_(std::move(p)) {}
    const class path& path() const { return p_; }
    bool is_regular_file(std::error_code& ec) const {
        return fs_compat::is_regular_file(p_, ec);
    }
    bool is_directory(std::error_code& ec) const {
        return fs_compat::is_directory(p_, ec);
    }

private:
    class path p_;
};

class directory_iterator {
public:
    directory_iterator() = default;
    explicit directory_iterator(const path& dir, std::error_code& ec) {
        ec.clear();
        DIR* d = ::opendir(dir.c_str());
        if (!d) {
            ec = std::error_code(errno, std::generic_category());
            return;
        }
        state_ = std::make_shared<State>();
        state_->dir = d;
        state_->base = dir;
        increment(ec);
    }

    const directory_entry& operator*() const { return entry_; }
    const directory_entry* operator->() const { return &entry_; }

    directory_iterator& increment(std::error_code& ec) {
        ec.clear();
        if (!state_ || !state_->dir) {
            state_.reset();
            return *this;
        }
        for (;;) {
            errno = 0;
            struct dirent* ent = ::readdir(state_->dir);
            if (!ent) {
                if (errno != 0) ec = std::error_code(errno, std::generic_category());
                state_.reset();
                return *this;
            }
            const std::string_view name(ent->d_name);
            if (name == "." || name == "..") continue;
            entry_ = directory_entry(state_->base / name);
            return *this;
        }
    }

    friend bool operator==(const directory_iterator& a, const directory_iterator& b) {
        return a.state_ == b.state_;
    }
    friend bool operator!=(const directory_iterator& a, const directory_iterator& b) {
        return !(a == b);
    }

private:
    struct State {
        DIR* dir = nullptr;
        path base;
        ~State() {
            if (dir) ::closedir(dir);
        }
    };
    std::shared_ptr<State> state_;
    directory_entry entry_;
};

inline uintmax_t remove_all(const path& p, std::error_code& ec) {
    ec.clear();
    struct stat st{};
    if (::lstat(p.c_str(), &st) != 0) {
        if (errno == ENOENT || errno == ENOTDIR) return 0;
        ec = std::error_code(errno, std::generic_category());
        return 0;
    }
    if (!S_ISDIR(st.st_mode)) {
        if (::unlink(p.c_str()) != 0) {
            ec = std::error_code(errno, std::generic_category());
            return 0;
        }
        return 1;
    }
    uintmax_t removed = 0;
    std::vector<path> children;
    for (directory_iterator it(p, ec); !ec && it != directory_iterator(); it.increment(ec)) {
        children.push_back(it->path());
    }
    if (ec) return removed;
    for (const path& child : children) {
        removed += remove_all(child, ec);
        if (ec) return removed;
    }
    if (::rmdir(p.c_str()) != 0) {
        ec = std::error_code(errno, std::generic_category());
        return removed;
    }
    return removed + 1;
}

}  // namespace coop::permissions::fs_compat
#endif
