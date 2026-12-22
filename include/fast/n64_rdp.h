#pragma once

#include <stdint.h>

#include "lus_gbi.h"

namespace Fast {

// Derived N64 RDP renderer state shared by the Fast3D interpreter and the host
// regression harness. Alpha computation (shader vec4 inputs and alpha math) is
// deliberately independent from GPU blending: G_AC_THRESHOLD needs the
// combiner alpha even when the render mode has no alpha blend, while opaque
// G_RM_*_TEX_EDGE modes must not enable SrcAlpha/InvSrcAlpha blending.
//
// Actual alpha comparison (G_AC_*) is separate from coverage modulation and
// GPU blending. N64AlphaCompare numeric values intentionally match the GBI
// alpha-compare encoding (G_AC_NONE=0, G_AC_THRESHOLD=1, G_AC_DITHER=3).
enum class N64AlphaCompare : uint8_t {
    None = 0,
    Threshold = 1,
    Dither = 3,
};

struct N64RdpRenderState {
    bool alpha_compute;
    bool blend_enable;
    bool fog;
    bool blend_color_fog;
    bool texture_edge; // legacy CVG_X_ALPHA cutout approximation (non-blended)
    bool noise; // G_AC_DITHER actual alpha compare dither
    bool two_cycle;
    bool alpha_threshold; // G_AC_THRESHOLD actual alpha compare threshold
    bool coverage_modulation; // CVG_X_ALPHA
    bool alpha_coverage_select; // ALPHA_CVG_SEL
    bool aa_coverage; // AA_EN coverage rejection mode
    bool invisible;
    bool grayscale;
    bool prim_depth;
    N64AlphaCompare alpha_compare;
};

// N64 prim depth is 15-bit (0 near, 0x7FFF far). Normalizing by 32768 keeps
// the far value strictly below the 1.0 depth clear, matching RT64's
// (z & 0x7FFF) / 32768.0f; dividing by 32767 mapped 0x7FFF to 1.0, which the
// strict-less depth test rejected against the 1.0 clear (missing backgrounds).
inline constexpr uint16_t N64_PRIM_DEPTH_MASK = 0x7FFFu;
inline constexpr float N64_PRIM_DEPTH_SCALE = 32768.0f;

inline float n64_prim_depth_to_clip(uint16_t prim_depth) {
    return static_cast<float>(prim_depth & N64_PRIM_DEPTH_MASK) / N64_PRIM_DEPTH_SCALE;
}

// N64 Programming Manual chapter 25 (gspFast3D), "Default RDP State":
// each new graphics task resets the following fields before the display list
// runs; the remaining RDP registers retain their previous values.
//   alpha compare NONE, depth source PIXEL, render mode NOOP/NOOP2,
//   alpha/color dither disabled, combine key NONE, texture convert FILT,
//   filter POINT, LUT NONE, LOD TILE (none), detail CLAMP, persp PERSP,
//   cycle 1CYCLE, pipeline NPRIMITIVE.
// The low four bits of other_mode_h are reserved; this SDK never reads them.
// 0x0F matches RT64's observed power-on default encoding 0x080CFF.
inline constexpr uint32_t N64_RDP_TASK_DEFAULT_OTHER_MODE_L = 0x00000000u;
inline constexpr uint32_t N64_RDP_TASK_DEFAULT_OTHER_MODE_H = 0x00080CFFu;

inline void n64_apply_task_start_defaults(uint32_t& other_mode_l, uint32_t& other_mode_h) {
    other_mode_l = N64_RDP_TASK_DEFAULT_OTHER_MODE_L;
    other_mode_h = N64_RDP_TASK_DEFAULT_OTHER_MODE_H;
}

// Optional bounded-original-framing scissor mapping. Fast3D normally scales
// RDP scissors directly by the anisotropic framebuffer ratio. When a port
// elects to keep a bounded 4:3 cinematic canvas centered in a wider output,
// the scissor must be compressed by the same horizontal aspect factor used by
// GfxDrawRectangle and GfxSpVertex so 2D, 3D and clip bounds agree.
inline float n64_scissor_compress_x(float x, float half_native_width, float aspect_x) {
    return half_native_width + (x - half_native_width) * aspect_x;
}

inline float n64_scissor_compress_width(float width, float aspect_x) {
    return width * aspect_x;
}

// N64 Programming Manual section 12.7.6:
//   screenZ = 32 * ((z / w) * vscale[2] + vtrans[2])
// with vscale/vtrans carrying two fractional bits. The normalized window depth
// (screenZ / 32768) is therefore
//   window_z = ((z / w) * vscale[2] + vtrans[2]) / 1024
// and primitive depth is compared on the same 15-bit / 32768 scale (see
// n64_prim_depth_to_clip). Fast3D previously ignored vscale[2]/vtrans[2] and
// mapped clip z/w directly to [0,1], diverging from prim-depth sprites.
// 0x1FF is the standard libultra viewport value (G_MAXZ/2); the task-start
// default-state table does not include the viewport, so these serve only as
// the constructor fallback before the task's first gSPViewport.
inline constexpr int16_t N64_RDP_VIEWPORT_Z_DEFAULT_SCALE = 0x01FF;
inline constexpr int16_t N64_RDP_VIEWPORT_Z_DEFAULT_TRANS = 0x01FF;

inline float n64_viewport_window_z(float ndc_z, int16_t vscale_z, int16_t vtrans_z) {
    return (ndc_z * static_cast<float>(vscale_z) + static_cast<float>(vtrans_z)) / 1024.0f;
}

// Converts a clip-space z/w pair into the clip-space z expected by the backend
// so that hardware rasterization writes the N64 window depth. Backends whose
// clip depth range is [0,1] use window_z*w directly; backends using [-1,1]
// (deko3d DepthMinusOneToOne, OpenGL) use (2*window_z-1)*w. The affine form
// (clip_z*vscale + clip_w*vtrans)/1024 avoids an intermediate clip_z/clip_w
// division that would overflow for tiny nonzero w.
inline float n64_viewport_clip_z(float clip_z, float clip_w, int16_t vscale_z, int16_t vtrans_z,
                                 bool z_is_from_0_to_1) {
    if (clip_w == 0.0f) {
        return 0.0f;
    }
    const float window_z_times_w =
        (clip_z * static_cast<float>(vscale_z) + clip_w * static_cast<float>(vtrans_z)) / 1024.0f;
    return z_is_from_0_to_1 ? window_z_times_w : window_z_times_w * 2.0f - clip_w;
}

// Selects the clip-space z for one submitted vertex. Screen-space rectangles
// (TEXRECT/FILLRECT/IMAGERECT, including Sprite2D-expanded sprites) bypass the
// RSP viewport and keep the legacy near-depth mapping; ordinary 3D triangles
// use the N64 viewport Z mapping captured from gSPViewport.
inline float n64_vertex_clip_z(bool is_rect, float clip_z, float clip_w, int16_t vscale_z,
                               int16_t vtrans_z, bool z_is_from_0_to_1) {
    if (is_rect) {
        return z_is_from_0_to_1 ? (clip_z + clip_w) / 2.0f : clip_z;
    }
    return n64_viewport_clip_z(clip_z, clip_w, vscale_z, vtrans_z, z_is_from_0_to_1);
}

// G_AC_THRESHOLD compares the combiner pixel alpha against the 8-bit
// blend_color.a register and passes when alpha >= threshold (parallel-rdp and
// RT64 semantics). The comparison is independent of whether color blending is
// enabled.
inline float n64_alpha_threshold_from_blend_color(uint8_t blend_color_alpha) {
    return static_cast<float>(blend_color_alpha) / 255.0f;
}

inline bool n64_alpha_compare_passes(float alpha, uint8_t blend_color_alpha) {
    return !(alpha < n64_alpha_threshold_from_blend_color(blend_color_alpha));
}

inline N64RdpRenderState n64_derive_rdp_state(uint32_t other_mode_l, uint32_t other_mode_h, bool grayscale) {
    N64RdpRenderState state = {};

    const uint8_t blend_src = static_cast<uint8_t>(other_mode_l >> 30);
    state.blend_color_fog = blend_src == G_BL_CLR_BL;
    state.fog = blend_src == G_BL_CLR_FOG || state.blend_color_fog;

    // Existing Fast3D XLU fast path (single SrcAlpha/InvSrcAlpha GPU blend):
    // only the two N64 MEM/1MA alpha-blender combinations use GPU blending.
    state.blend_enable =
        ((other_mode_l & (3u << 20)) == (static_cast<uint32_t>(G_BL_CLR_MEM) << 20) &&
         (other_mode_l & (3u << 16)) == (static_cast<uint32_t>(G_BL_1MA) << 16)) ||
        ((other_mode_l & (3u << 22)) == (static_cast<uint32_t>(G_BL_CLR_MEM) << 22) &&
         (other_mode_l & (3u << 18)) == (static_cast<uint32_t>(G_BL_1MA) << 18));

    const bool cvg_x_alpha = (other_mode_l & CVG_X_ALPHA) == CVG_X_ALPHA;
    const uint32_t alpha_compare_bits = other_mode_l & (3u << G_MDSFT_ALPHACOMPARE);
    if (alpha_compare_bits == G_AC_THRESHOLD) {
        state.alpha_compare = N64AlphaCompare::Threshold;
    } else if (alpha_compare_bits == G_AC_DITHER) {
        state.alpha_compare = N64AlphaCompare::Dither;
    } else {
        // G_AC_NONE (and the undefined encoding 2) have no alpha compare.
        state.alpha_compare = N64AlphaCompare::None;
    }
    state.noise = state.alpha_compare == N64AlphaCompare::Dither;
    state.two_cycle = (other_mode_h & (3u << G_MDSFT_CYCLETYPE)) == G_CYC_2CYCLE;
    state.alpha_threshold = state.alpha_compare == N64AlphaCompare::Threshold;
    state.coverage_modulation = cvg_x_alpha;
    state.alpha_coverage_select = (other_mode_l & ALPHA_CVG_SEL) != 0;
    state.aa_coverage = (other_mode_l & AA_EN) != 0;
    state.invisible =
        (other_mode_l & (3u << 24)) == (static_cast<uint32_t>(G_BL_0) << 24) &&
        (other_mode_l & (3u << 20)) == (static_cast<uint32_t>(G_BL_CLR_MEM) << 20);
    state.grayscale = grayscale;
    state.prim_depth = (other_mode_l & G_ZS_PRIM) != 0;

    // Coverage modulation / alpha coverage selection are distinct from alpha
    // comparison. Fast3D has no per-pixel coverage buffer: the legacy TEX_EDGE
    // 0.19 cutout approximation remains for non-blended CVG_X_ALPHA modes, but
    // CVG_X_ALPHA never forces G_AC_THRESHOLD/dither when the actual alpha
    // comparison mode is G_AC_NONE. Blended CVG_X_ALPHA keeps alpha computation
    // for GPU blending without an alpha-compare discard.
    state.texture_edge = cvg_x_alpha && !state.blend_enable;

    state.alpha_compute = state.blend_enable || state.alpha_threshold || state.texture_edge ||
                          state.noise || state.invisible;
    return state;
}

} // namespace Fast
