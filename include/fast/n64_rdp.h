#pragma once

#include <stdint.h>

#include "lus_gbi.h"

namespace Fast {

// Derived N64 RDP renderer state shared by the Fast3D interpreter and the host
// regression harness. Alpha computation (shader vec4 inputs and alpha math) is
// deliberately independent from GPU blending: G_AC_THRESHOLD needs the
// combiner alpha even when the render mode has no alpha blend, while opaque
// G_RM_*_TEX_EDGE modes must not enable SrcAlpha/InvSrcAlpha blending.
struct N64RdpRenderState {
    bool alpha_compute;
    bool blend_enable;
    bool fog;
    bool blend_color_fog;
    bool texture_edge;
    bool noise;
    bool two_cycle;
    bool alpha_threshold;
    bool invisible;
    bool grayscale;
    bool prim_depth;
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
    const uint32_t alpha_compare = other_mode_l & (3u << G_MDSFT_ALPHACOMPARE);
    state.noise = alpha_compare == G_AC_DITHER;
    state.two_cycle = (other_mode_h & (3u << G_MDSFT_CYCLETYPE)) == G_CYC_2CYCLE;
    state.alpha_threshold = alpha_compare == G_AC_THRESHOLD;
    state.invisible =
        (other_mode_l & (3u << 24)) == (static_cast<uint32_t>(G_BL_0) << 24) &&
        (other_mode_l & (3u << 20)) == (static_cast<uint32_t>(G_BL_CLR_MEM) << 20);
    state.grayscale = grayscale;
    state.prim_depth = (other_mode_l & G_ZS_PRIM) != 0;

    if (cvg_x_alpha) {
        if (state.blend_enable) {
            // Keep the historical XLU + CVG_X_ALPHA edge cutout, now driven by
            // the real blend_color.a threshold instead of a fake 8/256 value.
            state.alpha_threshold = true;
            state.texture_edge = false;
        } else {
            // TEX_EDGE coverage cutout is independent of G_AC_THRESHOLD (its
            // threshold may be 0, where alpha >= 0 passes compare but the AA
            // coverage gate still rejects zero/low alpha). The shader evaluates
            // the dynamic threshold first, then this legacy 0.19 approximation.
            state.texture_edge = true;
        }
    }

    state.alpha_compute =
        state.blend_enable || state.alpha_threshold || state.texture_edge || state.noise || state.invisible;
    return state;
}

} // namespace Fast
