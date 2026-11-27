// coop/net/peer_identity.cpp -- Android port of b292 peer_identity.

#include "coop/net/peer_identity.h"

#include "coop/atomic_file/atomic_file.h"
#include "coop/config/config.h"
#include "coop/config/config_registry.h"
#include "identity_crypto.h"
#include "identity_key_file.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/paths.h"
#include "ue_wrap/core/ue_bridge.h"

#include <steam/steamnetworkingtypes.h>
#include <steam/isteamnetworkingsockets.h>
#include <steam/isteamnetworkingutils.h>

#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <unistd.h>
#include <vector>

namespace coop::net::peer_identity {
namespace {

using identity_crypto::FromHex;
using identity_crypto::RandomBytes;
using identity_crypto::Sha256;
using identity_crypto::ToHex;
using identity_key_file::AccountKeyFileName;
using identity_key_file::AccountKeyFilePath;
using identity_key_file::KeyFilePath;
using identity_key_file::ReadKeyFile;
using identity_key_file::ReadResult;
using identity_key_file::WriteKeyFile;

std::mutex  g_mu;
bool        g_loaded = false;
uint8_t     g_priv[identity_key_file::kPrivKeyBytes]{};
PubKey      g_pub{};
std::string g_guid;
std::string g_identityString;

void DeriveFromSeed(const uint8_t seed[identity_key_file::kPrivKeyBytes]) {
    std::memcpy(g_priv, seed, identity_key_file::kPrivKeyBytes);
    ed25519_publickey(g_priv, g_pub.data());
    g_guid = GuidForPublicKey(g_pub);
    g_identityString = "gen:" + ToHex(g_pub.data(), g_pub.size());
}

}  // namespace

bool Load() {
    std::lock_guard<std::mutex> lk(g_mu);
    if (g_loaded) return true;
    uint8_t seed[identity_key_file::kPrivKeyBytes]{};
    const identity_key_file::Found found = identity_key_file::Find(seed);
    if (!found.loaded) {
        // Fallback to ephemeral in-memory key if storage is unavailable
        if (!identity_crypto::RandomBytes(seed, sizeof(seed))) {
            UE_LOGE("peer_identity: CSPRNG unavailable (outcome=%d err=%lu)",
                    static_cast<int>(found.outcome), found.error);
            return false;
        }
        UE_LOGW("peer_identity: durable key unavailable (err=%lu) -- using session ephemeral key",
                found.error);
    } else {
        UE_LOGI("peer_identity: %s durable identity %s",
                found.outcome == identity_key_file::Found::Outcome::Created ? "created" : "loaded",
                ue_wrap::bridge::WideToUtf8(found.path).c_str());
    }
    DeriveFromSeed(seed);
    std::memset(seed, 0, sizeof(seed));
    g_loaded = true;
    return true;
}

bool Ready() {
    std::lock_guard<std::mutex> lk(g_mu);
    return g_loaded;
}

const PubKey& LocalPublicKey() {
    Load();
    return g_pub;
}

std::string LocalGuid() {
    Load();
    return g_guid;
}

bool RandomBytes(void* out, size_t len) {
    return identity_crypto::RandomBytes(out, len);
}

const std::string& LocalIdentityString() {
    Load();
    return g_identityString;
}

bool PublicKeyFromIdentityString(const std::string& identity, PubKey& out) {
    static constexpr char kPrefix[] = "gen:";
    static constexpr size_t kPrefixLen = sizeof(kPrefix) - 1;
    if (identity.size() != kPrefixLen + kPubKeyBytes * 2) return false;
    if (identity.compare(0, kPrefixLen, kPrefix) != 0) return false;
    return FromHex(identity.substr(kPrefixLen), out.data(), out.size());
}

std::string GuidForPublicKey(const PubKey& pub) {
    uint8_t digest[32];
    if (!Sha256(pub.data(), pub.size(), digest)) return {};
    return ToHex(digest, 16);
}

bool InstallInto(ISteamNetworkingSockets* sockets) {
    if (!sockets) return false;
    if (!Load()) return false;
    SteamNetworkingIdentity self;
    self.Clear();
    if (!self.SetGenericBytes(g_pub.data(), g_pub.size())) {
        UE_LOGE("peer_identity: SetGenericBytes refused a %d-byte key", kPubKeyBytes);
        return false;
    }
    sockets->ResetIdentity(&self);
    UE_LOGI("peer_identity: identity installed -- guid %s", g_guid.c_str());
    return true;
}

Sig SignBlob(const uint8_t* data, size_t len) {
    Load();
    Sig sig{};
    ed25519_sign(data, len, g_priv, g_pub.data(), sig.data());
    return sig;
}

bool VerifyBlob(const PubKey& pub, const uint8_t* data, size_t len, const Sig& sig) {
    return ed25519_sign_open(data, len, pub.data(), sig.data()) == 0;
}

static bool RunSelftestBody() {
    int pass = 0, total = 0;
    auto check = [&](bool ok, const char* what) {
        ++total;
        if (ok) { ++pass; return; }
        UE_LOGE("peer_identity selftest FAIL: %s", what);
    };

    {
        uint8_t d[32]{};
        const bool ok = Sha256("abc", 3, d);
        check(ok, "SHA-256 provider unavailable");
        check(ok && ToHex(d, 32) ==
              "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",
              "SHA-256(\"abc\") != the published digest");
        uint8_t d2[32]{};
        check(Sha256("", 0, d2) && ToHex(d2, 32) ==
              "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855",
              "SHA-256(\"\") != the published digest");
    }

    struct Kat { const char* sk; const char* pk; const char* msg; const char* sig; };
    static const Kat kats[] = {
        { "9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60",
          "d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a",
          "",
          "e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e065224901555fb8821590a"
          "33bacc61e39701cf9b46bd25bf5f0595bbe24655141438e7a100b" },
        { "4ccd089b28ff96da9db6c346ec114e0f5b8a319f35aba624da8cf6ed4fb8a6fb",
          "3d4017c3e843895a92b70aa74d1b7ebc9c982ccf2ec4968cc0cd55f12af4660c",
          "72",
          "92a009a9f0d4cab8720e820b5f642540a2b27b5416503f8fb3762223ebdb69da085ac1e43e15"
          "996e458f3613d0f11d8c387b2eaeb4302aeeb00d291612bb0c00" },
    };
    for (const Kat& k : kats) {
        uint8_t sk[32]{}, pkExpect[32]{}, pkGot[32]{}, sigExpect[64]{}, sigGot[64]{};
        std::vector<uint8_t> msg(std::strlen(k.msg) / 2);
        const bool parsed = FromHex(k.sk, sk, 32) && FromHex(k.pk, pkExpect, 32) &&
                            FromHex(k.sig, sigExpect, 64) &&
                            (msg.empty() || FromHex(k.msg, msg.data(), msg.size()));
        check(parsed, "selftest vector failed to parse");
        if (!parsed) continue;
        ed25519_publickey(sk, pkGot);
        check(std::memcmp(pkGot, pkExpect, 32) == 0,
              "ed25519_publickey != the RFC 8032 vector");
        ed25519_sign(msg.data(), msg.size(), sk, pkGot, sigGot);
        check(std::memcmp(sigGot, sigExpect, 64) == 0,
              "ed25519_sign != the RFC 8032 vector");
        check(ed25519_sign_open(msg.data(), msg.size(), pkExpect, sigExpect) == 0,
              "ed25519_sign_open rejected a valid RFC 8032 signature");
        uint8_t tampered[64];
        std::memcpy(tampered, sigExpect, 64);
        tampered[0] ^= 0x01;
        check(ed25519_sign_open(msg.data(), msg.size(), pkExpect, tampered) != 0,
              "ed25519_sign_open ACCEPTED a tampered signature");
    }

    if (Load()) {
        static const uint8_t kBlob[] = "multivoid-peer-identity-selftest";
        const Sig sig = SignBlob(kBlob, sizeof(kBlob) - 1);
        check(VerifyBlob(g_pub, kBlob, sizeof(kBlob) - 1, sig),
              "our own signature did not verify against our own identity");
        Sig bad = sig; bad[0] ^= 0x01;
        check(!VerifyBlob(g_pub, kBlob, sizeof(kBlob) - 1, bad),
              "a tampered signature verified against our own identity");
        check(GuidForPublicKey(g_pub) == g_guid && g_guid.size() == 32,
              "the derived guid is not stable / not 32 chars");
        SteamNetworkingIdentity parsed;
        parsed.Clear();
        check(!g_identityString.empty() && g_identityString.size() == 68 &&
              parsed.ParseString(g_identityString.c_str()),
              "GNS refused to parse our own rendered identity");
    }

    if (pass == total) {
        UE_LOGI("peer_identity selftest: ALL PASS (%d checks)", total);
        return true;
    }
    UE_LOGE("peer_identity selftest: %d/%d checks passed", pass, total);
    return false;
}

bool RunSelftest() {
    static std::once_flag ran;
    static bool verdict = false;
    std::call_once(ran, [] { verdict = RunSelftestBody(); });
    return verdict;
}

bool RunBindingSelftest() {
    static std::once_flag ran;
    static bool verdict = false;
    std::call_once(ran, [] {
        using identity_key_file::Binding;
        using identity_key_file::JudgeBinding;
        using identity_key_file::ParseKeyText;
        const std::string b1 = identity_crypto::BindingValue("abc");
        const std::string b2 = identity_crypto::BindingValue("ABC");
        bool ok = (b1 == b2) && (identity_crypto::BindingValue("") == "none") &&
                  (JudgeBinding(b1, b1) == Binding::Match) &&
                  (JudgeBinding("none", b1) == Binding::Rebind);
        uint8_t seed[identity_key_file::kPrivKeyBytes]{};
        std::string bound;
        const std::string hex(64, 'a');
        ok = ok && (ParseKeyText("# h\nkey=" + hex + "\nbound=" + b1 + "\n", seed, &bound) ==
                    ReadResult::Loaded && bound == b1);
        UE_LOGI("identity binding selftest: %s", ok ? "ALL PASS (android checks)" : "FAIL");
        verdict = ok;
    });
    return verdict;
}

}  // namespace coop::net::peer_identity
