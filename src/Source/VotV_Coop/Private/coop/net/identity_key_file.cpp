// coop/net/identity_key_file.cpp -- POSIX / Android durable player identity key storage.

#include "identity_key_file.h"

#include "identity_crypto.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/paths.h"
#include "ue_wrap/core/ue_bridge.h"

#include <cerrno>
#include <fcntl.h>
#include <string>
#include <unistd.h>

namespace coop::net::identity_key_file {
namespace {

using identity_crypto::FromHex;
using identity_crypto::Sha256;
using identity_crypto::ToHex;

std::wstring JoinPath(const std::wstring& dir, const std::wstring& name) {
    if (dir.empty()) return {};
    if (dir.back() == L'/' || dir.back() == L'\\') return dir + name;
    return dir + L"/" + name;
}

std::wstring KeyFileName() {
    return L"multivoid_identity.key";
}

}  // namespace

std::wstring KeyFilePath() {
    return JoinPath(ue_wrap::paths::ModDataDir(), KeyFileName());
}

std::wstring AccountKeyFileName(const uint8_t* sid, size_t n) {
    if (sid == nullptr || n == 0) return {};
    uint8_t digest[32]{};
    if (!Sha256(sid, n, digest)) return {};
    std::wstring name = L"multivoid_identity_";
    for (char c : ToHex(digest, 8)) name.push_back(static_cast<wchar_t>(c));
    return name + L".key";
}

std::wstring AccountKeyFilePath() {
    return {};
}

ReadResult ParseKeyText(const std::string& text, uint8_t priv[kPrivKeyBytes], std::string* boundOut) {
    if (boundOut) boundOut->clear();
    auto trimmed = [](std::string s) {
        while (!s.empty() && (s.back() == '\r' || s.back() == '\n' || s.back() == ' ' || s.back() == '\t'))
            s.pop_back();
        return s;
    };
    ReadResult result = ReadResult::Malformed;
    bool haveKey = false;
    bool haveBound = false;
    size_t pos = 0;
    while (pos < text.size()) {
        size_t nl = text.find('\n', pos);
        if (nl == std::string::npos) nl = text.size();
        const std::string line = text.substr(pos, nl - pos);
        pos = nl + 1;
        if (line.empty() || line[0] == '#') continue;
        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        if (!haveKey && line.compare(0, eq, "key") == 0) {
            haveKey = true;
            result = FromHex(trimmed(line.substr(eq + 1)), priv, kPrivKeyBytes)
                         ? ReadResult::Loaded
                         : ReadResult::Malformed;
        } else if (!haveBound && line.compare(0, eq, "bound") == 0) {
            haveBound = true;
            if (boundOut) *boundOut = trimmed(line.substr(eq + 1));
        }
    }
    return result;
}

Binding JudgeBinding(const std::string& fileBound, const std::string& want) {
    if (want == "none") return Binding::MachineUnknown;
    if (fileBound == want) return Binding::Match;
    if (fileBound == "none") return Binding::Rebind;
    return Binding::Foreign;
}

ReadResult ReadKeyFile(const std::wstring& path, uint8_t priv[kPrivKeyBytes], std::string* boundOut,
                       unsigned long* errorOut) {
    if (errorOut) *errorOut = 0;
    if (boundOut) boundOut->clear();
    if (path.empty()) return ReadResult::Missing;
    const std::string upath = ue_wrap::bridge::WideToUtf8(path);
    const int fd = ::open(upath.c_str(), O_RDONLY);
    if (fd < 0) {
        const int e = errno;
        if (errorOut) *errorOut = static_cast<unsigned long>(e);
        if (e == ENOENT || e == ENOTDIR) return ReadResult::Missing;
        if (e == EACCES || e == EPERM) return ReadResult::Denied;
        return ReadResult::Unreadable;
    }
    char buf[4096];
    const ssize_t n = ::read(fd, buf, sizeof(buf) - 1);
    const int readErr = errno;
    ::close(fd);
    if (n < 0) {
        if (errorOut) *errorOut = static_cast<unsigned long>(readErr);
        return ReadResult::Unreadable;
    }
    return ParseKeyText(std::string(buf, static_cast<size_t>(n)), priv, boundOut);
}

bool WriteKeyFile(const std::wstring& path, const uint8_t priv[kPrivKeyBytes], const std::string& bound,
                  unsigned long* errorOut, coop::atomic_file::Mode mode) {
    if (errorOut) *errorOut = 0;
    if (path.empty()) return false;
    std::string text =
        "# Multivoid durable player identity -- KEEP THIS FILE SECRET.\n"
        "key=";
    text += ToHex(priv, kPrivKeyBytes);
    text += "\nbound=" + bound + "\n";
    const coop::atomic_file::Result r =
        coop::atomic_file::Write(path, text, mode, coop::atomic_file::Sync::ToDisk, nullptr, 0600);
    if (errorOut) *errorOut = r.error;
    return r.ok();
}

Found Find(uint8_t priv[kPrivKeyBytes]) {
    Found f;
    f.bindValue = "android";
    const std::wstring path = KeyFilePath();
    if (path.empty()) return f;

    unsigned long err = 0;
    std::string bound;
    const ReadResult r = ReadKeyFile(path, priv, &bound, &err);
    if (r == ReadResult::Loaded) {
        f.loaded = true;
        f.outcome = Found::Outcome::Loaded;
        f.path = path;
        return f;
    }
    if (r == ReadResult::Missing) {
        if (identity_crypto::RandomBytes(priv, kPrivKeyBytes) &&
            WriteKeyFile(path, priv, f.bindValue, &err, coop::atomic_file::Mode::CreateOnly)) {
            f.loaded = true;
            f.outcome = Found::Outcome::Created;
            f.path = path;
            return f;
        }
        // Retry read if another race created it
        if (ReadKeyFile(path, priv, &bound, &err) == ReadResult::Loaded) {
            f.loaded = true;
            f.outcome = Found::Outcome::Loaded;
            f.path = path;
            return f;
        }
    }
    f.error = err;
    f.path = path;
    f.outcome = (r == ReadResult::Denied) ? Found::Outcome::Denied
              : (r == ReadResult::Malformed) ? Found::Outcome::Malformed
              : Found::Outcome::Unreadable;
    return f;
}

}  // namespace coop::net::identity_key_file
