#pragma once

#include <cstdint>

// Optional, generic renderer diagnostics hooks.
//
// Compile-time disabled by default (LUS_ENABLE_RENDER_DIAGNOSTICS=OFF): all
// instrumentation macros expand to no-ops and no diagnostic symbols or format
// strings are emitted into the SDK. When enabled, a consumer may register a
// callback table to receive:
//
//   * bounded trace messages from the Fast3D interpreter, deko3d backend and
//     Fast3D window backend; and
//   * stage enter/return/point notifications with two scalar payload values.
//
// Registration is thread-safe. A consumer that registers no callbacks pays
// only a null-check per hook and receives no output. Trace messages are
// bounded per channel (kRenderDiagTraceLimit) and channels can be toggled at
// runtime by the consumer (for example, to trace one job only).

namespace Fast {

enum class RenderDiagChannel : uint32_t {
    Shader = 0,
    Interp = 1,
    Backend = 2,
    Count = 3,
};

constexpr uint32_t kRenderDiagTraceLimit = 4096;

enum class RenderDiagPhase : uint32_t {
    Point = 0,
    Enter = 1,
    Return = 2,
};

// Generic stage identifiers for renderer/subsystem step boundaries. The
// numeric values are stable codes shared with diagnostic snapshot consumers;
// the SDK assigns no game or snapshot meaning to them.
enum class RenderDiagStage : uint32_t {
    None = 0,
    InterpStartFrame = 80,
    InterpRun = 81,
    InterpEndFrame = 82,
    DekoStartFrame = 90,
    DekoFenceWait = 91,
    DekoAcquire = 92,
    DekoEndFrame = 93,
    DekoSubmit = 94,
    DekoPresent = 95,
    DekoSignal = 96,
    DekoFlush = 97,
    DekoFlushWait = 98,
    DekoDraw = 99,
    DekoCheckQueue = 100,
    DekoReadbackWait = 101,
    DekoTexWriteWait = 102,
    DekoScreenshotWait = 103,
    ShaderWait = 110,
    ShaderIdleWait = 111,
    ShaderCompile = 112,
    ShaderPublish = 113,
    ShaderProgramCreate = 114,
    ShaderGet = 115,
    ShaderBuild = 116,
    SdlHandleEvents = 120,
    SdlSwapBegin = 121,
    SdlPacing = 122,
    SdlPacingSleep = 123,
};

struct RenderDiagCallbacks {
    void (*stage)(RenderDiagStage stage, RenderDiagPhase phase, int64_t v0, int64_t v1, void* user);
    void (*trace)(RenderDiagChannel channel, const char* message, void* user);
    void* user;
};

// Replaces (or clears, with nullptr) the active callback table and resets the
// per-channel trace counters. Thread-safe; callbacks are snapshotted under a
// lock and invoked outside it, so a callback already in flight may still
// receive the previous user pointer after this function returns. Keep user
// data alive until emitters quiesce (or use stateless callbacks).
void SetRenderDiagnostics(const RenderDiagCallbacks* callbacks);

// Enables or disables trace delivery for one channel. Stage notifications are
// independent of the trace channel mask.
void SetRenderDiagChannelEnabled(RenderDiagChannel channel, bool enabled);
bool IsRenderDiagChannelEnabled(RenderDiagChannel channel);

#if defined(LUS_ENABLE_RENDER_DIAGNOSTICS) && LUS_ENABLE_RENDER_DIAGNOSTICS
void RenderDiagTraceMessage(RenderDiagChannel channel, const char* fmt, ...);
void RenderDiagStageEvent(RenderDiagStage stage, RenderDiagPhase phase, int64_t v0, int64_t v1);

#define LUS_RENDER_DIAG_TRACE(channel, ...) ::Fast::RenderDiagTraceMessage((channel), __VA_ARGS__)
#define LUS_RENDER_DIAG_STAGE(stage, phase, v0, v1) \
    ::Fast::RenderDiagStageEvent((stage), (phase), (int64_t)(v0), (int64_t)(v1))
#define LUS_RENDER_DIAG_SHADER_TRACE(...) \
    LUS_RENDER_DIAG_TRACE(::Fast::RenderDiagChannel::Shader, __VA_ARGS__)
#define LUS_RENDER_DIAG_INTERP_TRACE(...) \
    LUS_RENDER_DIAG_TRACE(::Fast::RenderDiagChannel::Interp, __VA_ARGS__)
#define LUS_RENDER_DIAG_BACKEND_TRACE(...) \
    LUS_RENDER_DIAG_TRACE(::Fast::RenderDiagChannel::Backend, __VA_ARGS__)
#else
// Keep the same public integration API available in the default OFF build as
// inert inline no-ops: callers compile and link without emitting any SDK
// diagnostic symbols or format strings.
inline void SetRenderDiagnostics(const RenderDiagCallbacks*) {}
inline void SetRenderDiagChannelEnabled(RenderDiagChannel, bool) {}
inline bool IsRenderDiagChannelEnabled(RenderDiagChannel) {
    return false;
}
#define LUS_RENDER_DIAG_TRACE(channel, ...) ((void)0)
#define LUS_RENDER_DIAG_STAGE(stage, phase, v0, v1) ((void)0)
#define LUS_RENDER_DIAG_SHADER_TRACE(...) ((void)0)
#define LUS_RENDER_DIAG_INTERP_TRACE(...) ((void)0)
#define LUS_RENDER_DIAG_BACKEND_TRACE(...) ((void)0)
#endif

} // namespace Fast
