#include "fast/render_diagnostics.h"

#include <atomic>
#include <cstdarg>
#include <cstdio>

namespace Fast {
namespace {

std::atomic_flag g_lock = ATOMIC_FLAG_INIT;
RenderDiagCallbacks g_callbacks{};
std::atomic<uint32_t> g_channelMask{(1u << static_cast<uint32_t>(RenderDiagChannel::Count)) - 1u};
std::atomic<uint32_t> g_traceCounts[static_cast<uint32_t>(RenderDiagChannel::Count)]{};
std::atomic<uint32_t> g_traceDropped[static_cast<uint32_t>(RenderDiagChannel::Count)]{};
std::atomic<uint64_t> g_counters[static_cast<uint32_t>(RenderDiagCounter::Count)]{};
std::atomic<bool> g_detailEnabled{false};

void Lock() {
    while (g_lock.test_and_set(std::memory_order_acquire)) {
    }
}

void Unlock() {
    g_lock.clear(std::memory_order_release);
}

RenderDiagCallbacks SnapshotCallbacks() {
    Lock();
    RenderDiagCallbacks copy = g_callbacks;
    Unlock();
    return copy;
}

bool ChannelEnabled(RenderDiagChannel channel) {
    const uint32_t index = static_cast<uint32_t>(channel);
    if (index >= static_cast<uint32_t>(RenderDiagChannel::Count)) {
        return false;
    }
    return (g_channelMask.load(std::memory_order_relaxed) & (1u << index)) != 0;
}

bool TryConsumeTraceBudget(RenderDiagChannel channel) {
    const uint32_t index = static_cast<uint32_t>(channel);
    if (index >= static_cast<uint32_t>(RenderDiagChannel::Count)) {
        return false;
    }
    uint32_t count = g_traceCounts[index].load(std::memory_order_relaxed);
    while (count < kRenderDiagTraceLimit) {
        if (g_traceCounts[index].compare_exchange_weak(count, count + 1, std::memory_order_relaxed)) {
            return true;
        }
    }
    return false;
}

} // namespace

void SetRenderDiagnostics(const RenderDiagCallbacks* callbacks) {
    Lock();
    if (callbacks != nullptr) {
        g_callbacks = *callbacks;
    } else {
        g_callbacks = RenderDiagCallbacks{};
    }
    for (auto& count : g_traceCounts) {
        count.store(0, std::memory_order_relaxed);
    }
    for (auto& dropped : g_traceDropped) {
        dropped.store(0, std::memory_order_relaxed);
    }
    for (auto& counter : g_counters) {
        counter.store(0, std::memory_order_relaxed);
    }
    g_detailEnabled.store(false, std::memory_order_relaxed);
    Unlock();
}

void RenderDiagSetDetailEnabled(bool enabled) {
    g_detailEnabled.store(enabled, std::memory_order_relaxed);
}

bool RenderDiagDetailEnabled() {
    return g_detailEnabled.load(std::memory_order_relaxed);
}

void RenderDiagAddCounter(RenderDiagCounter counter, uint64_t delta) {
    const uint32_t index = static_cast<uint32_t>(counter);
    if (index >= static_cast<uint32_t>(RenderDiagCounter::Count)) {
        return;
    }
    g_counters[index].fetch_add(delta, std::memory_order_relaxed);
}

uint64_t RenderDiagGetCounter(RenderDiagCounter counter) {
    const uint32_t index = static_cast<uint32_t>(counter);
    if (index >= static_cast<uint32_t>(RenderDiagCounter::Count)) {
        return 0;
    }
    return g_counters[index].load(std::memory_order_relaxed);
}

uint32_t RenderDiagGetTraceDropped(RenderDiagChannel channel) {
    const uint32_t index = static_cast<uint32_t>(channel);
    if (index >= static_cast<uint32_t>(RenderDiagChannel::Count)) {
        return 0;
    }
    return g_traceDropped[index].load(std::memory_order_relaxed);
}

void SetRenderDiagChannelEnabled(RenderDiagChannel channel, bool enabled) {
    const uint32_t index = static_cast<uint32_t>(channel);
    if (index >= static_cast<uint32_t>(RenderDiagChannel::Count)) {
        return;
    }
    uint32_t mask = g_channelMask.load(std::memory_order_relaxed);
    uint32_t next;
    do {
        next = enabled ? (mask | (1u << index)) : (mask & ~(1u << index));
    } while (!g_channelMask.compare_exchange_weak(mask, next, std::memory_order_relaxed));
}

bool IsRenderDiagChannelEnabled(RenderDiagChannel channel) {
    return ChannelEnabled(channel);
}

void RenderDiagTraceMessage(RenderDiagChannel channel, const char* fmt, ...) {
    if (!ChannelEnabled(channel)) {
        return;
    }
    const RenderDiagCallbacks callbacks = SnapshotCallbacks();
    if (callbacks.trace == nullptr) {
        return;
    }
    if (!TryConsumeTraceBudget(channel)) {
        const uint32_t index = static_cast<uint32_t>(channel);
        if (index < static_cast<uint32_t>(RenderDiagChannel::Count)) {
            g_traceDropped[index].fetch_add(1, std::memory_order_relaxed);
        }
        return;
    }
    char message[512];
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(message, sizeof(message), fmt, args);
    va_end(args);
    message[sizeof(message) - 1] = '\0';
    callbacks.trace(channel, message, callbacks.user);
}

void RenderDiagStageEvent(RenderDiagStage stage, RenderDiagPhase phase, int64_t v0, int64_t v1) {
    const RenderDiagCallbacks callbacks = SnapshotCallbacks();
    if (callbacks.stage == nullptr) {
        return;
    }
    callbacks.stage(stage, phase, v0, v1, callbacks.user);
}

} // namespace Fast
