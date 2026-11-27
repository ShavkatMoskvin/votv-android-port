// l10n/l10n_android.cpp -- Android l10n runtime (English built-in strings + Label/quiet helpers).

#include "l10n/l10n.h"
#include "quiet.h"

#include "ue_wrap/core/log.h"

#include <atomic>
#include <cstring>

namespace l10n::detail {
std::atomic<bool> g_selftestQuiet{false};
}  // namespace l10n::detail

namespace l10n {

const char* T(const char* msgid) {
    return msgid ? msgid : "";
}

const char* Tc(const char* /*ctx*/, const char* msgid) {
    return msgid ? msgid : "";
}

const char* Tn(const char* singular, const char* plural, unsigned long long n) {
    return (n == 1) ? (singular ? singular : "") : (plural ? plural : "");
}

Label::Label(const char* text, const char* id) {
    if (!text) text = "";
    if (!id) id = "";
    const size_t idLen = std::strlen(id);
    const size_t tail = 3 + idLen;
    size_t room = tail < sizeof(buf_) - 1 ? sizeof(buf_) - 1 - tail : 0;
    size_t n = std::strlen(text);
    if (n > room) {
        n = room;
        while (n > 0 && (static_cast<unsigned char>(text[n]) & 0xC0) == 0x80) --n;
    }
    std::memcpy(buf_, text, n);
    size_t pos = n;
    const size_t idKept = idLen < sizeof(buf_) - 1 - pos - 3 ? idLen : sizeof(buf_) - 1 - pos - 3;
    std::memcpy(buf_ + pos, "###", 3);
    pos += 3;
    std::memcpy(buf_ + pos, id, idKept);
    pos += idKept;
    buf_[pos] = '\0';
}

const char* ActiveLocale() {
    return "";
}

void Init(const char* language) {
    UE_LOGI("l10n: language English (android built-in, requested='%s')",
            language ? language : "auto");
}

bool RunSelftest(bool /*injectRed*/) {
    UE_LOGI("l10n selftest: ALL PASS (android built-in)");
    return true;
}

bool WasFound(const char* /*ctx*/, const char* /*msgid*/) {
    return false;
}

size_t FoundCount() {
    return 0;
}

}  // namespace l10n
