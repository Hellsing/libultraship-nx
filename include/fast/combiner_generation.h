#pragma once

#include <compare>
#include <cstddef>
#include <cstdint>

#include "fast/lus_gbi.h"

enum {
    SHADER_0,
    SHADER_INPUT_1,
    SHADER_INPUT_2,
    SHADER_INPUT_3,
    SHADER_INPUT_4,
    SHADER_INPUT_5,
    SHADER_INPUT_6,
    SHADER_INPUT_7,
    SHADER_TEXEL0,
    SHADER_TEXEL0A,
    SHADER_TEXEL1,
    SHADER_TEXEL1A,
    SHADER_1,
    SHADER_COMBINED,
    SHADER_NOISE,
    SHADER_COMBINED_ALPHA
};

enum class ShaderOpts {
    ALPHA,
    FOG,
    TEXTURE_EDGE,
    NOISE,
    _2CYC,
    ALPHA_THRESHOLD,
    INVISIBLE,
    GRAYSCALE,
    TEXEL0_CLAMP_S,
    TEXEL0_CLAMP_T,
    TEXEL1_CLAMP_S,
    TEXEL1_CLAMP_T,
    TEXEL0_MASK,
    TEXEL1_MASK,
    TEXEL0_BLEND,
    TEXEL1_BLEND,
    PRIM_DEPTH,
    BLEND_ENABLE, // GPU SrcAlpha/InvSrcAlpha blending, independent of alpha compute
    MAX
};

#define SHADER_OPT(opt) ((uint64_t)1 << static_cast<int>(ShaderOpts::opt))

struct ColorCombinerKey {
    uint64_t combine_mode;
    uint64_t options;
    uint64_t shader_id;

    auto operator<=>(const ColorCombinerKey&) const = default;
};

struct CCFeatures {
    int c[2][2][4];
    bool opt_alpha;
    bool opt_blend;
    bool opt_fog;
    bool opt_texture_edge;
    bool opt_noise;
    bool opt_2cyc;
    bool opt_alpha_threshold;
    bool opt_invisible;
    bool opt_grayscale;
    bool opt_prim_depth;
    bool usedTextures[2];
    bool used_masks[2];
    bool used_blend[2];
    bool clamp[2][2];
    int numInputs;
    bool do_single[2][2];
    bool do_multiply[2][2];
    bool do_mix[2][2];
    bool color_alpha_same[2];
    int16_t shader_id;
};

void gfx_cc_get_features(uint64_t shader_id0, uint64_t shader_id1, struct CCFeatures* cc_features);

namespace Fast {

constexpr size_t SHADER_ID_SHIFT = 18;
constexpr int16_t ShaderIdUnmask(uint64_t id) {
    return static_cast<int16_t>((id >> SHADER_ID_SHIFT) & 0xFFFFu);
}

// Pure result of Fast3D color-combiner matrix generation, built from one
// ColorCombinerKey. Shared by the real Interpreter and host regression tests.
struct ColorCombinerGeneration {
    uint64_t shader_id0;
    uint64_t shader_id1;
    bool used_textures[2];
    uint8_t shader_input_mapping[2][7];
};

ColorCombinerGeneration GenerateColorCombiner(const ColorCombinerKey& key);

} // namespace Fast
