// ue_wrap/core/log.cpp -- thread-safe levelled logger for VotV_Coop (logcat + multivoid.log).

#include "ue_wrap/core/log.h"

#include "ue_wrap/core/paths.h"
#include "ue_wrap/core/ue_bridge.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <clocale>
#include <condition_variable>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#if defined(__ANDROID__)
  #include <android/log.h>
  #include <pthread.h>
  #include <sys/resource.h>
#endif

namespace ue_wrap::log {
namespace {

constexpr size_t kRingCapacity = 2048;
constexpr size_t kReservedUrgentSlots = 64;
constexpr size_t kWriterBatchSize = 128;

struct LogEntry {
    Level level = Level::Info;
    uint64_t seq = 0;
    std::chrono::system_clock::time_point tp{};
    char msg[1024]{};
};

// Process-lifetime state: intentionally leaked so static-destruction order at exit
// never destroys the mutex/cv/thread while another module's teardown logs.
struct AsyncState {
    std::mutex mu;
    std::condition_variable cv;
    std::condition_variable flushedCv;
    LogEntry ring[kRingCapacity]{};
    size_t head = 0;
    size_t count = 0;
    uint64_t nextSeq = 1;
    uint64_t writtenSeq = 0;
    uint64_t flushedSeq = 0;
    uint64_t flushTargetSeq = 0;
    uint64_t flushReqGen = 0;
    uint64_t flushDoneGen = 0;
    uint64_t droppedInfo = 0;
    bool writerStarted = false;
};

AsyncState& State() {
    static auto* s = new AsyncState();
    return *s;
}

std::FILE* g_file = nullptr;
bool g_openAttempted = false;
unsigned long long g_lastFlushMs = 0;
std::atomic<Sink> g_sink{nullptr};

void TryOpenLogFile() {
    if (g_file || g_openAttempted) return;
    const std::wstring dir = ue_wrap::paths::ExeDir();
    if (dir.empty()) return;
    g_openAttempted = true;
#if !defined(_WIN32)
    std::setlocale(LC_CTYPE, "C.UTF-8");
    const std::wstring path = dir + L"/multivoid.log";
    const std::wstring prev = dir + L"/multivoid.prev.log";
#else
    const std::wstring path = dir + L"\\multivoid.log";
    const std::wstring prev = dir + L"\\multivoid.prev.log";
#endif
    ue_wrap::bridge::RenameWideFile(path, prev, /*replaceExisting=*/true);
    g_file = ue_wrap::bridge::OpenWideFile(path, "w");
    if (g_file) {
        std::fprintf(g_file, "==== Multivoid log (Android ARM64) ====\n");
        std::fflush(g_file);
    }
    g_lastFlushMs = ue_wrap::bridge::MonotonicMs();
}

const char* LevelTag(Level l) {
    switch (l) {
        case Level::Warn:  return "WARN";
        case Level::Error: return "ERROR";
        default:           return "INFO";
    }
}

void FormatTimestamp(std::chrono::system_clock::time_point tp, char* out, size_t cap) {
    using namespace std::chrono;
    const auto ms = duration_cast<milliseconds>(tp.time_since_epoch()) % 1000;
    const std::time_t t = system_clock::to_time_t(tp);
    std::tm tmVal{};
#if defined(_WIN32)
    localtime_s(&tmVal, &t);
#else
    localtime_r(&t, &tmVal);
#endif
    std::snprintf(out, cap, "%02d:%02d:%02d.%03d",
                  tmVal.tm_hour, tmVal.tm_min, tmVal.tm_sec, static_cast<int>(ms.count()));
}

void WriterLoop() {
#if defined(__ANDROID__)
    ::pthread_setname_np(::pthread_self(), "VotVCoopLog");
    ::setpriority(PRIO_PROCESS, 0, 10);
#endif
    AsyncState& st = State();
    std::vector<LogEntry> batch;
    batch.reserve(kWriterBatchSize);

    for (;;) {
        uint64_t batchEndSeq = 0;
        uint64_t reqGen = 0;
        uint64_t targetFlushSeq = 0;
        uint64_t dropped = 0;

        {
            std::unique_lock<std::mutex> lk(st.mu);
            st.cv.wait_for(lk, std::chrono::milliseconds(250), [&] {
                return st.count > 0 || st.flushDoneGen < st.flushReqGen;
            });

            batch.clear();
            while (st.count > 0 && batch.size() < kWriterBatchSize) {
                batch.push_back(st.ring[st.head]);
                st.head = (st.head + 1) % kRingCapacity;
                --st.count;
            }
            if (!batch.empty()) {
                batchEndSeq = batch.back().seq;
            }
            reqGen = st.flushReqGen;
            targetFlushSeq = st.flushTargetSeq;
            dropped = st.droppedInfo;
            st.droppedInfo = 0;
        }

        TryOpenLogFile();

        bool sawUrgent = false;
        char ts[32];
        for (const LogEntry& e : batch) {
            if (e.level != Level::Info) {
                sawUrgent = true;
            }
#if defined(__ANDROID__)
            if (e.level == Level::Info) {
                __android_log_print(ANDROID_LOG_INFO, "VotVCoop", "%s", e.msg);
            }
#endif
            if (g_file) {
                FormatTimestamp(e.tp, ts, sizeof(ts));
                std::fprintf(g_file, "[%s] [%s] %s\n", ts, LevelTag(e.level), e.msg);
            }
        }
        if (dropped > 0 && g_file) {
            FormatTimestamp(std::chrono::system_clock::now(), ts, sizeof(ts));
            std::fprintf(g_file, "[%s] [WARN] logger: dropped %llu INFO line(s) (ring full)\n",
                         ts, static_cast<unsigned long long>(dropped));
        }

        const unsigned long long nowMs = ue_wrap::bridge::MonotonicMs();
        const bool needFlush = sawUrgent ||
                               (reqGen > 0) ||
                               (batchEndSeq > 0 && targetFlushSeq >= batchEndSeq) ||
                               ((nowMs - g_lastFlushMs) >= 1000ull);
        bool didFlush = false;
        if (g_file && needFlush) {
            std::fflush(g_file);
            g_lastFlushMs = nowMs;
            didFlush = true;
        } else if (!g_file && needFlush) {
            didFlush = true;
        }

        {
            std::lock_guard<std::mutex> lk(st.mu);
            if (batchEndSeq > st.writtenSeq) {
                st.writtenSeq = batchEndSeq;
            }
            if (didFlush) {
                if (st.writtenSeq > st.flushedSeq) {
                    st.flushedSeq = st.writtenSeq;
                }
                if (st.count == 0 && reqGen > st.flushDoneGen) {
                    st.flushDoneGen = reqGen;
                }
            }
        }
        st.flushedCv.notify_all();
    }
}

void EnsureWriterStartedLocked(AsyncState& st) {
    if (st.writerStarted) return;
    st.writerStarted = true;
    std::thread(&WriterLoop).detach();
}

}  // namespace

void Flush() {
    AsyncState& st = State();
    std::unique_lock<std::mutex> lk(st.mu);
    EnsureWriterStartedLocked(st);
    const uint64_t target = st.nextSeq - 1;
    if (target > st.flushTargetSeq) st.flushTargetSeq = target;
    const uint64_t myGen = ++st.flushReqGen;
    st.cv.notify_one();
    st.flushedCv.wait(lk, [&] {
        return st.flushDoneGen >= myGen && st.flushedSeq >= target;
    });
}

void SetSink(Sink sink) {
    g_sink.store(sink, std::memory_order_release);
}

void Write(Level level, const char* fmt, ...) {
#if !defined(_WIN32)
    static std::once_flag s_localeOnce;
    std::call_once(s_localeOnce, [] { std::setlocale(LC_CTYPE, "C.UTF-8"); });
#endif
    char msg[1024];
    msg[0] = '\0';
    va_list args;
    va_start(args, fmt);
    const int wrote = std::vsnprintf(msg, sizeof(msg), fmt ? fmt : "", args);
    va_end(args);
    msg[sizeof(msg) - 1] = '\0';
    if (wrote < 0 && msg[0] == '\0' && fmt) {
        std::snprintf(msg, sizeof(msg), "<format error: %.900s>", fmt);
    }

#if defined(__ANDROID__)
    if (level != Level::Info) {
        const int prio = (level == Level::Error) ? ANDROID_LOG_ERROR : ANDROID_LOG_WARN;
        __android_log_print(prio, "VotVCoop", "%s", msg);
    }
#endif

    const auto nowTp = std::chrono::system_clock::now();
    AsyncState& st = State();
    {
        std::unique_lock<std::mutex> lk(st.mu);
        EnsureWriterStartedLocked(st);
        if (level == Level::Info && st.count >= (kRingCapacity - kReservedUrgentSlots)) {
            ++st.droppedInfo;
        } else {
            if (st.count == kRingCapacity) {
                st.head = (st.head + 1) % kRingCapacity;
                --st.count;
                ++st.droppedInfo;
            }
            const size_t tail = (st.head + st.count) % kRingCapacity;
            LogEntry& dst = st.ring[tail];
            dst.level = level;
            dst.seq = st.nextSeq++;
            dst.tp = nowTp;
            std::memcpy(dst.msg, msg, sizeof(dst.msg));
            ++st.count;

            const uint64_t mySeq = dst.seq;
            if (level == Level::Error) {
                if (mySeq > st.flushTargetSeq) st.flushTargetSeq = mySeq;
                st.cv.notify_one();
                st.flushedCv.wait_for(lk, std::chrono::milliseconds(100), [&] {
                    return st.flushedSeq >= mySeq;
                });
            } else if (level == Level::Warn || st.count >= 64) {
                st.cv.notify_one();
            }
        }
    }

    if (Sink sink = g_sink.load(std::memory_order_acquire)) {
        sink(level, msg);
    }
}

}  // namespace ue_wrap::log
