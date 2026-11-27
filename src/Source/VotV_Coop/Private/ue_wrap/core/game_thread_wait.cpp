// ue_wrap/core/game_thread_wait.cpp -- RunAndWait, the game-thread wait with completion sentinel.

#include "ue_wrap/core/game_thread.h"

#include "ue_wrap/core/log.h"

#include <chrono>
#include <memory>
#include <thread>

namespace ue_wrap::game_thread {

int RunAndWait(std::function<void(std::atomic<int>&)> body) {
    if (IsGameThread()) {
        static std::atomic<int> s_said{0};
        if (s_said.fetch_add(1) < 3) {
            UE_LOGE("game_thread: RunAndWait called on the game thread, which would wait on itself -- "
                    "answered kTaskFaulted (said for the first three)");
        }
        return kTaskFaulted;
    }
    auto done = std::make_shared<std::atomic<int>>(0);
    Post([done, body = std::move(body)]() mutable {
        struct Settle {
            std::atomic<int>& d;
            ~Settle() {
                int none = 0;
                d.compare_exchange_strong(none, kTaskFaulted);
            }
        } settle{*done};
        body(*done);
    });
    while (done->load() == 0) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return done->load();
}

}  // namespace ue_wrap::game_thread
