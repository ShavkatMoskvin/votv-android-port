// coop/save/slot_file_read.cpp -- see coop/save/slot_file_read.h (Android bridge file I/O).

#include "coop/save/slot_file_read.h"

#include "ue_wrap/core/log.h"
#include "ue_wrap/core/ue_bridge.h"

#include <atomic>
#include <cstdio>

namespace coop::slot_file_read {
namespace {

constexpr uint64_t kStablePollMs = 300;

}  // namespace

uint32_t Crc32(const uint8_t* data, size_t len) {
    static uint32_t table[256];
    static std::atomic<bool> init{false};
    if (!init.load(std::memory_order_acquire)) {
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k) c = (c & 1) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
            table[i] = c;
        }
        init.store(true, std::memory_order_release);
    }
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; ++i) crc = table[(crc ^ data[i]) & 0xFF] ^ (crc >> 8);
    return crc ^ 0xFFFFFFFFu;
}

bool ReadWholeFile(const std::wstring& p, std::vector<uint8_t>& out) {
    out.clear();
    if (p.empty()) return false;
    bool isDir = false;
    uint64_t size = 0;
    int64_t ms = 0, mns = 0;
    if (!ue_wrap::bridge::StatWidePath(p, isDir, size, ms, mns) || isDir || size == 0) {
        return false;
    }
    std::FILE* f = ue_wrap::bridge::OpenWideFile(p, "rb");
    if (!f) return false;
    out.resize(static_cast<size_t>(size));
    size_t totalRead = 0;
    while (totalRead < out.size()) {
        const size_t got = std::fread(out.data() + totalRead, 1, out.size() - totalRead, f);
        if (got == 0) break;
        totalRead += got;
    }
    const bool eofOrGood = (totalRead == out.size()) && !std::ferror(f);
    std::fclose(f);
    if (!eofOrGood) {
        out.clear();
        return false;
    }
    return true;
}

Poll PollStable(StableRead& st, const std::wstring& file, int slot, std::vector<uint8_t>& out,
                uint32_t& crc) {
    const uint64_t now = static_cast<uint64_t>(ue_wrap::bridge::MonotonicMs());
    if (now - st.lastProbeTick < kStablePollMs) return Poll::Waiting;
    st.lastProbeTick = now;

    bool isDir = false;
    uint64_t size = 0;
    int64_t mtimeSec = 0, mtimeNs = 0;
    if (!ue_wrap::bridge::StatWidePath(file, isDir, size, mtimeSec, mtimeNs) || isDir) {
        return ++st.readAttempts >= 4 ? Poll::Unreadable : Poll::Waiting;
    }
    const int64_t mtime = mtimeSec * 1000000000LL + mtimeNs;

    if (size != st.lastSize || mtime != st.lastMtime) {
        st.lastSize = size;
        st.lastMtime = mtime;
        st.stableCount = 1;
        st.haveFirstRead = false;
        return Poll::Waiting;
    }
    if (++st.stableCount < 3) return Poll::Waiting;

    if (!ReadWholeFile(file, out) || out.empty()) {
        return ++st.readAttempts >= 4 ? Poll::Unreadable : Poll::Waiting;
    }
    crc = Crc32(out.data(), out.size());
    if (!st.haveFirstRead) {
        st.haveFirstRead = true;
        st.firstReadCrc = crc;
        return Poll::Waiting;
    }
    if (crc != st.firstReadCrc) {
        UE_LOGW("save_transfer: slot %d double-read CRC mismatch (file changing) -- re-probing", slot);
        st.haveFirstRead = false;
        st.stableCount = 0;
        return Poll::Waiting;
    }
    return Poll::Ready;
}

}  // namespace coop::slot_file_read
