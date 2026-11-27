// ue_wrap/core/log_b292.cpp -- b292 log path & address redaction helpers for Android.

#include "ue_wrap/core/log.h"

#include "ue_wrap/core/paths.h"

#include <string>
#include <string_view>

namespace ue_wrap::log {

std::wstring BasePath() {
    std::wstring dir = ue_wrap::paths::ExeDir();
    while (!dir.empty() && (dir.back() == L'/' || dir.back() == L'\\')) dir.pop_back();
    if (dir.empty()) return L"multivoid.log";
    return dir + L"/multivoid.log";
}

std::wstring CurrentPath() {
    return BasePath();
}

std::wstring PreviousPath() {
    std::wstring p = BasePath();
    const size_t n = p.size();
    if (n > 4 && p.compare(n - 4, 4, L".log") == 0) {
        return p.substr(0, n - 4) + L".prev.log";
    }
    return p + L".prev";
}

std::string Addr(std::string_view value) {
    std::string out;
    out.reserve(sizeof(kAddrOpen) + value.size() + sizeof(kAddrClose));
    out += kAddrOpen;
    for (size_t i = 0; i < value.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(value[i]);
        const bool bracket = c == 0xE2 && i + 2 < value.size() &&
                             static_cast<unsigned char>(value[i + 1]) == 0x9F &&
                             (static_cast<unsigned char>(value[i + 2]) == 0xA8 ||
                              static_cast<unsigned char>(value[i + 2]) == 0xA9);
        if (bracket) {
            out += '?';
            i += 2;
        } else if (c == '\r' || c == '\n') {
            out += '?';
        } else {
            out += static_cast<char>(c);
        }
    }
    out += kAddrClose;
    return out;
}

}  // namespace ue_wrap::log
