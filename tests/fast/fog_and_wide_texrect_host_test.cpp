// Host regression for the Fast3D fog-factor and wide-texture-rectangle helpers.
// Built under strict ASan+UBSan by tests/run_fast_helpers_host_test.py.
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <limits>

#include "fast/n64_fog.h"
#include "fast/n64_rdp.h"
#include "fast/n64_texrect.h"

namespace {

int g_failures = 0;

void Check(bool condition, const char* message) {
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", message);
        ++g_failures;
    }
}

void CheckNear(float actual, float expected, const char* message) {
    if (std::fabs(actual - expected) > 1e-4f) {
        std::fprintf(stderr, "FAIL: %s (actual=%f expected=%f)\n", message,
                     static_cast<double>(actual), static_cast<double>(expected));
        ++g_failures;
    }
}

void TestFogFitsNormalRange() {
    // gSPFogPosition(0, 1000): fm=128, fo=128.
    CheckNear(Fast::n64_fog_factor(-1.0f, 1.0f, 128, 128), 0.0f,
              "near plane maps to fog 0");
    CheckNear(Fast::n64_fog_factor(0.0f, 1.0f, 128, 128), 128.0f,
              "midpoint maps to fog 128");
    CheckNear(Fast::n64_fog_factor(1.0f, 1.0f, 128, 128), 255.0f,
              "far plane clamps to fog 255");
    CheckNear(Fast::n64_fog_factor(0.0f, 2.0f, 128, 128), 128.0f,
              "positive w uses clip z divided by w");
}

void TestFogBehindEyeDoesNotInvertSign() {
    // gSPFogPosition(586, 587) packs fm=-3072, fo=-22016 in the GBI u16
    // fields. Valid vertices clamp to 0; behind-eye/zero-w vertices must use
    // the near-plane factor instead of multiplying by the old positive
    // INT16_MAX winv fallback, which saturated to blue fog.
    CheckNear(Fast::n64_fog_factor(-1.0f, 1.0f, -3072, -22016), 0.0f,
              "586/587 near plane stays unfogged");
    CheckNear(Fast::n64_fog_factor(1.0f, 1.0f, -3072, -22016), 0.0f,
              "586/587 far plane stays unfogged");
    CheckNear(Fast::n64_fog_factor(-0.25f, -0.5f, -3072, -22016), 0.0f,
              "negative w uses near-plane fog factor");
    CheckNear(Fast::n64_fog_factor(-0.25f, 0.0f, -3072, -22016), 0.0f,
              "zero w uses near-plane fog factor");
    CheckNear(Fast::n64_fog_factor(-0.25f, -0.0f, -3072, -22016), 0.0f,
              "negative zero w uses near-plane fog factor");
    CheckNear(Fast::n64_fog_factor(-0.25f, 1.0e-9f, -3072, -22016), 0.0f,
              "sub-epsilon w uses near-plane fog factor");
}

void TestFogNearPlaneFallbackSaturatesOnlyWhenConfigured() {
    // gSPFogPosition(0, 1000) near-plane factor is 0.
    CheckNear(Fast::n64_fog_factor(0.0f, -1.0f, 128, 128), 0.0f,
              "standard fog behind-eye near plane is clear");
    // A constant-fog setup (fm=0, fo=255) stays saturated for behind-eye
    // vertices too; the fix must not disable legitimate full fog.
    CheckNear(Fast::n64_fog_factor(0.0f, -1.0f, 0, 255), 255.0f,
              "constant full fog remains 255 behind the eye");
    CheckNear(Fast::n64_fog_factor(0.0f, 1.0f, 0, 100), 100.0f,
              "constant partial fog remains 100 for positive w");
}

void TestFogClampsOutsideNdcAndKeepsFinite() {
    // A vertex outside the near plane with tiny positive w must clamp to the
    // near-plane fog, not overflow into saturated fog.
    CheckNear(Fast::n64_fog_factor(-1000.0f, 0.001f, 128, 128), 0.0f,
              "outside near frustum clamps to near fog");
    CheckNear(Fast::n64_fog_factor(1000.0f, 0.001f, 128, 128), 255.0f,
              "outside far frustum clamps to far fog");
    const float nan = std::numeric_limits<float>::quiet_NaN();
    const float inf = std::numeric_limits<float>::infinity();
    CheckNear(Fast::n64_fog_factor(nan, 1.0f, 128, 128), 0.0f,
              "NaN z uses near-plane fog");
    CheckNear(Fast::n64_fog_factor(0.0f, nan, 128, 128), 0.0f,
              "NaN w uses near-plane fog");
    CheckNear(Fast::n64_fog_factor(0.0f, inf, 128, 128), 128.0f,
              "infinite w selects zero NDC z safely");
}

void TestWideTexRectTileComesFromSecondCommand() {
    // Exact word layout emitted by gSPWideTextureRectangle:
    //   cmd0: G_TEXRECT_WIDE | xh(24), yh(24)
    //   cmd1: tile(24..26) | xl(24), yl(24)
    //   cmd2: s(16..31) | t(0..15), dsdx(16..31) | dtdy(0..15)
    for (uint32_t tile = 0; tile < 8; ++tile) {
        const int32_t xh = 0x12345;
        const int32_t yh = -0x2345;
        const int32_t xl = -0x3456;
        const int32_t yl = 0x4567;
        const uint32_t w0_0 = (0x37u << 24) | (static_cast<uint32_t>(xh) & 0xFFFFFFu);
        const uint32_t w1_0 = static_cast<uint32_t>(yh) & 0xFFFFFFu;
        const uint32_t w0_1 = (tile << 24) | (static_cast<uint32_t>(xl) & 0xFFFFFFu);
        const uint32_t w1_1 = static_cast<uint32_t>(yl) & 0xFFFFFFu;
        const uint32_t w0_2 = (0x1234u << 16) | 0xABCDu;
        const uint32_t w1_2 = (0xFEDCu << 16) | 0x0123u;

        const Fast::N64WideTexRectFields f = Fast::n64_decode_wide_texrect(
            w0_0, w1_0, w0_1, w1_1, w0_2, w1_2);
        Check(f.tile == tile, "wide texrect tile reads cmd1 w0 bits 24..26");
        Check(f.lrx == xh, "wide texrect lrx signed 24-bit");
        Check(f.lry == yh, "wide texrect lry signed 24-bit");
        Check(f.ulx == xl, "wide texrect ulx signed 24-bit");
        Check(f.uly == yl, "wide texrect uly signed 24-bit");
        Check(f.uls == 0x1234u, "wide texrect s");
        Check(f.ult == 0xABCDu, "wide texrect t");
        Check(f.dsdx == 0xFEDCu, "wide texrect dsdx");
        Check(f.dtdy == 0x0123u, "wide texrect dtdy");
    }
}

void TestWideTexRectDoesNotReadTileFromFirstCommandY() {
    // A first-command w1 value with bits 24..26 set must not alter the tile;
    // those are sign-extension bits for a negative lry, not the tile index.
    const uint32_t w0_0 = (0x37u << 24) | 0x00FFFFu; // xh=65535
    const uint32_t w1_0 = 0x00000005u;                // lry=5, no high tile bits
    const uint32_t w0_1 = (5u << 24) | 0x000010u;     // tile=5, xl=16
    const uint32_t w1_1 = 0x000020u;                  // yl=32
    const Fast::N64WideTexRectFields a =
        Fast::n64_decode_wide_texrect(w0_0, w1_0, w0_1, w1_1, 0, 0);
    Check(a.tile == 5u, "tile comes from cmd1 w0");
    const uint32_t w1_0_high = 0xFF000000u | 0x000005u;
    const Fast::N64WideTexRectFields c =
        Fast::n64_decode_wide_texrect(w0_0, w1_0_high, w0_1, w1_1, 0, 0);
    Check(c.lry == 5, "bits above the 24-bit yh field are ignored");
    const uint32_t w1_0_neg = 0xFF000000u | 0x800005u; // low 24-bit lry = 0x800005
    const Fast::N64WideTexRectFields b =
        Fast::n64_decode_wide_texrect(w0_0, w1_0_neg, w0_1, w1_1, 0, 0);
    Check(b.tile == 5u, "negative lry high bits do not leak into tile");
    Check(b.lry == -8388603, "negative lry sign extends");
}

void TestBoundedScissorAspectCompression() {
    // 16:9 output at 1280x720 => AdjX=0.75. A native 8..312 scissor centered
    // on the 320-wide canvas maps to 46..274 native then x4 => 184..1096 GPU.
    CheckNear(Fast::n64_scissor_compress_x(8.0f, 160.0f, 0.75f), 46.0f,
              "scissor left compresses about native centre");
    CheckNear(Fast::n64_scissor_compress_x(312.0f, 160.0f, 0.75f), 274.0f,
              "scissor right compresses about native centre");
    CheckNear(Fast::n64_scissor_compress_width(304.0f, 0.75f), 228.0f,
              "scissor width compresses by AdjX");
    CheckNear(Fast::n64_scissor_compress_x(8.0f, 160.0f, 1.0f), 8.0f,
              "4:3 scissor is unchanged");
    CheckNear(Fast::n64_scissor_compress_width(304.0f, 1.0f), 304.0f,
              "4:3 scissor width is unchanged");
}

void TestWideTexRectExtremeSignedCoordinates() {
    const uint32_t w0_0 = (0x37u << 24) | 0x800000u;
    const uint32_t w1_0 = 0xFFFFFFu;
    const uint32_t w0_1 = (7u << 24) | 0xFFFFFFu;
    const uint32_t w1_1 = 0x000000u;
    const Fast::N64WideTexRectFields f =
        Fast::n64_decode_wide_texrect(w0_0, w1_0, w0_1, w1_1, 0, 0);
    Check(f.lrx == -8388608, "min 24-bit xh sign extends");
    Check(f.lry == -1, "24-bit yh -1 sign extends");
    Check(f.ulx == -1, "24-bit xl -1 sign extends");
    Check(f.uly == 0, "24-bit yl 0");
    Check(f.tile == 7u, "tile 7 decoded with negative xl");
}

} // namespace

int main() {
    TestFogFitsNormalRange();
    TestFogBehindEyeDoesNotInvertSign();
    TestFogNearPlaneFallbackSaturatesOnlyWhenConfigured();
    TestFogClampsOutsideNdcAndKeepsFinite();
    TestWideTexRectTileComesFromSecondCommand();
    TestWideTexRectDoesNotReadTileFromFirstCommandY();
    TestBoundedScissorAspectCompression();
    TestWideTexRectExtremeSignedCoordinates();
    if (g_failures != 0) {
        std::fprintf(stderr, "fog_and_wide_texrect_host_test: %d failures\n", g_failures);
        return 1;
    }
    std::printf("fog_and_wide_texrect_host_test: PASS\n");
    return 0;
}
