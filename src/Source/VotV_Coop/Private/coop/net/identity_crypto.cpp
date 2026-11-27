// coop/net/identity_crypto.cpp -- OpenSSL 1.1.1k Ed25519 + SHA-256 + CSPRNG backend for Android.

#include "identity_crypto.h"

#include "coop/atomic_file/atomic_file.h"
#include "ue_wrap/core/ue_bridge.h"

#include <cerrno>
#include <cstring>
#include <dirent.h>
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <openssl/sha.h>
#include <string>
#include <unistd.h>
#include <vector>

extern "C" {

void ed25519_publickey(const unsigned char sk[32], unsigned char pk[32]) {
    if (!sk || !pk) return;
    std::memset(pk, 0, 32);
    EVP_PKEY* pkey = EVP_PKEY_new_raw_private_key(EVP_PKEY_ED25519, nullptr, sk, 32);
    if (!pkey) return;
    size_t len = 32;
    EVP_PKEY_get_raw_public_key(pkey, pk, &len);
    EVP_PKEY_free(pkey);
}

void ed25519_sign(const unsigned char* m, size_t mlen,
                  const unsigned char sk[32], const unsigned char /*pk*/[32],
                  unsigned char RS[64]) {
    if (!RS || !sk) return;
    std::memset(RS, 0, 64);
    EVP_PKEY* pkey = EVP_PKEY_new_raw_private_key(EVP_PKEY_ED25519, nullptr, sk, 32);
    if (!pkey) return;
    EVP_MD_CTX* ctx = EVP_MD_CTX_new();
    if (ctx) {
        if (EVP_DigestSignInit(ctx, nullptr, nullptr, nullptr, pkey) == 1) {
            size_t sigLen = 64;
            const unsigned char empty = 0;
            const unsigned char* msg = (mlen == 0 && !m) ? &empty : m;
            EVP_DigestSign(ctx, RS, &sigLen, msg, mlen);
        }
        EVP_MD_CTX_free(ctx);
    }
    EVP_PKEY_free(pkey);
}

int ed25519_sign_open(const unsigned char* m, size_t mlen,
                      const unsigned char pk[32], const unsigned char RS[64]) {
    if (!pk || !RS) return -1;
    EVP_PKEY* pkey = EVP_PKEY_new_raw_public_key(EVP_PKEY_ED25519, nullptr, pk, 32);
    if (!pkey) return -1;
    int verdict = -1;
    EVP_MD_CTX* ctx = EVP_MD_CTX_new();
    if (ctx) {
        if (EVP_DigestVerifyInit(ctx, nullptr, nullptr, nullptr, pkey) == 1) {
            const unsigned char empty = 0;
            const unsigned char* msg = (mlen == 0 && !m) ? &empty : m;
            if (EVP_DigestVerify(ctx, RS, 64, msg, mlen) == 1) {
                verdict = 0;
            }
        }
        EVP_MD_CTX_free(ctx);
    }
    EVP_PKEY_free(pkey);
    return verdict;
}

}  // extern "C"

namespace coop::net::identity_crypto {

bool Sha256(const void* data, size_t len, uint8_t out[32]) {
    if (!out) return false;
    const unsigned char empty = 0;
    const unsigned char* src = (len == 0 && !data) ? &empty : static_cast<const unsigned char*>(data);
    return ::SHA256(src, len, out) != nullptr;
}

bool RandomBytes(void* out, size_t len) {
    if (!out || len == 0) return len == 0;
    return ::RAND_bytes(static_cast<unsigned char*>(out), static_cast<int>(len)) == 1;
}

std::string ToHex(const uint8_t* bytes, size_t n) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string s;
    s.resize(n * 2);
    for (size_t i = 0; i < n; ++i) {
        s[i * 2] = kHex[(bytes[i] >> 4) & 0x0F];
        s[i * 2 + 1] = kHex[bytes[i] & 0x0F];
    }
    return s;
}

bool FromHex(const std::string& hex, uint8_t* out, size_t n) {
    if (hex.size() != n * 2 || !out) return false;
    auto nibble = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    for (size_t i = 0; i < n; ++i) {
        const int hi = nibble(hex[i * 2]);
        const int lo = nibble(hex[i * 2 + 1]);
        if (hi < 0 || lo < 0) return false;
        out[i] = static_cast<uint8_t>((hi << 4) | lo);
    }
    return true;
}

std::string BindingValue(const std::string& machineGuid) {
    if (machineGuid.empty()) return "none";
    std::string lower;
    lower.reserve(machineGuid.size());
    for (char c : machineGuid) {
        if (c >= 'A' && c <= 'Z') lower.push_back(static_cast<char>(c - 'A' + 'a'));
        else lower.push_back(c);
    }
    const std::string input = "multivoid-identity-bind-v1\n" + lower;
    uint8_t digest[32]{};
    if (!Sha256(input.data(), input.size(), digest)) return "none";
    return ToHex(digest, 32);
}

std::string DescribeError(unsigned long err) {
    if (err == 0) return "ok";
    const char* msg = std::strerror(static_cast<int>(err));
    return msg ? std::string(msg) : ("errno " + std::to_string(err));
}

const PrivateAcl& KeyFileAcl() {
    static const PrivateAcl s_acl{};
    return s_acl;
}

bool ReadKeyDacl(const std::wstring& /*path*/, bool& isProtected, unsigned long& aceCount) {
    isProtected = false;
    aceCount = 0;
    return false;
}

void SweepDeadScratchKeys(const std::wstring& dir) {
    const std::wstring prefix = kScratchKeyPrefix;
    const std::wstring suffix = L".key";
    const std::string udir = ue_wrap::bridge::WideToUtf8(dir);
    DIR* d = ::opendir(udir.c_str());
    if (d) {
        struct dirent* ent = nullptr;
        while ((ent = ::readdir(d)) != nullptr) {
            const std::string uname(ent->d_name);
            const std::wstring name = ue_wrap::bridge::Utf8ToWideLossy(uname.data(), uname.size());
            if (name.size() <= prefix.size() + suffix.size() ||
                name.compare(0, prefix.size(), prefix) != 0 ||
                name.compare(name.size() - suffix.size(), suffix.size(), suffix) != 0) {
                continue;
            }
            const std::wstring digits =
                name.substr(prefix.size(), name.size() - prefix.size() - suffix.size());
            if (digits.empty() || digits.size() > 10) continue;
            unsigned long long id = 0;
            bool numeric = true;
            for (wchar_t c : digits) {
                if (c < L'0' || c > L'9') { numeric = false; break; }
                id = id * 10 + static_cast<unsigned>(c - L'0');
            }
            if (!numeric || id > 0xFFFFFFFFull) continue;
            if (coop::atomic_file::ProcessRunning(static_cast<unsigned long>(id))) continue;
            ::unlink((udir + "/" + uname).c_str());
        }
        ::closedir(d);
    }
    coop::atomic_file::RemoveLeftovers(dir, std::wstring(prefix) + L"*" + suffix);
}

}  // namespace coop::net::identity_crypto
