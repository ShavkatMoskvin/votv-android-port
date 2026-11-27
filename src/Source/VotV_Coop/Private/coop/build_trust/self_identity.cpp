// coop/build_trust/self_identity.cpp -- Android build identity (no Windows PE module sig).

#include "coop/build_trust/build_trust.h"

#include "coop/config/config.h"
#include "coop/config/config_registry.h"
#include "coop/net/protocol.h"
#include "coop/version.h"
#include "identity_crypto.h"
#include "ue_wrap/core/log.h"

#include <cstring>
#include <mutex>
#include <string>

namespace coop::build_trust {
namespace {

BuildIdentity g_self;
std::once_flag g_once;

std::string HexLower(const uint8_t* p, size_t n) {
    static const char kHex[] = "0123456789abcdef";
    std::string out;
    out.resize(n * 2);
    for (size_t i = 0; i < n; ++i) {
        out[i * 2] = kHex[p[i] >> 4];
        out[i * 2 + 1] = kHex[p[i] & 0xF];
    }
    return out;
}

}  // namespace

void ComputeSelf() {
    std::call_once(g_once, [] {
        const std::string tag =
            std::string("multivoid-android-") + coop::version::kGameTarget + "-" +
            std::to_string(coop::net::kProtocolVersion);
        if (coop::net::identity_crypto::Sha256(tag.data(), tag.size(), g_self.sha256)) {
            g_self.step = SelfStep::NoSigFile;
        } else {
            g_self.step = SelfStep::HashFailed;
        }
        UE_LOGI("boot: android build sha %s (self-built APK, step=%s)",
                HexLower(g_self.sha256, 4).c_str(), StepName(g_self.step));
    });
}

const BuildIdentity& Self() {
    ComputeSelf();
    return g_self;
}

bool SelfIsOfficial() {
    const BuildIdentity& id = Self();
    if (id.step != SelfStep::SigPresent) return false;
    return SignatureVerifies(
        id.sig, coop::config::ResolveFlag(coop::config_registry::rows::build_trust_test_key));
}

const char* StepName(SelfStep step) {
    switch (step) {
        case SelfStep::NotComputed: return "NotComputed";
        case SelfStep::NoModulePath: return "NoModulePath";
        case SelfStep::ReadFailed: return "ReadFailed";
        case SelfStep::HashFailed: return "HashFailed";
        case SelfStep::NoSigFile: return "NoSigFile";
        case SelfStep::SigMalformed: return "SigMalformed";
        case SelfStep::TargetMismatch: return "TargetMismatch";
        case SelfStep::BuildMismatch: return "BuildMismatch";
        case SelfStep::HashMismatch: return "HashMismatch";
        case SelfStep::SigPresent: return "SigPresent";
    }
    return "Unknown";
}

const char* StatusSuffix() {
    return SelfIsOfficial() ? "" : " (unofficial build)";
}

std::string SelfShaHex() {
    const BuildIdentity& id = Self();
    return HexLower(id.sha256, kShaBytes);
}

std::string SelfSigHex() {
    const BuildIdentity& id = Self();
    if (id.step != SelfStep::SigPresent) return {};
    return HexLower(id.sig.sig, kSigBytes);
}

}  // namespace coop::build_trust
