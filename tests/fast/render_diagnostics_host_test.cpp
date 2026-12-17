// Host tests for the SDK's optional generic renderer diagnostics.
//
// Built twice by tests/run_render_diagnostics_test.py:
//   * with LUS_ENABLE_RENDER_DIAGNOSTICS=1 (hooks active); and
//   * without it (all hooks compile to no-ops and no diagnostic symbols or
//     format strings are required or emitted).

#include "fast/render_diagnostics.h"

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#if defined(LUS_ENABLE_RENDER_DIAGNOSTICS) && LUS_ENABLE_RENDER_DIAGNOSTICS

namespace {

int g_checks = 0;
int g_failures = 0;

void Check(bool condition, const char* what) {
    ++g_checks;
    if (!condition) {
        ++g_failures;
        std::fprintf(stderr, "FAIL: %s\n", what);
    }
}

struct Event {
    bool is_stage;
    Fast::RenderDiagChannel channel;
    Fast::RenderDiagStage stage;
    Fast::RenderDiagPhase phase;
    int64_t v0;
    int64_t v1;
    std::string message;
    void* user;
};

std::mutex g_events_mutex;
std::vector<Event> g_events;

void OnStage(Fast::RenderDiagStage stage, Fast::RenderDiagPhase phase, int64_t v0, int64_t v1, void* user) {
    std::lock_guard<std::mutex> lock(g_events_mutex);
    g_events.push_back(Event{true, Fast::RenderDiagChannel::Shader, stage, phase, v0, v1, {}, user});
}

void OnTrace(Fast::RenderDiagChannel channel, const char* message, void* user) {
    std::lock_guard<std::mutex> lock(g_events_mutex);
    g_events.push_back(Event{false, channel, Fast::RenderDiagStage::None, Fast::RenderDiagPhase::Point, 0, 0,
                             message != nullptr ? message : "", user});
}

void ClearEvents() {
    std::lock_guard<std::mutex> lock(g_events_mutex);
    g_events.clear();
}

std::vector<Event> Events() {
    std::lock_guard<std::mutex> lock(g_events_mutex);
    return g_events;
}

void RegisterCapture(void* user = reinterpret_cast<void*>(static_cast<uintptr_t>(0x1234))) {
    Fast::RenderDiagCallbacks callbacks{};
    callbacks.stage = OnStage;
    callbacks.trace = OnTrace;
    callbacks.user = user;
    Fast::SetRenderDiagnostics(&callbacks);
    ClearEvents();
}

void TestNoCallbacks() {
    Fast::SetRenderDiagnostics(nullptr);
    LUS_RENDER_DIAG_STAGE(Fast::RenderDiagStage::InterpRun, Fast::RenderDiagPhase::Enter, 1, 2);
    LUS_RENDER_DIAG_SHADER_TRACE("shader_no_callback");
    LUS_RENDER_DIAG_INTERP_TRACE("interp_no_callback");
    LUS_RENDER_DIAG_BACKEND_TRACE("backend_no_callback");
    Check(Events().empty(), "no callbacks registered: events are dropped");
}

void TestStageAndTraceDelivery() {
    RegisterCapture();
    LUS_RENDER_DIAG_STAGE(Fast::RenderDiagStage::InterpRun, Fast::RenderDiagPhase::Return, -5, 0x123456789LL);
    LUS_RENDER_DIAG_SHADER_TRACE("shader_test n=%d name=%s", 42, "hello");
    const auto events = Events();
    Check(events.size() == 2, "stage and trace events delivered");
    if (events.size() >= 2) {
        Check(events[0].is_stage && events[0].stage == Fast::RenderDiagStage::InterpRun &&
                  events[0].phase == Fast::RenderDiagPhase::Return && events[0].v0 == -5 &&
                  events[0].v1 == 0x123456789LL &&
                  events[0].user == reinterpret_cast<void*>(static_cast<uintptr_t>(0x1234)),
              "stage event preserves stage, phase, payload and user pointer");
        Check(!events[1].is_stage && events[1].channel == Fast::RenderDiagChannel::Shader &&
                  events[1].message == "shader_test n=42 name=hello",
              "trace event preserves channel and formatted message");
    }
    Check(Fast::IsRenderDiagChannelEnabled(Fast::RenderDiagChannel::Shader) &&
              Fast::IsRenderDiagChannelEnabled(Fast::RenderDiagChannel::Interp) &&
              Fast::IsRenderDiagChannelEnabled(Fast::RenderDiagChannel::Backend),
          "all channels enabled by default after registration");
}

void TestChannelToggleAndStageIndependence() {
    RegisterCapture();
    Fast::SetRenderDiagChannelEnabled(Fast::RenderDiagChannel::Interp, false);
    Check(!Fast::IsRenderDiagChannelEnabled(Fast::RenderDiagChannel::Interp),
          "channel disable is observable");
    LUS_RENDER_DIAG_INTERP_TRACE("interp_disabled");
    LUS_RENDER_DIAG_BACKEND_TRACE("backend_enabled");
    LUS_RENDER_DIAG_STAGE(Fast::RenderDiagStage::DekoDraw, Fast::RenderDiagPhase::Enter, 3, 4);
    auto events = Events();
    Check(events.size() == 2, "disabled trace channel dropped while others and stages pass");
    if (events.size() == 2) {
        Check(!events[0].is_stage && events[0].channel == Fast::RenderDiagChannel::Backend &&
                  events[0].message == "backend_enabled",
              "enabled backend trace delivered");
        Check(events[1].is_stage && events[1].stage == Fast::RenderDiagStage::DekoDraw,
              "stage event independent of trace channel mask");
    }
    Fast::SetRenderDiagChannelEnabled(Fast::RenderDiagChannel::Interp, true);
    ClearEvents();
    LUS_RENDER_DIAG_INTERP_TRACE("interp_enabled");
    events = Events();
    Check(events.size() == 1 && events[0].message == "interp_enabled",
          "re-enabled trace channel delivered again");
}

void TestLongMessageTruncation() {
    RegisterCapture();
    char big[900];
    std::memset(big, 'x', sizeof(big) - 1);
    big[sizeof(big) - 1] = '\0';
    LUS_RENDER_DIAG_SHADER_TRACE("%s", big);
    const auto events = Events();
    Check(events.size() == 1 && events[0].message.size() == 511,
          "overlong trace message is bounded to 511 bytes");
}

void TestTraceBoundAndReset() {
    RegisterCapture();
    for (int i = 0; i < 5000; ++i) {
        LUS_RENDER_DIAG_SHADER_TRACE("bounded %d", i);
    }
    auto events = Events();
    Check(events.size() == Fast::kRenderDiagTraceLimit,
          "trace limit caps a single channel at exactly 4096 events");
    Check(Fast::RenderDiagGetTraceDropped(Fast::RenderDiagChannel::Shader) == 5000 - Fast::kRenderDiagTraceLimit,
          "exhausted shader trace budget reports exact dropped count");
    Check(Fast::RenderDiagGetTraceDropped(Fast::RenderDiagChannel::Interp) == 0 &&
              Fast::RenderDiagGetTraceDropped(Fast::RenderDiagChannel::Backend) == 0,
          "dropped accounting is per channel");
    ClearEvents();
    LUS_RENDER_DIAG_INTERP_TRACE("other_channel");
    events = Events();
    Check(events.size() == 1 && events[0].channel == Fast::RenderDiagChannel::Interp,
          "trace budget is per channel");
    Fast::SetRenderDiagChannelEnabled(Fast::RenderDiagChannel::Backend, false);
    LUS_RENDER_DIAG_BACKEND_TRACE("disabled_channel");
    Check(Fast::RenderDiagGetTraceDropped(Fast::RenderDiagChannel::Backend) == 0,
          "intentionally disabled trace channel is not counted as dropped");
    Fast::SetRenderDiagChannelEnabled(Fast::RenderDiagChannel::Backend, true);
    RegisterCapture();
    Check(Fast::RenderDiagGetTraceDropped(Fast::RenderDiagChannel::Shader) == 0,
          "callback registration resets trace dropped counters");
    LUS_RENDER_DIAG_SHADER_TRACE("after_reset");
    events = Events();
    Check(events.size() == 1 && events[0].message == "after_reset",
          "callback registration resets trace budgets");
}

void TestLateStagesCountersAndDetail() {
    RegisterCapture();
    Check(!Fast::RenderDiagDetailEnabled(),
          "detail stage flag starts disabled after registration");
    ClearEvents();
    LUS_RENDER_DIAG_STAGE(Fast::RenderDiagStage::DekoWaitIdle, Fast::RenderDiagPhase::Enter, 7, 8);
    LUS_RENDER_DIAG_STAGE(Fast::RenderDiagStage::InterpTextureImport, Fast::RenderDiagPhase::Return, 9, 10);
    LUS_RENDER_DIAG_STAGE(Fast::RenderDiagStage::DekoTextureUpload, Fast::RenderDiagPhase::Point, 11, 12);
    LUS_RENDER_DIAG_STAGE(Fast::RenderDiagStage::DekoDeferred, Fast::RenderDiagPhase::Enter, 13, 14);
    LUS_RENDER_DIAG_STAGE(Fast::RenderDiagStage::DekoSwapchain, Fast::RenderDiagPhase::Return, 15, 16);
    LUS_RENDER_DIAG_STAGE(Fast::RenderDiagStage::InterpCommand, Fast::RenderDiagPhase::Point, 17, 18);
    auto events = Events();
    Check(events.size() == 6, "new late-stage hooks deliver events");
    if (events.size() == 6) {
        Check(events[0].stage == Fast::RenderDiagStage::DekoWaitIdle &&
                  events[0].phase == Fast::RenderDiagPhase::Enter &&
                  events[0].v0 == 7 && events[0].v1 == 8,
              "DekoWaitIdle payload delivered");
        Check(events[1].stage == Fast::RenderDiagStage::InterpTextureImport &&
                  events[1].phase == Fast::RenderDiagPhase::Return &&
                  events[1].v0 == 9 && events[1].v1 == 10,
              "InterpTextureImport payload delivered");
        Check(events[2].stage == Fast::RenderDiagStage::DekoTextureUpload &&
                  events[2].phase == Fast::RenderDiagPhase::Point &&
                  events[2].v0 == 11 && events[2].v1 == 12,
              "DekoTextureUpload payload delivered");
        Check(events[3].stage == Fast::RenderDiagStage::DekoDeferred &&
                  events[3].phase == Fast::RenderDiagPhase::Enter &&
                  events[3].v0 == 13 && events[3].v1 == 14,
              "DekoDeferred payload delivered");
        Check(events[4].stage == Fast::RenderDiagStage::DekoSwapchain &&
                  events[4].phase == Fast::RenderDiagPhase::Return &&
                  events[4].v0 == 15 && events[4].v1 == 16,
              "DekoSwapchain payload delivered");
        Check(events[5].stage == Fast::RenderDiagStage::InterpCommand &&
                  events[5].phase == Fast::RenderDiagPhase::Point &&
                  events[5].v0 == 17 && events[5].v1 == 18,
              "InterpCommand payload delivered");
    }
    Fast::RenderDiagSetDetailEnabled(true);
    Check(Fast::RenderDiagDetailEnabled(),
          "detail stage flag toggles on for late activation");
    Fast::RenderDiagSetDetailEnabled(false);
    Check(!Fast::RenderDiagDetailEnabled(),
          "detail stage flag toggles off after late window");

    RegisterCapture();
    Check(Fast::RenderDiagGetCounter(Fast::RenderDiagCounter::InterpCommands) == 0,
          "counters reset on registration");
    Fast::RenderDiagAddCounter(Fast::RenderDiagCounter::InterpCommands, 3);
    Fast::RenderDiagAddCounter(Fast::RenderDiagCounter::InterpCommands, 4);
    Fast::RenderDiagAddCounter(Fast::RenderDiagCounter::DekoDraws, 2);
    Check(Fast::RenderDiagGetCounter(Fast::RenderDiagCounter::InterpCommands) == 7,
          "counter add accumulates");
    Check(Fast::RenderDiagGetCounter(Fast::RenderDiagCounter::DekoDraws) == 2,
          "counters are independent");
    Fast::RenderDiagAddCounter(Fast::RenderDiagCounter::Count, 5);
    Check(Fast::RenderDiagGetCounter(Fast::RenderDiagCounter::Count) == 0 &&
              Fast::RenderDiagGetCounter(static_cast<Fast::RenderDiagCounter>(99)) == 0,
          "out-of-range counter ignored");
    Fast::RenderDiagSetDetailEnabled(false);
}

void TestCounterConcurrency() {
    RegisterCapture();
    std::vector<std::thread> threads;
    for (int t = 0; t < 4; ++t) {
        threads.emplace_back([] {
            for (int i = 0; i < 2500; ++i) {
                LUS_RENDER_DIAG_ADD_COUNTER(Fast::RenderDiagCounter::InterpTrisSubmitted, 1);
            }
        });
    }
    for (auto& thread : threads) {
        thread.join();
    }
    Check(Fast::RenderDiagGetCounter(Fast::RenderDiagCounter::InterpTrisSubmitted) == 10000,
          "concurrent counter adds are exact");
}

struct AtomicCounters {
    std::atomic<uint64_t> stages{0};
    std::atomic<uint64_t> traces{0};
};

void AtomicStage(Fast::RenderDiagStage, Fast::RenderDiagPhase, int64_t, int64_t, void* user) {
    static_cast<AtomicCounters*>(user)->stages.fetch_add(1, std::memory_order_relaxed);
}

void AtomicTrace(Fast::RenderDiagChannel, const char*, void* user) {
    static_cast<AtomicCounters*>(user)->traces.fetch_add(1, std::memory_order_relaxed);
}

void TestConcurrentThreads() {
    AtomicCounters counters;
    Fast::RenderDiagCallbacks callbacks{};
    callbacks.stage = AtomicStage;
    callbacks.trace = AtomicTrace;
    callbacks.user = &counters;
    Fast::SetRenderDiagnostics(&callbacks);
    Fast::SetRenderDiagChannelEnabled(Fast::RenderDiagChannel::Backend, true);
    std::vector<std::thread> threads;
    for (int t = 0; t < 4; ++t) {
        threads.emplace_back([t] {
            for (int i = 0; i < 1000; ++i) {
                LUS_RENDER_DIAG_STAGE(static_cast<Fast::RenderDiagStage>(80 + (i % 4)),
                                      static_cast<Fast::RenderDiagPhase>(i % 3), t, i);
            }
            for (int i = 0; i < 2000; ++i) {
                LUS_RENDER_DIAG_BACKEND_TRACE("concurrent %d %d", t, i);
            }
        });
    }
    for (auto& thread : threads) {
        thread.join();
    }
    Check(counters.stages.load() == 4000, "concurrent stage events are all delivered");
    Check(counters.traces.load() == Fast::kRenderDiagTraceLimit,
          "concurrent trace events respect the strict 4096 bound");

    // Re-registering while another thread emits must be data-race free.
    std::atomic<bool> stop{false};
    std::thread emitter([&stop] {
        while (!stop.load(std::memory_order_relaxed)) {
            LUS_RENDER_DIAG_SHADER_TRACE("race_check");
            LUS_RENDER_DIAG_STAGE(Fast::RenderDiagStage::InterpRun, Fast::RenderDiagPhase::Enter, 0, 0);
        }
    });
    for (int i = 0; i < 200; ++i) {
        RegisterCapture();
        Fast::SetRenderDiagnostics(nullptr);
    }
    stop.store(true, std::memory_order_relaxed);
    emitter.join();
    Check(true, "concurrent callback re-registration completes without a crash");
}

} // namespace

int main() {
    TestNoCallbacks();
    TestStageAndTraceDelivery();
    TestChannelToggleAndStageIndependence();
    TestLongMessageTruncation();
    TestTraceBoundAndReset();
    TestLateStagesCountersAndDetail();
    TestCounterConcurrency();
    TestConcurrentThreads();
    Fast::SetRenderDiagnostics(nullptr);
    std::printf("RESULT: %s checks=%d failures=%d\n", g_failures == 0 ? "PASS" : "FAIL", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}

#else

#if defined(LUS_ENABLE_RENDER_DIAGNOSTICS)
#error "LUS_ENABLE_RENDER_DIAGNOSTICS must be undefined or 0 in the disabled variant"
#endif

int main() {
    // Every hook must compile out: the arguments (including format strings)
    // must not be evaluated or emitted, and no SDK diagnostic object is linked.
    LUS_RENDER_DIAG_STAGE(RenderDiagStage::InterpRun, RenderDiagPhase::Enter, 1, 2);
    const char* off = "OFF_MARKER_SHOULD_NOT_APPEAR";
    LUS_RENDER_DIAG_SHADER_TRACE("%s %d", off, 7);
    LUS_RENDER_DIAG_INTERP_TRACE("%s", off);
    LUS_RENDER_DIAG_BACKEND_TRACE("%s", off);
    (void)off;
    // The non-macro registration API must also link and stay inert when the
    // option is OFF, so consumers can compile the same integration code.
    Fast::RenderDiagCallbacks callbacks{};
    Fast::SetRenderDiagnostics(&callbacks);
    Fast::SetRenderDiagChannelEnabled(Fast::RenderDiagChannel::Shader, true);
    if (Fast::IsRenderDiagChannelEnabled(Fast::RenderDiagChannel::Shader)) {
        return 1;
    }
    Fast::RenderDiagAddCounter(Fast::RenderDiagCounter::InterpCommands, 5);
    if (Fast::RenderDiagGetCounter(Fast::RenderDiagCounter::InterpCommands) != 0) {
        return 1;
    }
    if (Fast::RenderDiagGetTraceDropped(Fast::RenderDiagChannel::Shader) != 0) {
        return 1;
    }
    Fast::RenderDiagSetDetailEnabled(true);
    if (Fast::RenderDiagDetailEnabled()) {
        return 1;
    }
    std::printf("RESULT: PASS checks=1 failures=0\n");
    return 0;
}

#endif
