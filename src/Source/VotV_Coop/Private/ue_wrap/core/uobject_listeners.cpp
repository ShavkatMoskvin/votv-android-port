// ue_wrap/core/uobject_listeners.cpp -- FUObjectCreateListener / FUObjectDeleteListener backed queue.

#include "ue_wrap/core/uobject_listeners.h"

#include "CoreMinimal.h"
#include "UObject/UObjectArray.h"
#include "UObject/UObjectBase.h"

#include "ue_wrap/core/log.h"
#include "ue_wrap/core/reflection.h"

#include <atomic>
#include <cstdlib>
#include <mutex>
#include <vector>

namespace ue_wrap::uobject_listeners {
namespace {

std::atomic<bool> g_armed{false};
std::atomic<bool> g_hasPending{false};
bool g_installed = false;
std::mutex g_mu;
std::vector<Event> g_queue;
std::vector<Event> g_scratch;
size_t g_highWater = 0;
std::atomic<uint64_t> g_created{0};
std::atomic<uint64_t> g_deleted{0};

void Record(const ::UObjectBase* object, int32 index, bool created) {
    void* obj = const_cast<::UObjectBase*>(object);
    void* cls = created && obj ? reflection::ClassOf(obj) : nullptr;
    std::lock_guard<std::mutex> lk(g_mu);
    g_queue.push_back(Event{obj, cls, static_cast<int32_t>(index), created});
    g_hasPending.store(true, std::memory_order_release);
    if (g_queue.size() > g_highWater) {
        g_highWater = g_queue.size();
    }
}

class CreateListener final : public ::FUObjectArray::FUObjectCreateListener {
public:
    void NotifyUObjectCreated(const ::UObjectBase* Object, int32 Index) override {
        if (!g_armed.load(std::memory_order_acquire)) return;
        g_created.fetch_add(1, std::memory_order_relaxed);
        Record(Object, Index, /*created=*/true);
    }

    void OnUObjectArrayShutdown() override {
        g_armed.store(false, std::memory_order_release);
        ::GUObjectArray.RemoveUObjectCreateListener(this);
    }
};

class DeleteListener final : public ::FUObjectArray::FUObjectDeleteListener {
public:
    void NotifyUObjectDeleted(const ::UObjectBase* Object, int32 Index) override {
        if (!g_armed.load(std::memory_order_acquire)) return;
        g_deleted.fetch_add(1, std::memory_order_relaxed);
        Record(Object, Index, /*created=*/false);
    }

    void OnUObjectArrayShutdown() override {
        g_armed.store(false, std::memory_order_release);
        ::GUObjectArray.RemoveUObjectDeleteListener(this);
    }
};

CreateListener g_createListener;
DeleteListener g_deleteListener;

}  // namespace

bool Install() {
    if (g_installed) {
        g_armed.store(true, std::memory_order_release);
        return true;
    }
    if (!reflection::Resolve()) {
        UE_LOGE("uobject_listeners: reflection unresolved");
        return false;
    }
    ::GUObjectArray.AddUObjectCreateListener(&g_createListener);
    ::GUObjectArray.AddUObjectDeleteListener(&g_deleteListener);
    g_armed.store(true, std::memory_order_release);
    g_installed = true;
    UE_LOGI("uobject_listeners: installed on GUObjectArray");
    return true;
}

void Uninstall() {
    g_armed.store(false, std::memory_order_release);
    std::lock_guard<std::mutex> lk(g_mu);
    g_queue.clear();
    g_queue.shrink_to_fit();
    g_hasPending.store(false, std::memory_order_release);
}

bool HasPending() {
    return g_hasPending.load(std::memory_order_acquire);
}

size_t Drain(std::vector<Event>& out) {
    g_scratch.clear();
    {
        std::lock_guard<std::mutex> lk(g_mu);
        g_hasPending.store(false, std::memory_order_release);
        if (g_queue.empty()) return 0;
        g_scratch.swap(g_queue);
    }
    const size_t n = g_scratch.size();
    out.insert(out.end(), g_scratch.begin(), g_scratch.end());
    g_scratch.clear();
    if (g_scratch.capacity() > 4096) {
        std::vector<Event>().swap(g_scratch);
    }
    {
        std::lock_guard<std::mutex> lk(g_mu);
        if (g_queue.capacity() > 4096 && g_queue.empty()) {
            std::vector<Event>().swap(g_queue);
        }
    }
    return n;
}

Stats GetStats() {
    std::lock_guard<std::mutex> lk(g_mu);
    return Stats{
        g_created.load(std::memory_order_relaxed),
        g_deleted.load(std::memory_order_relaxed),
        g_highWater,
    };
}

}  // namespace ue_wrap::uobject_listeners
