// Host regression for the Fast3D RDP state derivation and shader templates.
//
// Normal mode compiles include/fast/n64_rdp.h and processes the real
// deko3d/OpenGL/DirectX/Metal shader templates with the real Prism processor.
// It checks prim-depth normalization, alpha-compare threshold semantics, option
// derivation, and generated-shader structure for representative RDP states.
//
// Scope note: HostAppendFormula() below returns a constant vec4(0.0). This
// harness therefore validates state derivation and template feature selection
// /code structure, not real combiner arithmetic or first-cycle alpha
// preservation. Combiner generation is covered by separate real-path tests.
//
// --legacy-pinned negative control (-DLUS_RENDER_SEMANTICS_LEGACY_CONTROL)
// compiles against the pre-fix fixture templates and requires the original
// defects to reproduce (`vec4(texel, 1.0)` without threshold discard when
// o_alpha is off; hardcoded 8/256 and 0.19 cutoffs when alpha is on).

#include <prism/processor.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#if !defined(_WIN32)
#include <unistd.h>
#endif

#ifndef LUS_RENDER_SEMANTICS_LEGACY_CONTROL
#include "fast/n64_rdp.h"
#include "fast/combiner_generation.h"
#else
#include "fast/lus_gbi.h"
#endif

namespace {

int g_checks = 0;
int g_failures = 0;
int g_vertex_index = 0;

void Check(bool condition, const char* what) {
    ++g_checks;
    if (!condition) {
        ++g_failures;
        std::fprintf(stderr, "FAIL: %s\n", what);
    }
}

bool Approx(float a, float b, float eps = 1.0e-7f) {
    return std::fabs(a - b) <= eps;
}

bool Contains(const std::string& text, const char* needle) {
    return text.find(needle) != std::string::npos;
}

// Captures stderr from GenerateColorCombiner so the regression can assert
// that no "Unsupported ccmux" warning is emitted.
class StderrCapture {
  public:
    StderrCapture() {
#if !defined(_WIN32)
        std::fflush(stderr);
        saved_fd_ = dup(STDERR_FILENO);
        tmp_ = std::tmpfile();
        if (tmp_ != nullptr) {
            dup2(fileno(tmp_), STDERR_FILENO);
        }
#endif
    }
    ~StderrCapture() { Restore(); }
    std::string Finish() {
        Restore();
        if (tmp_ == nullptr) {
            return {};
        }
        std::string data;
        char buf[512];
        std::rewind(tmp_);
        size_t n;
        while ((n = std::fread(buf, 1, sizeof(buf), tmp_)) > 0) {
            data.append(buf, n);
        }
        std::fclose(tmp_);
        tmp_ = nullptr;
        return data;
    }

  private:
    void Restore() {
#if !defined(_WIN32)
        if (saved_fd_ >= 0) {
            std::fflush(stderr);
            dup2(saved_fd_, STDERR_FILENO);
            close(saved_fd_);
            saved_fd_ = -1;
        }
#endif
    }
    int saved_fd_ = -1;
    FILE* tmp_ = nullptr;
};

prism::ContextTypes* HostAppendFormula(prism::ContextTypes*, prism::ContextTypes*,
                                       prism::ContextTypes*, prism::ContextTypes*,
                                       prism::ContextTypes*, prism::ContextTypes*,
                                       prism::ContextTypes*, prism::ContextTypes*,
                                       prism::ContextTypes*) {
    return new prism::ContextTypes{ std::string("vec4(0.0)") };
}

prism::ContextTypes* HostUpdateFloats(prism::ContextTypes*, prism::ContextTypes*) {
    return nullptr;
}

prism::ContextTypes* HostGetVertexIndex() {
    return new prism::ContextTypes{ g_vertex_index++ };
}

struct FeatureSet {
    int c[2][2][4] = {};
    bool opt_alpha = false;
    bool opt_fog = false;
    bool opt_texture_edge = false;
    bool opt_noise = false;
    bool opt_2cyc = false;
    bool opt_alpha_threshold = false;
    bool opt_invisible = false;
    bool opt_grayscale = false;
    bool opt_prim_depth = false;
    bool opt_blend = false;
    bool usedTextures[2] = { true, false };
    bool used_masks[2] = { false, false };
    bool used_blend[2] = { false, false };
    bool clamp[2][2] = { { false, false }, { false, false } };
    int numInputs = 1;
    bool do_single[2][2] = { { true, true }, { true, true } };
    bool do_multiply[2][2] = { { false, false }, { false, false } };
    bool do_mix[2][2] = { { false, false }, { false, false } };
    bool color_alpha_same[2] = { true, true };
};

enum class Platform { Deko3d, OpenGL, DirectX, Metal };

std::string TemplatePath(const std::string& shader_root, Platform platform) {
    switch (platform) {
        case Platform::Deko3d:
            return shader_root + "/deko3d/default.shader.glsl";
        case Platform::OpenGL:
            return shader_root + "/opengl/default.shader.glsl";
        case Platform::DirectX:
            return shader_root + "/directx/default.shader.hlsl";
        case Platform::Metal:
            return shader_root + "/metal/default.shader.metal";
    }
    return {};
}

bool ProcessTemplate(const std::string& path, const FeatureSet& f_in,
                     bool vertex_shader, std::string* out,
                     bool include_root_signature = false) {
    FeatureSet f = f_in;
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        std::fprintf(stderr, "cannot open template: %s\n", path.c_str());
        return false;
    }
    std::stringstream buffer;
    buffer << in.rdbuf();
    const std::string source = buffer.str();

    g_vertex_index = 0;
    prism::Processor processor;
    prism::ContextItems ctx = {
        { "VERTEX_SHADER", vertex_shader },
        { "o_c", M_ARRAY(f.c, int, 2, 2, 4) },
        { "o_alpha", f.opt_alpha },
        { "o_fog", f.opt_fog },
        { "o_texture_edge", f.opt_texture_edge },
        { "o_noise", f.opt_noise },
        { "o_2cyc", f.opt_2cyc },
        { "o_alpha_threshold", f.opt_alpha_threshold },
        { "o_invisible", f.opt_invisible },
        { "o_grayscale", f.opt_grayscale },
        { "o_prim_depth", f.opt_prim_depth },
        { "o_textures", M_ARRAY(f.usedTextures, bool, 2) },
        { "o_masks", M_ARRAY(f.used_masks, bool, 2) },
        { "o_blend", M_ARRAY(f.used_blend, bool, 2) },
        { "o_clamp", M_ARRAY(f.clamp, bool, 2, 2) },
        { "o_inputs", f.numInputs },
        { "o_do_mix", M_ARRAY(f.do_mix, bool, 2, 2) },
        { "o_do_single", M_ARRAY(f.do_single, bool, 2, 2) },
        { "o_do_multiply", M_ARRAY(f.do_multiply, bool, 2, 2) },
        { "o_color_alpha_same", M_ARRAY(f.color_alpha_same, bool, 2) },
        { "FILTER_THREE_POINT", 0 },
        { "FILTER_LINEAR", 1 },
        { "FILTER_NONE", 2 },
        { "srgb_mode", false },
        { "SHADER_0", 0 },
        { "SHADER_INPUT_1", 1 },
        { "SHADER_INPUT_2", 2 },
        { "SHADER_INPUT_3", 3 },
        { "SHADER_INPUT_4", 4 },
        { "SHADER_INPUT_5", 5 },
        { "SHADER_INPUT_6", 6 },
        { "SHADER_INPUT_7", 7 },
        { "SHADER_TEXEL0", 8 },
        { "SHADER_TEXEL0A", 9 },
        { "SHADER_TEXEL1", 10 },
        { "SHADER_TEXEL1A", 11 },
        { "SHADER_1", 12 },
        { "SHADER_COMBINED", 13 },
        { "SHADER_NOISE", 14 },
        { "o_three_point_filtering", false },
        { "append_formula", (InvokeFunc)HostAppendFormula },
        { "update_floats", (InvokeFunc)HostUpdateFloats },
        { "dk_debug_mode", 0 },
        { "get_vertex_index", (InvokeFunc)HostGetVertexIndex },
        { "GLSL_VERSION", "#version 130" },
        { "attr", "varying" },
        { "out", "varying" },
        { "opengles", false },
        { "core_opengl", false },
        { "texture", "texture2D" },
        { "vOutColor", "gl_FragColor" },
        { "o_root_signature", include_root_signature },
    };
    try {
        processor.populate(ctx);
        processor.load(source);
        *out = processor.process();
    } catch (const std::exception& exc) {
        std::fprintf(stderr, "prism failed for %s: %s\n", path.c_str(),
                     exc.what());
        return false;
    }
    return true;
}

} // namespace

#ifdef LUS_RENDER_SEMANTICS_LEGACY_CONTROL

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: %s <shader-root>\n", argv[0]);
        return 2;
    }
    const std::string shader_root = argv[1];

    // Original Fast3D option derivation for the post-intro D_801582C0 state
    // (G_RM_OPA_SURF + G_AC_THRESHOLD): alpha threshold set, alpha output off.
    FeatureSet post;
    post.opt_alpha = false;
    post.opt_alpha_threshold = true;
    std::string deko_post;
    Check(ProcessTemplate(TemplatePath(shader_root, Platform::Deko3d), post,
                          false, &deko_post),
          "negative control processes pre-fix fixture deko3d template");
    Check(Contains(deko_post, "vOutColor = vec4(texel, 1.0);"),
          "negative control: pre-fix fixture template writes opaque fallback without alpha");
    Check(!Contains(deko_post, "if (alpha_compare < alpha_threshold) discard;"),
          "negative control: pre-fix fixture template lacks dynamic threshold");
    Check(!Contains(deko_post, "if (texel.a < 8.0 / 256.0) discard;"),
          "negative control: pre-fix fixture template drops threshold when o_alpha is off");

    FeatureSet prim_edge;
    prim_edge.opt_alpha = true;
    prim_edge.opt_texture_edge = true;
    prim_edge.opt_alpha_threshold = true;
    prim_edge.opt_prim_depth = true;
    std::string deko_prim_edge;
    Check(ProcessTemplate(TemplatePath(shader_root, Platform::Deko3d), prim_edge,
                          false, &deko_prim_edge),
          "negative control processes pre-fix fixture shader template");
    Check(Contains(deko_prim_edge, "if (texel.a > 0.19)"),
          "negative control: pre-fix fixture template uses 0.19 texture-edge cutoff");
    Check(Contains(deko_prim_edge, "8.0 / 256.0"),
          "negative control: pre-fix fixture template uses hardcoded threshold");

    std::printf("NEGATIVE_CONTROL: %s checks=%d failures=%d\n",
                g_failures == 0 ? "PASS" : "FAIL", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}

#else

namespace {

FeatureSet FeaturesFromState(const Fast::N64RdpRenderState& s) {
    FeatureSet f;
    f.opt_alpha = s.alpha_compute;
    f.opt_fog = s.fog;
    f.opt_texture_edge = s.texture_edge;
    f.opt_noise = s.noise;
    f.opt_2cyc = s.two_cycle;
    f.opt_alpha_threshold = s.alpha_threshold;
    f.opt_invisible = s.invisible;
    f.opt_grayscale = s.grayscale;
    f.opt_prim_depth = s.prim_depth;
    f.opt_blend = s.blend_enable;
    return f;
}

void CheckOrderedStore(const std::string& shader, const char* compare,
                       const char* store, const char* what) {
    const size_t compare_at = shader.find(compare);
    const size_t store_at = shader.find(store);
    Check(compare_at != std::string::npos && store_at != std::string::npos &&
              compare_at < store_at,
          what);
}

void CheckThresholdShader(const char* label, Platform platform,
                          const std::string& shader, bool expect_prim_depth,
                          bool expect_texture_edge) {
    char msg[256];
    std::snprintf(msg, sizeof(msg), "%s: dynamic threshold compare present", label);
    switch (platform) {
        case Platform::Deko3d:
        case Platform::OpenGL:
        case Platform::DirectX: {
            const char* compare = "if (alpha_compare < alpha_threshold) discard;";
            const char* edge = "if (texel.a > 0.19) texel.a = 1.0; else discard;";
            Check(Contains(shader, compare), msg);
            Check(!Contains(shader, "8.0 / 256.0"),
                  "threshold shader has no hardcoded 8/256");
            Check(!Contains(shader, "vec4(texel, 1.0);"),
                  "threshold shader does not force opaque output");
            Check(!Contains(shader, "float4(texel, 1.0)"),
                  "threshold shader does not force opaque float4 output");
            if (expect_texture_edge) {
                Check(Contains(shader, edge),
                      "non-blended TEX_EDGE keeps coverage cutout approximation");
                CheckOrderedStore(shader, compare, edge,
                                  "alpha threshold discards before TEX_EDGE clamp");
            } else {
                Check(!Contains(shader, "> 0.19"),
                      "non-TEX_EDGE threshold shader has no legacy 0.19 cutoff");
            }
            // Structural shader check: a rejected fragment takes the discard
            // path before every color/depth store, so the GPU suppresses those
            // writes and leaves destination color/depth untouched. This is a
            // generated-shader check, not a fragment execution/readback.
            if (platform == Platform::Deko3d) {
                CheckOrderedStore(shader, compare, "vOutColor = texel;",
                                  "threshold discard precedes deko3d color store");
                if (expect_prim_depth) {
                    CheckOrderedStore(shader, compare, "gl_FragDepth = prim_depth;",
                                      "threshold discard precedes deko3d depth store");
                }
            } else if (platform == Platform::OpenGL) {
                CheckOrderedStore(shader, compare, "gl_FragColor = texel;",
                                  "threshold discard precedes OpenGL color store");
                if (expect_prim_depth) {
                    CheckOrderedStore(shader, compare, "gl_FragDepth = prim_depth;",
                                      "threshold discard precedes OpenGL depth store");
                }
            } else {
                CheckOrderedStore(shader, compare, "PSOutput output;",
                                  "threshold discard precedes DirectX output block");
                CheckOrderedStore(shader, compare, "output.color =",
                                  "threshold discard precedes DirectX color store");
                if (expect_prim_depth) {
                    CheckOrderedStore(shader, compare, "output.depth = prim_depth;",
                                      "threshold discard precedes DirectX depth store");
                }
            }
            break;
        }
        case Platform::Metal: {
            const char* compare =
                "if (alpha_compare < drawUniforms.alpha_threshold) discard_fragment();";
            const char* edge =
                "if (texel.w > 0.19) texel.w = 1.0; else discard_fragment();";
            Check(Contains(shader, compare), msg);
            Check(!Contains(shader, "8.0 / 256.0"),
                  "threshold shader has no hardcoded 8/256");
            Check(!Contains(shader, "float4(texel, 1.0)"),
                  "threshold shader does not force opaque output");
            if (expect_texture_edge) {
                Check(Contains(shader, edge),
                      "non-blended TEX_EDGE keeps coverage cutout approximation");
                CheckOrderedStore(shader, compare, edge,
                                  "alpha threshold discards before TEX_EDGE clamp");
            } else {
                Check(!Contains(shader, "> 0.19"),
                      "non-TEX_EDGE threshold shader has no legacy 0.19 cutoff");
            }
            CheckOrderedStore(shader, compare, "out.color =",
                              "threshold discard precedes Metal color store");
            if (expect_prim_depth) {
                CheckOrderedStore(shader, compare,
                                  "out.depth = drawUniforms.prim_depth;",
                                  "threshold discard precedes Metal depth store");
            }
            break;
        }
    }
    switch (platform) {
        case Platform::Deko3d:
            Check(Contains(shader, "float alpha_threshold;"),
                  "deko3d FsParams exposes alpha_threshold");
            break;
        case Platform::OpenGL:
            Check(Contains(shader, "uniform float alpha_threshold;"),
                  "OpenGL shader exposes alpha_threshold uniform");
            break;
        case Platform::DirectX:
            Check(Contains(shader, "float alpha_threshold;"),
                  "DirectX shader exposes alpha_threshold");
            break;
        case Platform::Metal:
            Check(Contains(shader, "float alpha_threshold;"),
                  "Metal DrawUniforms exposes alpha_threshold");
            break;
    }
}

void CheckState(const char* label, uint32_t oml, uint32_t omh, bool grayscale,
                bool alpha_compute, bool blend_enable, bool fog,
                bool texture_edge, bool noise, bool two_cycle,
                bool alpha_threshold, bool invisible, bool prim_depth) {
    const Fast::N64RdpRenderState s =
        Fast::n64_derive_rdp_state(oml, omh, grayscale);
    char msg[256];
    std::snprintf(msg, sizeof(msg), "%s: derived state flags", label);
    Check(s.alpha_compute == alpha_compute && s.blend_enable == blend_enable &&
              s.fog == fog && s.texture_edge == texture_edge &&
              s.noise == noise && s.two_cycle == two_cycle &&
              s.alpha_threshold == alpha_threshold &&
              s.invisible == invisible && s.grayscale == grayscale &&
              s.prim_depth == prim_depth,
          msg);
}

void CheckAllTemplates(const char* label, const std::string& shader_root,
                       const Fast::N64RdpRenderState& state, bool expect_threshold) {
    const FeatureSet f = FeaturesFromState(state);
    for (Platform platform :
         { Platform::Deko3d, Platform::OpenGL, Platform::DirectX, Platform::Metal }) {
        std::string out;
        char path_label[128];
        std::snprintf(path_label, sizeof(path_label), "%s/%d", label,
                      static_cast<int>(platform));
        Check(ProcessTemplate(TemplatePath(shader_root, platform), f, false, &out),
              path_label);
        if (expect_threshold) {
            CheckThresholdShader(path_label, platform, out, state.prim_depth,
                                 state.texture_edge);
        } else {
            Check(!Contains(out, "if (alpha_compare < alpha_threshold) discard;") &&
                      !Contains(out, "if (alpha_compare < drawUniforms.alpha_threshold) discard_fragment();") &&
                      !Contains(out, "8.0 / 256.0"),
                  "non-threshold shader has no alpha threshold test");
        }
    }
}

uint32_t ColorComb(uint32_t a, uint32_t b, uint32_t c, uint32_t d) {
    return (a & 0xf) | ((b & 0xf) << 4) | ((c & 0x1f) << 8) | ((d & 7) << 13);
}

uint32_t AlphaComb(uint32_t a, uint32_t b, uint32_t c, uint32_t d) {
    return (a & 7) | ((b & 7) << 3) | ((c & 7) << 6) | ((d & 7) << 9);
}

uint64_t CombineMode(uint32_t rgb0, uint32_t alpha0, uint32_t rgb1, uint32_t alpha1) {
    return static_cast<uint64_t>(rgb0) |
           (static_cast<uint64_t>(alpha0) << 16) |
           (static_cast<uint64_t>(rgb1) << 28) |
           (static_cast<uint64_t>(alpha1) << 44);
}

uint32_t CombinerNibble(uint64_t shader_id0, int cycle, int channel, int slot) {
    return static_cast<uint32_t>((shader_id0 >> (cycle * 32 + channel * 16 + slot * 4)) & 0xf);
}

// 4-bit shader slot token for G_CCMUX_COMBINED_ALPHA. The pre-fix SDK does
// not define this enum entry (the next free 4-bit value after SHADER_NOISE is
// 15), so the literal keeps this RED regression compilable before the fix.
constexpr uint32_t kCombinedAlphaShaderToken = 15;

FeatureSet FeaturesFromCC(const CCFeatures& cc) {
    FeatureSet f;
    std::memcpy(f.c, cc.c, sizeof(f.c));
    f.opt_alpha = cc.opt_alpha;
    f.opt_fog = cc.opt_fog;
    f.opt_texture_edge = cc.opt_texture_edge;
    f.opt_noise = cc.opt_noise;
    f.opt_2cyc = cc.opt_2cyc;
    f.opt_alpha_threshold = cc.opt_alpha_threshold;
    f.opt_invisible = cc.opt_invisible;
    f.opt_grayscale = cc.opt_grayscale;
    f.opt_prim_depth = cc.opt_prim_depth;
    f.opt_blend = cc.opt_blend;
    f.usedTextures[0] = cc.usedTextures[0];
    f.usedTextures[1] = cc.usedTextures[1];
    f.used_masks[0] = cc.used_masks[0];
    f.used_masks[1] = cc.used_masks[1];
    f.used_blend[0] = cc.used_blend[0];
    f.used_blend[1] = cc.used_blend[1];
    f.clamp[0][0] = cc.clamp[0][0];
    f.clamp[0][1] = cc.clamp[0][1];
    f.clamp[1][0] = cc.clamp[1][0];
    f.clamp[1][1] = cc.clamp[1][1];
    f.numInputs = cc.numInputs;
    std::memcpy(f.do_single, cc.do_single, sizeof(f.do_single));
    std::memcpy(f.do_multiply, cc.do_multiply, sizeof(f.do_multiply));
    std::memcpy(f.do_mix, cc.do_mix, sizeof(f.do_mix));
    std::memcpy(f.color_alpha_same, cc.color_alpha_same, sizeof(f.color_alpha_same));
    return f;
}

void TestWorldCellCombinerInputs(const std::string& shader_root) {
    // Exact two-cycle translucent world-cell combiners from overlay2_7558F0.c
    // (vtxFlags 0x10 and 0x200):
    //   cycle0 RGB: TEXEL1, TEXEL0, SHADE_ALPHA, TEXEL0
    //   cycle1 RGB: PRIMITIVE, SHADE, COMBINED, SHADE
    const uint64_t comb_0x10 = CombineMode(
        ColorComb(G_CCMUX_TEXEL1, G_CCMUX_TEXEL0, G_CCMUX_SHADE_ALPHA, G_CCMUX_TEXEL0),
        AlphaComb(0, 0, 0, G_ACMUX_PRIMITIVE),
        ColorComb(G_CCMUX_PRIMITIVE, G_CCMUX_SHADE, G_CCMUX_COMBINED, G_CCMUX_SHADE),
        AlphaComb(0, 0, 0, G_ACMUX_PRIMITIVE));
    const uint64_t comb_0x200 = CombineMode(
        ColorComb(G_CCMUX_TEXEL1, G_CCMUX_TEXEL0, G_CCMUX_SHADE_ALPHA, G_CCMUX_TEXEL0),
        AlphaComb(G_ACMUX_TEXEL1, G_ACMUX_PRIMITIVE, G_ACMUX_SHADE, G_ACMUX_PRIMITIVE),
        ColorComb(G_CCMUX_PRIMITIVE, G_CCMUX_SHADE, G_CCMUX_COMBINED, G_CCMUX_SHADE),
        AlphaComb(0, 0, 0, G_ACMUX_COMBINED));

    for (int variant = 0; variant < 2; ++variant) {
        const char* label = variant == 0 ? "world-cell 0x10 combiner" : "world-cell 0x200 combiner";
        const uint64_t mode = variant == 0 ? comb_0x10 : comb_0x200;
        ColorCombinerKey key{ mode, SHADER_OPT(_2CYC) | SHADER_OPT(ALPHA), 0 };
        std::string err;
        Fast::ColorCombinerGeneration gen = {};
        {
            StderrCapture capture;
            gen = Fast::GenerateColorCombiner(key);
            err = capture.Finish();
        }
        if (!err.empty()) {
            std::fprintf(stderr, "%s: captured stderr: %s", label, err.c_str());
        }
        char msg[256];
        auto check = [&](bool condition, const char* what) {
            std::snprintf(msg, sizeof(msg), "%s: %s", label, what);
            Check(condition, msg);
        };
        check(err.find("Unsupported ccmux") == std::string::npos,
              "no Unsupported ccmux warning");
        check(CombinerNibble(gen.shader_id0, 0, 0, 0) == SHADER_TEXEL1, "cycle0 RGB A is TEXEL1");
        check(CombinerNibble(gen.shader_id0, 0, 0, 1) == SHADER_TEXEL0, "cycle0 RGB B is TEXEL0");
        check(CombinerNibble(gen.shader_id0, 0, 0, 2) == SHADER_INPUT_1,
              "cycle0 RGB C is SHADE_ALPHA input");
        check(CombinerNibble(gen.shader_id0, 0, 0, 3) == SHADER_TEXEL0, "cycle0 RGB D is TEXEL0");
        check(gen.shader_input_mapping[0][0] == G_CCMUX_SHADE_ALPHA,
              "cycle0 input slot 1 packs SHADE_ALPHA");
        check(CombinerNibble(gen.shader_id0, 1, 0, 0) == SHADER_INPUT_2,
              "cycle1 RGB A is PRIMITIVE input");
        check(CombinerNibble(gen.shader_id0, 1, 0, 1) == SHADER_INPUT_3, "cycle1 RGB B is SHADE input");
        check(CombinerNibble(gen.shader_id0, 1, 0, 2) == SHADER_COMBINED, "cycle1 RGB C is COMBINED");
        check(CombinerNibble(gen.shader_id0, 1, 0, 3) == SHADER_INPUT_3,
              "cycle1 RGB D reuses SHADE input");
        check(gen.shader_input_mapping[0][1] == G_CCMUX_PRIMITIVE,
              "cycle1 input slot 2 packs PRIMITIVE");
        check(gen.shader_input_mapping[0][2] == G_CCMUX_SHADE, "cycle1 input slot 3 packs SHADE");
        if (variant == 0) {
            check(CombinerNibble(gen.shader_id0, 0, 1, 3) == SHADER_0,
                  "unused cycle0 alpha is cleared for 0x10 combiner");
            check(CombinerNibble(gen.shader_id0, 1, 1, 3) == SHADER_INPUT_1,
                  "cycle1 alpha D is PRIMITIVE input");
            check(gen.shader_input_mapping[1][0] == G_ACMUX_PRIMITIVE,
                  "alpha input slot 1 packs PRIMITIVE");
        } else {
            check(CombinerNibble(gen.shader_id0, 0, 1, 0) == SHADER_TEXEL1, "cycle0 alpha A is TEXEL1");
            check(CombinerNibble(gen.shader_id0, 0, 1, 1) == SHADER_INPUT_1,
                  "cycle0 alpha B is PRIMITIVE input");
            check(CombinerNibble(gen.shader_id0, 0, 1, 2) == SHADER_INPUT_2,
                  "cycle0 alpha C is SHADE input");
            check(CombinerNibble(gen.shader_id0, 0, 1, 3) == SHADER_INPUT_1,
                  "cycle0 alpha D reuses PRIMITIVE input");
            check(CombinerNibble(gen.shader_id0, 1, 1, 3) == SHADER_COMBINED,
                  "cycle1 alpha D is COMBINED");
            check(gen.shader_input_mapping[1][0] == G_ACMUX_PRIMITIVE &&
                      gen.shader_input_mapping[1][1] == G_ACMUX_SHADE,
                  "alpha input slots 1/2 pack PRIMITIVE/SHADE");
        }
        CCFeatures features{};
        gfx_cc_get_features(gen.shader_id0, gen.shader_id1, &features);
        check(features.numInputs == 3, "features derive 3 shader inputs");
        check(features.usedTextures[0] && features.usedTextures[1], "features use both textures");
        check(features.opt_alpha && features.opt_2cyc, "features keep alpha and 2-cycle options");
        check(features.c[0][0][2] == SHADER_INPUT_1, "features expose SHADE_ALPHA cycle0 C slot");
        FeatureSet f = FeaturesFromCC(features);
        for (Platform platform : { Platform::Deko3d, Platform::OpenGL, Platform::DirectX, Platform::Metal }) {
            std::string out;
            check(ProcessTemplate(TemplatePath(shader_root, platform), f, false, &out),
                  "world-cell template processes");
            if (platform == Platform::Deko3d) {
                check(Contains(out, "vec4 texel;") && Contains(out, "in vec4 vInput1;"),
                      "world-cell deko3d shader uses vec4 texel and vec4 alpha input");
            }
        }
    }
}

void TestCombinedAlphaSlotSemantics(const std::string& shader_root) {
    // cycle0 alpha = TEXEL0.a; cycle1 RGB = (TEXEL1 - COMBINED) * COMBINED_ALPHA + TEXEL0.
    // The raw C-slot value 7 is COMBINED_ALPHA, not NOISE (NOISE is A/B/D slot 7;
    // B-slot 7 is K4 and D-slot 7 is zero per RDP slot decoding).
    const uint64_t combined_alpha_mode = CombineMode(
        ColorComb(0, 0, 0, G_CCMUX_TEXEL0),
        AlphaComb(0, 0, 0, G_ACMUX_TEXEL0),
        ColorComb(G_CCMUX_TEXEL1, G_CCMUX_COMBINED, G_CCMUX_COMBINED_ALPHA, G_CCMUX_TEXEL0),
        AlphaComb(0, 0, 0, G_ACMUX_1));
    {
        ColorCombinerKey key{ combined_alpha_mode, SHADER_OPT(_2CYC), 0 };
        std::string err;
        Fast::ColorCombinerGeneration gen = {};
        {
            StderrCapture capture;
            gen = Fast::GenerateColorCombiner(key);
            err = capture.Finish();
        }
        Check(err.find("Unsupported ccmux") == std::string::npos,
              "COMBINED_ALPHA generates no unsupported ccmux warning");
        Check(CombinerNibble(gen.shader_id0, 1, 0, 0) == SHADER_TEXEL1,
              "COMBINED_ALPHA combiner cycle1 RGB A is TEXEL1");
        Check(CombinerNibble(gen.shader_id0, 1, 0, 1) == SHADER_COMBINED,
              "COMBINED_ALPHA combiner cycle1 RGB B is COMBINED");
        Check(CombinerNibble(gen.shader_id0, 1, 0, 2) == kCombinedAlphaShaderToken,
              "cycle1 RGB C slot value 7 maps to COMBINED_ALPHA token 15, not NOISE");
        Check(CombinerNibble(gen.shader_id0, 1, 0, 2) != SHADER_NOISE,
              "COMBINED_ALPHA is distinguished from NOISE");
        Check(CombinerNibble(gen.shader_id0, 1, 0, 3) == SHADER_TEXEL0,
              "COMBINED_ALPHA combiner cycle1 RGB D is TEXEL0");
        Check(CombinerNibble(gen.shader_id0, 0, 1, 3) == SHADER_TEXEL0,
              "cycle0 alpha is preserved for cycle1 COMBINED_ALPHA");
        Check((gen.shader_id1 & SHADER_OPT(ALPHA)) != 0,
              "COMBINED_ALPHA forces alpha computation when options omit ALPHA");
        CCFeatures features{};
        gfx_cc_get_features(gen.shader_id0, gen.shader_id1, &features);
        Check(features.opt_alpha && features.opt_2cyc,
              "COMBINED_ALPHA features enable alpha and 2-cycle paths");
        Check(features.c[1][0][2] == kCombinedAlphaShaderToken,
              "COMBINED_ALPHA token survives gfx_cc_get_features");
        Check(!features.color_alpha_same[1],
              "COMBINED_ALPHA RGB differs from alpha combiner");
        FeatureSet f = FeaturesFromCC(features);
        for (Platform platform : { Platform::Deko3d, Platform::OpenGL, Platform::DirectX, Platform::Metal }) {
            std::string out;
            Check(ProcessTemplate(TemplatePath(shader_root, platform), f, false, &out),
                  "COMBINED_ALPHA template processes");
            const bool glsl = platform == Platform::Deko3d || platform == Platform::OpenGL;
            Check(Contains(out, glsl ? "vec4 texel;" : "float4 texel;"),
                  "COMBINED_ALPHA enables the vec4/float4 alpha texel path");
        }
    }

    // Negative control: A-slot 7 remains NOISE and does not force alpha.
    {
        const uint64_t noise_mode = CombineMode(
            ColorComb(G_CCMUX_NOISE, G_CCMUX_TEXEL0, G_CCMUX_TEXEL0, G_CCMUX_TEXEL0),
            AlphaComb(0, 0, 0, G_ACMUX_1), 0, 0);
        ColorCombinerKey key{ noise_mode, 0, 0 };
        std::string err;
        Fast::ColorCombinerGeneration gen = {};
        {
            StderrCapture capture;
            gen = Fast::GenerateColorCombiner(key);
            err = capture.Finish();
        }
        Check(err.find("Unsupported ccmux") == std::string::npos,
              "A-slot NOISE control has no unsupported ccmux warning");
        Check(CombinerNibble(gen.shader_id0, 0, 0, 0) == SHADER_NOISE,
              "A-slot value 7 remains NOISE");
        Check((gen.shader_id1 & SHADER_OPT(ALPHA)) == 0,
              "A-slot NOISE does not force alpha computation");
        CCFeatures features{};
        gfx_cc_get_features(gen.shader_id0, gen.shader_id1, &features);
        Check(!features.opt_alpha, "A-slot NOISE features keep alpha off");
    }

    // Negative control: B-slot 7 remains K4 (CONVERT_K4 input).
    {
        const uint64_t k4_mode = CombineMode(
            ColorComb(G_CCMUX_TEXEL0, G_CCMUX_K4, G_CCMUX_TEXEL0, G_CCMUX_TEXEL0),
            AlphaComb(0, 0, 0, G_ACMUX_1), 0, 0);
        ColorCombinerKey key{ k4_mode, 0, 0 };
        std::string err;
        Fast::ColorCombinerGeneration gen = {};
        {
            StderrCapture capture;
            gen = Fast::GenerateColorCombiner(key);
            err = capture.Finish();
        }
        Check(err.find("Unsupported ccmux") == std::string::npos,
              "B-slot K4 control has no unsupported ccmux warning");
        Check(gen.shader_input_mapping[0][0] == G_CCMUX_CONVERT_K4,
              "B-slot value 7 maps to K4/CONVERT_K4 input");
        Check(CombinerNibble(gen.shader_id0, 0, 0, 1) == SHADER_INPUT_1,
              "B-slot K4 uses shader input slot 1");
    }

    // Cycle-0 C-slot 7 has no previous cycle alpha available (RDP initializes
    // combined alpha to 0), and must not alias NOISE or force alpha either.
    {
        const uint64_t cycle0_combined_mode = CombineMode(
            ColorComb(G_CCMUX_TEXEL1, G_CCMUX_TEXEL0, G_CCMUX_COMBINED_ALPHA, G_CCMUX_TEXEL0),
            AlphaComb(0, 0, 0, G_ACMUX_TEXEL0), 0, 0);
        ColorCombinerKey key{ cycle0_combined_mode, 0, 0 };
        std::string err;
        Fast::ColorCombinerGeneration gen = {};
        {
            StderrCapture capture;
            gen = Fast::GenerateColorCombiner(key);
            err = capture.Finish();
        }
        Check(err.find("Unsupported ccmux") == std::string::npos,
              "cycle0 COMBINED_ALPHA control has no unsupported ccmux warning");
        Check(CombinerNibble(gen.shader_id0, 0, 0, 2) == SHADER_0,
              "cycle0 C-slot COMBINED_ALPHA resolves to 0, not NOISE");
        Check((gen.shader_id1 & SHADER_OPT(ALPHA)) == 0,
              "cycle0 COMBINED_ALPHA does not force alpha computation");
    }
}

void TestCombinerOverloadedSlots() {
    // A/D slot 6 is ONE; C slot 6 is SCALE; D slot 7 is ZERO.
    {
        const uint64_t scale_mode = CombineMode(
            ColorComb(G_CCMUX_1, G_CCMUX_TEXEL0, G_CCMUX_SCALE, G_CCMUX_NOISE),
            AlphaComb(0, 0, 0, G_ACMUX_1), 0, 0);
        ColorCombinerKey key{ scale_mode, 0, 0 };
        std::string err;
        Fast::ColorCombinerGeneration gen = {};
        {
            StderrCapture capture;
            gen = Fast::GenerateColorCombiner(key);
            err = capture.Finish();
        }
        Check(err.find("Unsupported ccmux") == std::string::npos,
              "overloaded slot control has no unsupported ccmux warning");
        Check(CombinerNibble(gen.shader_id0, 0, 0, 0) == SHADER_1, "A-slot 6 remains ONE");
        Check(CombinerNibble(gen.shader_id0, 0, 0, 1) == SHADER_TEXEL0, "B-slot TEXEL0 unchanged");
        Check(CombinerNibble(gen.shader_id0, 0, 0, 2) == SHADER_INPUT_1, "C-slot SCALE uses input");
        Check(gen.shader_input_mapping[0][0] == G_CCMUX_KEY_SCALE, "C-slot 6 maps to SCALE");
        Check(CombinerNibble(gen.shader_id0, 0, 0, 3) == SHADER_0, "D-slot 7 maps to ZERO");
    }
    // C slot 15 is K5; C slot 11 is SHADE_ALPHA input.
    {
        const uint64_t k5_mode = CombineMode(
            ColorComb(G_CCMUX_SHADE, G_CCMUX_TEXEL0, G_CCMUX_K5, G_CCMUX_TEXEL0),
            AlphaComb(0, 0, 0, G_ACMUX_1), 0, 0);
        ColorCombinerKey key{ k5_mode, 0, 0 };
        std::string err;
        Fast::ColorCombinerGeneration gen = {};
        {
            StderrCapture capture;
            gen = Fast::GenerateColorCombiner(key);
            err = capture.Finish();
        }
        Check(err.find("Unsupported ccmux") == std::string::npos,
              "K5 slot control has no unsupported ccmux warning");
        Check(gen.shader_input_mapping[0][0] == G_CCMUX_SHADE, "SHADE packs input slot 1");
        Check(gen.shader_input_mapping[0][1] == G_CCMUX_CONVERT_K5, "C-slot 15 maps to K5");
        Check(CombinerNibble(gen.shader_id0, 0, 0, 0) == SHADER_INPUT_1, "SHADE uses slot 1 token");
        Check(CombinerNibble(gen.shader_id0, 0, 0, 2) == SHADER_INPUT_2, "K5 uses slot 2 token");
    }
}

void TestCombinerMaxInputCapacity() {
    // The RDP can address at most 7 distinct input-mappable colour sources
    // across two cycles (3 common A/D sources, 2 B-slot extras, 2 C-slot extras).
    // Use every slot to assert the shader_input_mapping[2][7] capacity boundary
    // and SHADE_ALPHA participation without out-of-bounds writes.
    const uint64_t mode = CombineMode(
        ColorComb(G_CCMUX_PRIMITIVE, G_CCMUX_CENTER, G_CCMUX_SHADE_ALPHA, G_CCMUX_SHADE),
        AlphaComb(0, 0, 0, G_ACMUX_SHADE),
        ColorComb(G_CCMUX_ENVIRONMENT, G_CCMUX_K4, G_CCMUX_LOD_FRACTION, G_CCMUX_COMBINED),
        AlphaComb(0, 0, 0, G_ACMUX_SHADE));
    ColorCombinerKey key{ mode, SHADER_OPT(_2CYC) | SHADER_OPT(ALPHA), 0 };
    std::string err;
    Fast::ColorCombinerGeneration gen = {};
    {
        StderrCapture capture;
        gen = Fast::GenerateColorCombiner(key);
        err = capture.Finish();
    }
    Check(err.find("Unsupported ccmux") == std::string::npos,
          "7-input combiner has no unsupported ccmux warning");
    const uint32_t expected_cycle0[4] = { SHADER_INPUT_1, SHADER_INPUT_2, SHADER_INPUT_3, SHADER_INPUT_4 };
    const uint32_t expected_cycle1[4] = { SHADER_INPUT_5, SHADER_INPUT_6, SHADER_INPUT_7, SHADER_COMBINED };
    const uint8_t expected_mapping[7] = {
        G_CCMUX_PRIMITIVE, G_CCMUX_KEY_CENTER, G_CCMUX_SHADE_ALPHA, G_CCMUX_SHADE,
        G_CCMUX_ENVIRONMENT, G_CCMUX_CONVERT_K4, G_CCMUX_LOD_FRACTION,
    };
    for (int slot = 0; slot < 4; ++slot) {
        Check(CombinerNibble(gen.shader_id0, 0, 0, slot) == expected_cycle0[slot],
              "7-input combiner cycle0 slot mapping");
        Check(CombinerNibble(gen.shader_id0, 1, 0, slot) == expected_cycle1[slot],
              "7-input combiner cycle1 slot mapping");
    }
    for (int slot = 0; slot < 7; ++slot) {
        Check(gen.shader_input_mapping[0][slot] == expected_mapping[slot],
              "7-input combiner input mapping table");
    }
    CCFeatures features{};
    gfx_cc_get_features(gen.shader_id0, gen.shader_id1, &features);
    Check(features.numInputs == 7, "7-input combiner derives numInputs=7");
    Check(gen.shader_input_mapping[1][0] == G_ACMUX_SHADE, "alpha input mapping shares slot 1");
}

void TestFirstCycleAlphaPreservation() {
    // Two-cycle combiner: cycle-0 alpha is TEXEL0.a and cycle-1 output ignores
    // COMBINED entirely (its alpha is constant 1). With no alpha compare the
    // unused cycle-0 alpha can be optimized away; with G_AC_THRESHOLD or
    // G_AC_DITHER, cycle 0 supplies the alpha-compare reference and the real
    // combiner generator must preserve it while cycle 1 still writes constant 1.
    const uint64_t combine_mode = CombineMode(
        ColorComb(0, 0, 0, G_CCMUX_TEXEL0), AlphaComb(0, 0, 0, G_ACMUX_TEXEL0),
        ColorComb(0, 0, 0, G_CCMUX_1), AlphaComb(0, 0, 0, G_ACMUX_1));
    auto CheckMatrix = [&](uint64_t options, uint32_t expected_cycle0_alpha, const char* what) {
        ColorCombinerKey key{combine_mode, options, 0};
        const Fast::ColorCombinerGeneration gen = Fast::GenerateColorCombiner(key);
        Check(CombinerNibble(gen.shader_id0, 0, 1, 3) == expected_cycle0_alpha, what);
        Check(CombinerNibble(gen.shader_id0, 1, 1, 3) == SHADER_1,
              "2-cycle alpha compare leaves final-cycle alpha output unchanged");
    };
    CheckMatrix(SHADER_OPT(_2CYC) | SHADER_OPT(ALPHA) | SHADER_OPT(ALPHA_THRESHOLD),
                SHADER_TEXEL0,
                "2-cycle AC_THRESHOLD preserves cycle-0 alpha when cycle 1 ignores COMBINED");
    CheckMatrix(SHADER_OPT(_2CYC) | SHADER_OPT(ALPHA) | SHADER_OPT(NOISE),
                SHADER_TEXEL0,
                "2-cycle AC_DITHER preserves cycle-0 alpha when cycle 1 ignores COMBINED");
    CheckMatrix(SHADER_OPT(_2CYC) | SHADER_OPT(ALPHA), SHADER_0,
                "2-cycle AC_NONE with alpha compute still optimizes away unused cycle-0 alpha");

    {
        ColorCombinerKey key{combine_mode,
                             SHADER_OPT(_2CYC) | SHADER_OPT(ALPHA) | SHADER_OPT(ALPHA_THRESHOLD), 0};
        const Fast::ColorCombinerGeneration gen = Fast::GenerateColorCombiner(key);
        CCFeatures features{};
        gfx_cc_get_features(gen.shader_id0, gen.shader_id1, &features);
        Check(features.c[0][1][3] == SHADER_TEXEL0,
              "gfx_cc_get_features exposes preserved cycle-0 alpha D slot");
        Check(features.opt_2cyc && features.opt_alpha && features.opt_alpha_threshold,
              "gfx_cc_get_features derives 2-cycle threshold options");
        Check(!features.opt_noise, "gfx_cc_get_features keeps dither off for threshold mode");
    }
    {
        ColorCombinerKey key{combine_mode,
                             SHADER_OPT(_2CYC) | SHADER_OPT(ALPHA) | SHADER_OPT(NOISE), 0};
        const Fast::ColorCombinerGeneration gen = Fast::GenerateColorCombiner(key);
        CCFeatures features{};
        gfx_cc_get_features(gen.shader_id0, gen.shader_id1, &features);
        Check(features.c[0][1][3] == SHADER_TEXEL0,
              "gfx_cc_get_features exposes preserved cycle-0 alpha for dither");
        Check(features.opt_2cyc && features.opt_alpha && features.opt_noise,
              "gfx_cc_get_features derives 2-cycle dither options");
        Check(!features.opt_alpha_threshold,
              "gfx_cc_get_features keeps threshold off for dither mode");
    }
}

void TestTwoCycleAlphaCompareReference(const std::string& shader_root) {
    FeatureSet f;
    f.opt_alpha = true;
    f.opt_2cyc = true;
    f.opt_alpha_threshold = true;
    f.opt_texture_edge = false;
    f.usedTextures[0] = true;
    f.usedTextures[1] = false;
    f.numInputs = 1;
    for (Platform platform : { Platform::Deko3d, Platform::OpenGL, Platform::DirectX, Platform::Metal }) {
        std::string out;
        Check(ProcessTemplate(TemplatePath(shader_root, platform), f, false, &out),
              "two-cycle AC_THRESHOLD template processes");
        const bool metal = platform == Platform::Metal;
        const char* declaration = "float alpha_compare = 0.0;";
        const char* capture = metal ? "alpha_compare = texel.w;" : "alpha_compare = texel.a;";
        const char* wrap = "alpha_compare = WRAP(alpha_compare, -0.51, 1.51);";
        const char* clamp = "alpha_compare = clamp(alpha_compare, 0.0, 1.0);";
        const char* compare = metal
                                  ? "if (alpha_compare < drawUniforms.alpha_threshold) discard_fragment();"
                                  : "if (alpha_compare < alpha_threshold) discard;";
        const char* output_store = metal ? "out.color = texel;"
                                     : (platform == Platform::OpenGL ? "gl_FragColor = texel;"
                                                                    : "vOutColor = texel;");
        const char* dx_output_store = "output.color = texel;";
        Check(Contains(out, declaration), "two-cycle compare declares alpha_compare");
        Check(Contains(out, capture), "two-cycle compare captures cycle-0 alpha");
        Check(Contains(out, wrap) && Contains(out, clamp),
              "two-cycle compare wraps and clamps the captured alpha reference");
        Check(Contains(out, compare), "two-cycle compare tests captured alpha reference");
        Check(!Contains(out, "if (texel.a < alpha_threshold) discard;") &&
                  !Contains(out, "if (texel.a < alpha_threshold) discard_fragment();") &&
                  !Contains(out, "if (texel.w < drawUniforms.alpha_threshold) discard_fragment();"),
              "two-cycle compare does not use final texel alpha");
        Check(!Contains(out, "texel.a = alpha_compare") &&
                  !Contains(out, "texel.w = alpha_compare") &&
                  !Contains(out, "texel = alpha_compare"),
              "two-cycle compare does not overwrite final-cycle texel with cycle-0 alpha");

        const size_t p_capture = out.find(capture);
        const size_t p_wrap = out.find(wrap);
        const size_t p_clamp = out.find(clamp);
        const size_t p_compare = out.find(compare);
        const size_t p_store = platform == Platform::DirectX ? out.find(dx_output_store)
                                                             : out.find(output_store);
        Check(p_capture != std::string::npos && p_wrap != std::string::npos &&
                  p_clamp != std::string::npos && p_compare != std::string::npos &&
                  p_store != std::string::npos,
              "two-cycle compare and final output store are present");
        Check(p_capture < p_wrap && p_wrap < p_clamp && p_clamp < p_compare,
              "two-cycle alpha reference is wrapped/clamped before compare");
        Check(p_compare < p_store,
              "two-cycle compare precedes final-cycle output store");
        const size_t first_assign = out.find("texel = vec4(0.0);");
        const size_t second_assign = out.find("texel = vec4(0.0);", first_assign + 1);
        Check(first_assign != std::string::npos && second_assign != std::string::npos &&
                  first_assign < p_capture && p_capture < second_assign,
              "two-cycle alpha capture occurs after cycle 0 and before cycle 1");
    }
}

void TestAlphaDitherRandomThreshold(const std::string& shader_root) {
    FeatureSet f;
    f.opt_alpha = true;
    f.opt_noise = true;
    f.usedTextures[0] = true;
    f.usedTextures[1] = false;
    f.numInputs = 1;
    for (Platform platform : { Platform::Deko3d, Platform::OpenGL, Platform::DirectX, Platform::Metal }) {
        std::string out;
        Check(ProcessTemplate(TemplatePath(shader_root, platform), f, false, &out),
              "AC_DITHER template processes");
        const bool metal = platform == Platform::Metal;
        const bool dx = platform == Platform::DirectX;
        const char* capture = metal ? "alpha_compare = texel.w;" : "alpha_compare = texel.a;";
        const char* clamp = "alpha_compare = clamp(alpha_compare, 0.0, 1.0);";
        Check(Contains(out, "float alpha_compare = 0.0;") &&
                  Contains(out, capture) && Contains(out, clamp),
              "AC_DITHER captures and clamps cycle-0 alpha reference");
        Check(Contains(out, "if (alpha_compare < random("),
              "AC_DITHER rejects with random-threshold compare");
        const size_t compare_pos = out.find("if (alpha_compare < random(");
        const size_t line_end = out.find('\n', compare_pos);
        Check(compare_pos != std::string::npos &&
                  out.find("discard", compare_pos) < line_end,
              "AC_DITHER random-threshold path discards the fragment");
        Check(out.find(clamp) < compare_pos,
              "AC_DITHER clamps alpha reference before random compare");
        if (metal) {
            Check(Contains(out, "in.position.xy * frameUniforms.noiseScale") &&
                      Contains(out, "float(frameUniforms.frameCount)"),
                  "Metal AC_DITHER uses current screen-space noise and frame");
        } else if (dx) {
            Check(Contains(out, "screenSpace.xy * noise_scale") &&
                      Contains(out, "noise_frame"),
                  "DirectX AC_DITHER uses current screen-space noise and frame");
        } else {
            Check(Contains(out, "gl_FragCoord.xy * noise_scale") &&
                      Contains(out, "float(frame_count)"),
                  "OpenGL/deko3d AC_DITHER uses current screen-space noise and frame");
        }
        Check(!Contains(out, "texel.a *=") && !Contains(out, "texel.w *="),
              "AC_DITHER does not multiply texel alpha by noise");
        Check(!Contains(out, "floor(clamp(random") && !Contains(out, "round(saturate(random"),
              "AC_DITHER does not use legacy additive noise clamp");
    }
}

template <typename State>
bool HasAlphaCompareField(const State&) {
    if constexpr (requires { std::declval<State>().alpha_compare; }) {
        return true;
    } else {
        return false;
    }
}

template <typename State>
int RawAlphaCompare(const State& s) {
    if constexpr (requires { s.alpha_compare; }) {
        return static_cast<int>(s.alpha_compare);
    } else {
        return -1;
    }
}

template <typename State>
bool HasFieldCoverageModulation(const State&) {
    if constexpr (requires { std::declval<State>().coverage_modulation; }) {
        return true;
    } else {
        return false;
    }
}

template <typename State>
bool CoverageModulation(const State& s) {
    if constexpr (requires { s.coverage_modulation; }) {
        return s.coverage_modulation;
    } else {
        return false;
    }
}

template <typename State>
bool AlphaCoverageSelect(const State& s) {
    if constexpr (requires { s.alpha_coverage_select; }) {
        return s.alpha_coverage_select;
    } else {
        return false;
    }
}

template <typename State>
bool AaCoverage(const State& s) {
    if constexpr (requires { s.aa_coverage; }) {
        return s.aa_coverage;
    } else {
        return false;
    }
}

void TestCoverageDoesNotForceAlphaCompare(const std::string& shader_root) {
    // G_RM_AA_ZB_XLU_LINE has CVG_X_ALPHA, ALPHA_CVG_SEL and AA_EN and uses
    // GPU alpha blending, but its actual alpha-compare mode is G_AC_NONE.
    // Coverage state must be recorded separately and must not force a
    // G_AC_THRESHOLD discard or the non-blended 0.19 cutout.
    const Fast::N64RdpRenderState xlu_line =
        Fast::n64_derive_rdp_state(G_RM_AA_ZB_XLU_LINE | G_RM_AA_ZB_XLU_LINE2, 0, false);
    Check(xlu_line.blend_enable, "XLU line state enables GPU blending");
    Check(xlu_line.alpha_compute, "XLU line state computes alpha for blending");
    Check(!xlu_line.alpha_threshold,
          "CVG_X_ALPHA + XLU blending with G_AC_NONE does not force alpha threshold");
    Check(!xlu_line.noise, "CVG_X_ALPHA + XLU blending does not force alpha dither");
    Check(!xlu_line.texture_edge,
          "XLU line state does not use the legacy non-blended TEX_EDGE approximation");
    Check(HasAlphaCompareField(xlu_line),
          "N64RdpRenderState exposes separate alpha_compare field");
    Check(RawAlphaCompare(xlu_line) == 0,
          "XLU AC_NONE stores N64AlphaCompare::None");
    Check(HasFieldCoverageModulation(xlu_line),
          "N64RdpRenderState exposes separate coverage_modulation field");
    Check(CoverageModulation(xlu_line) && AlphaCoverageSelect(xlu_line) && AaCoverage(xlu_line),
          "XLU line state records CVG_X_ALPHA, ALPHA_CVG_SEL and AA_EN separately");
    Check(RawAlphaCompare(Fast::n64_derive_rdp_state(G_AC_THRESHOLD, 0, false)) == 1,
          "G_AC_THRESHOLD maps to N64AlphaCompare::Threshold");
    Check(RawAlphaCompare(Fast::n64_derive_rdp_state(G_AC_DITHER, 0, false)) == 3,
          "G_AC_DITHER maps to N64AlphaCompare::Dither");
    Check(RawAlphaCompare(Fast::n64_derive_rdp_state(0, 0, false)) == 0,
          "G_AC_NONE maps to N64AlphaCompare::None");

    // Each coverage bit is independent.
    const Fast::N64RdpRenderState cvg_only =
        Fast::n64_derive_rdp_state(CVG_X_ALPHA, 0, false);
    Check(CoverageModulation(cvg_only) && !AlphaCoverageSelect(cvg_only) && !AaCoverage(cvg_only),
          "CVG_X_ALPHA sets only coverage_modulation");
    Check(cvg_only.texture_edge,
          "non-blended CVG_X_ALPHA keeps legacy texture-edge approximation");
    const Fast::N64RdpRenderState sel_only =
        Fast::n64_derive_rdp_state(ALPHA_CVG_SEL, 0, false);
    Check(!CoverageModulation(sel_only) && AlphaCoverageSelect(sel_only) && !AaCoverage(sel_only),
          "ALPHA_CVG_SEL sets only alpha_coverage_select");
    Check(!sel_only.texture_edge, "ALPHA_CVG_SEL alone is not CVG_X_ALPHA");
    const Fast::N64RdpRenderState aa_only = Fast::n64_derive_rdp_state(AA_EN, 0, false);
    Check(!CoverageModulation(aa_only) && !AlphaCoverageSelect(aa_only) && AaCoverage(aa_only),
          "AA_EN sets only aa_coverage");
    Check(!aa_only.texture_edge, "AA_EN alone is not CVG_X_ALPHA");

    for (Platform platform : { Platform::Deko3d, Platform::OpenGL, Platform::DirectX, Platform::Metal }) {
        std::string out;
        Check(ProcessTemplate(TemplatePath(shader_root, platform),
                              FeaturesFromState(xlu_line), false, &out),
              "CVG_X_ALPHA + XLU AC_NONE template processes");
        Check(!Contains(out, "discard;") && !Contains(out, "discard_fragment();") &&
                  !Contains(out, "> 0.19") && !Contains(out, "if (alpha_compare"),
              "CVG_X_ALPHA + XLU AC_NONE shader has no alpha compare/discard or 0.19 cutoff");
    }
    const uint32_t tex_edge = G_RM_TEX_EDGE | G_RM_TEX_EDGE2;
    const Fast::N64RdpRenderState edge_none =
        Fast::n64_derive_rdp_state(tex_edge, 0, false);
    Check(edge_none.texture_edge && !edge_none.alpha_threshold && edge_none.alpha_compute,
          "TEX_EDGE AC_NONE keeps legacy 0.19 coverage approximation without alpha threshold");
    const Fast::N64RdpRenderState edge_threshold =
        Fast::n64_derive_rdp_state(tex_edge | G_AC_THRESHOLD, 0, false);
    Check(edge_threshold.texture_edge && edge_threshold.alpha_threshold && edge_threshold.alpha_compute,
          "TEX_EDGE AC_THRESHOLD preserves both exact threshold and coverage approximation");
    const Fast::N64RdpRenderState xlu_threshold =
        Fast::n64_derive_rdp_state((G_RM_AA_ZB_XLU_LINE | G_RM_AA_ZB_XLU_LINE2) | G_AC_THRESHOLD, 0, false);
    Check(xlu_threshold.blend_enable && xlu_threshold.alpha_threshold && !xlu_threshold.texture_edge,
          "CVG_X_ALPHA + XLU AC_THRESHOLD tests actual threshold without 0.19 cutout");
}

void TestTaskStartStateAndViewportDepth() {
    // N64 Programming Manual ch.25 gspFast3D default RDP state at each graphic
    // task start. Stale G_ZS_PRIM from a previous task's depth-sourced sprite
    // must not leak into the next task's pixel-depth 3D draws.
    Check(Fast::N64_RDP_TASK_DEFAULT_OTHER_MODE_L == 0u,
          "task default other_mode_l clears alpha compare, depth source and render mode");
    Check(Fast::N64_RDP_TASK_DEFAULT_OTHER_MODE_H == 0x00080CFFu,
          "task default other_mode_h matches documented Fast3D defaults");

    const uint32_t default_h = Fast::N64_RDP_TASK_DEFAULT_OTHER_MODE_H;
    Check(((default_h >> G_MDSFT_PIPELINE) & 1u) == 0u,
          "task default pipeline is NPRIMITIVE");
    Check(((default_h >> G_MDSFT_CYCLETYPE) & 3u) == 0u,
          "task default cycle type is 1CYCLE");
    Check(((default_h >> G_MDSFT_TEXTPERSP) & 1u) == 1u,
          "task default texture perspective is PERSP");
    Check(((default_h >> G_MDSFT_TEXTDETAIL) & 3u) == 0u,
          "task default texture detail is CLAMP");
    Check(((default_h >> G_MDSFT_TEXTLOD) & 1u) == 0u,
          "task default texture LOD is disabled");
    Check(((default_h >> G_MDSFT_TEXTLUT) & 3u) == 0u,
          "task default texture LUT is NONE");
    Check(((default_h >> G_MDSFT_TEXTFILT) & 3u) == 0u,
          "task default texture filter is POINT");
    Check(((default_h >> G_MDSFT_TEXTCONV) & 7u) == 6u,
          "task default texture convert is FILT");
    Check(((default_h >> G_MDSFT_COMBKEY) & 1u) == 0u,
          "task default combine key is NONE");
    Check(((default_h >> G_MDSFT_ALPHADITHER) & 3u) == 3u,
          "task default alpha dither is disabled");
    Check(((default_h >> G_MDSFT_RGBDITHER) & 3u) == 3u,
          "task default color dither is disabled");

    uint32_t oml = 0xC81049D9u; // stale 2-cycle XLU + AC_THRESHOLD + G_ZS_PRIM
    uint32_t omh = 0x00113078u; // stale 2-cycle state
    Fast::n64_apply_task_start_defaults(oml, omh);
    Check(oml == 0u && omh == 0x00080CFFu,
          "task-start reset overwrites stale other-mode state");
    const Fast::N64RdpRenderState defaults =
        Fast::n64_derive_rdp_state(oml, omh, false);
    Check(!defaults.prim_depth && defaults.alpha_compare == Fast::N64AlphaCompare::None &&
              !defaults.alpha_compute && !defaults.blend_enable && !defaults.fog &&
              !defaults.texture_edge && !defaults.noise && !defaults.two_cycle &&
              !defaults.alpha_threshold && !defaults.invisible && !defaults.grayscale,
          "task-start state has pixel depth, no alpha compare and no derived effects");

    // Stale prim-depth source from a previous sprite task is cleared;
    // the following G_RM_ZB_OPA_SURF draw uses vertex depth again.
    const uint32_t stale_prim_l = (G_RM_AA_ZB_OPA_SURF | G_RM_AA_ZB_OPA_SURF2) | G_AC_THRESHOLD;
    const Fast::N64RdpRenderState stale =
        Fast::n64_derive_rdp_state(stale_prim_l, 0, false);
    Check(!stale.prim_depth && stale.alpha_threshold,
          "pre-reset state demonstrates stale sprite setup without G_ZS_PRIM");
    const uint32_t sprite_l = G_RM_XLU_SURF | G_RM_XLU_SURF2 | G_ZS_PRIM;
    Check(Fast::n64_derive_rdp_state(sprite_l, 0, false).prim_depth,
          "stale sprite state sets G_ZS_PRIM");
    const uint32_t zbuf_opa_l = G_RM_ZB_OPA_SURF | G_RM_ZB_OPA_SURF2;
    const Fast::N64RdpRenderState leaked =
        Fast::n64_derive_rdp_state(zbuf_opa_l | (sprite_l & G_ZS_PRIM), 0, false);
    Check(leaked.prim_depth,
          "without task reset, G_ZS_PRIM leaks into the next task's vertex-depth draw");
    uint32_t task_l = sprite_l;
    uint32_t task_h = 0;
    Fast::n64_apply_task_start_defaults(task_l, task_h);
    task_l |= zbuf_opa_l; // display list sets only render mode, not depth source
    Check(!Fast::n64_derive_rdp_state(task_l, task_h, false).prim_depth,
          "after task reset, render-mode-only setup uses pixel depth");

    // N64 section 12.7.6 viewport Z mapping: screenZ = 32*((z/w)*vscale2 + vtrans2).
    Check(Fast::N64_RDP_VIEWPORT_Z_DEFAULT_SCALE == 0x1FF &&
              Fast::N64_RDP_VIEWPORT_Z_DEFAULT_TRANS == 0x1FF,
          "standard libultra viewport Z values are 0x1FF/0x1FF (constructor fallback)");
    const float w_neg = Fast::n64_viewport_window_z(-1.0f, 511, 511);
    const float w_zero = Fast::n64_viewport_window_z(0.0f, 511, 511);
    const float w_pos = Fast::n64_viewport_window_z(1.0f, 511, 511);
    Check(Approx(w_neg, 0.0f), "viewport Z maps ndc -1 to window 0");
    Check(Approx(w_zero, 511.0f / 1024.0f), "viewport Z maps ndc 0 to 511/1024");
    Check(Approx(w_pos, 1022.0f / 1024.0f),
          "viewport Z maps ndc +1 to 1022/1024 (0x7FC0/32768), below 1.0");
    Check(w_pos < 1.0f,
          "far vertex depth stays strictly below the 1.0 depth clear");

    // Clip-space conversion preserves the N64 window depth for both backend
    // clip-depth conventions.
    for (float ndc : { -1.0f, -0.5f, 0.0f, 0.5f, 1.0f }) {
        for (float w : { 0.25f, 1.0f, 8.0f }) {
            const float clip_z = ndc * w;
            const float expected = Fast::n64_viewport_window_z(ndc, 511, 511);
            const float z_gl =
                Fast::n64_viewport_clip_z(clip_z, w, 511, 511, false);
            const float z_01 =
                Fast::n64_viewport_clip_z(clip_z, w, 511, 511, true);
            Check(Approx((z_gl / w + 1.0f) * 0.5f, expected),
                  "[-1,1] backend clip Z reproduces N64 window depth");
            Check(Approx(z_01 / w, expected),
                  "[0,1] backend clip Z reproduces N64 window depth");
        }
    }
    // Zero w must not produce NaN/inf on either backend.
    const float z_zero_w = Fast::n64_viewport_clip_z(1.0f, 0.0f, 511, 511, false);
    Check(std::isfinite(z_zero_w), "zero w clip Z conversion stays finite");
    const float z_zero_w_01 = Fast::n64_viewport_clip_z(1.0f, 0.0f, 511, 511, true);
    Check(std::isfinite(z_zero_w_01), "zero w [0,1] clip Z conversion stays finite");

    // Tiny nonzero w must not overflow through an intermediate division.
    const float z_tiny_w_gl =
        Fast::n64_viewport_clip_z(1.0f, 1.0e-40f, 511, 511, false);
    const float z_tiny_w_01 =
        Fast::n64_viewport_clip_z(1.0f, 1.0e-40f, 511, 511, true);
    Check(std::isfinite(z_tiny_w_gl) && std::isfinite(z_tiny_w_01),
          "tiny nonzero w clip Z conversion stays finite");

    // Negative w keeps the same N64 window-depth relationship.
    for (float ndc : { -1.0f, 0.0f, 0.5f }) {
        for (float w : { -0.25f, -1.0f, -8.0f }) {
            const float clip_z = ndc * w;
            const float expected = Fast::n64_viewport_window_z(ndc, 511, 511);
            const float z_gl =
                Fast::n64_viewport_clip_z(clip_z, w, 511, 511, false);
            const float z_01 =
                Fast::n64_viewport_clip_z(clip_z, w, 511, 511, true);
            Check(Approx((z_gl / w + 1.0f) * 0.5f, expected),
                  "negative w [-1,1] clip Z reproduces N64 window depth");
            Check(Approx(z_01 / w, expected),
                  "negative w [0,1] clip Z reproduces N64 window depth");
        }
    }

    // Non-default viewport Z parameters are honored.
    Check(Approx(Fast::n64_viewport_window_z(0.0f, 256, 512), 0.5f),
          "non-default viewport Z translate maps ndc 0 to 0.5");
    Check(Approx(Fast::n64_viewport_window_z(1.0f, 256, 512), 0.75f),
          "non-default viewport Z scale maps ndc 1 to 0.75");

    // Screen-space rectangles (including Sprite2D-expanded TEXRECTs) keep
    // legacy near depth and ignore the viewport Z parameters.
    const float rect_gl =
        Fast::n64_vertex_clip_z(true, -1.0f, 1.0f, 511, 511, false);
    const float rect_01 =
        Fast::n64_vertex_clip_z(true, -1.0f, 1.0f, 511, 511, true);
    Check(Approx(rect_gl, -1.0f) && Approx(rect_01, 0.0f),
          "rect vertices keep legacy near depth on both backends");
    Check(Approx(Fast::n64_vertex_clip_z(true, -1.0f, 1.0f, 256, 512, false), -1.0f) &&
              Approx(Fast::n64_vertex_clip_z(true, -1.0f, 1.0f, 256, 512, true), 0.0f),
          "rect vertices ignore viewport Z scale/translate");
    const float tri_gl =
        Fast::n64_vertex_clip_z(false, 0.0f, 1.0f, 511, 511, false);
    const float tri_01 =
        Fast::n64_vertex_clip_z(false, 0.0f, 1.0f, 511, 511, true);
    Check(Approx((tri_gl + 1.0f) * 0.5f, 511.0f / 1024.0f) &&
              Approx(tri_01, 511.0f / 1024.0f),
          "non-rect vertices use the N64 viewport Z mapping");

    // Sample prim depth 0xFDE8 (32232/32768): the N64 viewport mapping shifts
    // the depth crossing relative to the pre-fix direct clip-z/w mapping.
    const float prim_sample = Fast::n64_prim_depth_to_clip(0xFDE8);
    const float crossing_ndc = (prim_sample * 1024.0f - 511.0f) / 511.0f;
    Check(Fast::n64_viewport_window_z(crossing_ndc - 0.001f, 511, 511) < prim_sample &&
              Fast::n64_viewport_window_z(crossing_ndc + 0.001f, 511, 511) > prim_sample,
          "sample prim-depth crossing occurs at the N64 viewport-mapped NDC");
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: %s <shader-root>\n", argv[0]);
        return 2;
    }
    const std::string shader_root = argv[1];

    // 1. Prim-depth mapping: N64 15-bit far depth must stay strictly below the
    // 1.0 clear depth used by the deko3d/OpenGL depth clear.
    const float far_depth = Fast::n64_prim_depth_to_clip(0x7FFF);
    Check(Approx(far_depth, 32767.0f / 32768.0f),
          "far prim depth is 32767/32768");
    Check(far_depth < 1.0f,
          "far prim depth passes strict-less test against clear depth 1.0");
    Check(Approx(Fast::n64_prim_depth_to_clip(0xFFFF), far_depth),
          "prim depth masks to 15 bits before normalization");
    Check(Approx(Fast::n64_prim_depth_to_clip(0), 0.0f),
          "near prim depth normalizes to 0");
    Check(Approx(Fast::n64_prim_depth_to_clip(0xFDE8), 32232.0f / 32768.0f),
          "sample prim depth 0xFDE8 normalizes in [0,1)");
    Check(Fast::n64_prim_depth_to_clip(0x7DE8) <
              Fast::n64_prim_depth_to_clip(0x7FFF),
          "intermediate prim depth is nearer than far prim depth");

    // 2. Alpha compare is independent of blending and thresholds against
    // blend_color.a (0..255), passing alpha >= threshold.
    Check(Approx(Fast::n64_alpha_threshold_from_blend_color(0), 0.0f),
          "blend alpha 0 -> threshold 0");
    Check(Approx(Fast::n64_alpha_threshold_from_blend_color(2), 2.0f / 255.0f),
          "blend alpha 2 -> threshold 2/255");
    Check(Approx(Fast::n64_alpha_threshold_from_blend_color(255), 1.0f),
          "blend alpha 255 -> threshold 1");
    Check(Approx(Fast::n64_alpha_threshold_from_blend_color(128), 128.0f / 255.0f),
          "blend alpha 128 -> threshold 128/255");
    Check(!Fast::n64_alpha_compare_passes(0.0f, 2),
          "alpha 0 fails threshold 2/255 (nonzero RGB cutout)");
    Check(!Fast::n64_alpha_compare_passes(1.0f / 255.0f, 2),
          "alpha 1/255 fails threshold 2/255");
    Check(Fast::n64_alpha_compare_passes(2.0f / 255.0f, 2),
          "alpha 2/255 passes threshold 2/255");
    Check(Fast::n64_alpha_compare_passes(0.0f, 0),
          "alpha 0 passes threshold 0 (>= semantics)");
    Check(!Fast::n64_alpha_compare_passes(0.0f, 1),
          "alpha 0 fails threshold 1/255");
    Check(Fast::n64_alpha_compare_passes(1.0f / 255.0f, 1),
          "alpha 1/255 passes threshold 1/255");
    Check(!Fast::n64_alpha_compare_passes(127.0f / 255.0f, 128),
          "alpha 127/255 fails threshold 128/255");
    Check(Fast::n64_alpha_compare_passes(128.0f / 255.0f, 128),
          "alpha 128/255 passes threshold 128/255");
    Check(Fast::n64_alpha_compare_passes(129.0f / 255.0f, 128),
          "alpha 129/255 passes threshold 128/255");
    Check(Fast::n64_alpha_compare_passes(0.5f, 0x14),
          "alpha 0.5 passes blend alpha 0x14");
    Check(!Fast::n64_alpha_compare_passes(0.5f, 0x80),
          "alpha 0.5 fails blend alpha 0x80 (128/255)");
    Check(Fast::n64_alpha_compare_passes(1.0f, 2),
          "fully opaque texel passes threshold 2/255");
    Check(Fast::n64_alpha_compare_passes(1.0f, 255),
          "fully opaque texel passes maximum threshold");
    Check(!Fast::n64_alpha_compare_passes(0.0f, 0x14),
          "transparent texel fails blend alpha 0x14");
    Check(Fast::n64_alpha_compare_passes(64.0f / 255.0f, 0x14),
          "intermediate alpha 64/255 passes threshold 0x14");
    Check(!Fast::n64_alpha_compare_passes(64.0f / 255.0f, 0x80),
          "intermediate alpha 64/255 fails threshold 0x80");
    Check(Fast::n64_alpha_compare_passes(192.0f / 255.0f, 0x80),
          "intermediate alpha 192/255 passes threshold 0x80");

    // 3. Option derivation for representative N64 RDP states and regression-matrix cases.
    // G_CYC_1CYCLE is 0 at G_MDSFT_CYCLETYPE; G_CYC_2CYCLE is 1 << 20.
    const uint32_t one_cycle = 0;
    const uint32_t two_cycle = G_CYC_2CYCLE;

    CheckState("TEX_EDGE+AC_THRESHOLD+ZS_PRIM", 0x55307Du, one_cycle, false,
               true, false, false, true, false, false, true, false, true);
    CheckState("OPA_SURF+AC_THRESHOLD", 0x0C084001u, one_cycle, false,
               true, false, false, false, false, false, true, false, false);
    CheckState("OPA_SURF+AC_THRESHOLD+ZS_PRIM", 0x0C084005u, one_cycle, false,
               true, false, false, false, false, false, true, false, true);
    CheckState("2-cycle FOG_SHADE_A+TEX_EDGE2+AC_THRESHOLD", 0xC8113079u,
               two_cycle, false, true, false, true, true, false, true, true,
               false, false);
    CheckState("2-cycle opaque AC_NONE", 0xC8112038u, two_cycle, false,
               false, false, true, false, false, true, false, false, false);
    CheckState("2-cycle opaque AC_THRESHOLD", 0xC8112039u, two_cycle, false,
               true, false, true, false, false, true, true, false, false);
    CheckState("2-cycle XLU AC_NONE", 0xC81049D8u, two_cycle, false,
               true, true, true, false, false, true, false, false, false);
    CheckState("2-cycle XLU AC_THRESHOLD", 0xC81049D9u, two_cycle, false,
               true, true, true, false, false, true, true, false, false);
    CheckState("TEX_EDGE AC_NONE (legacy 0.19 fallback)", 0x553078u, one_cycle,
               false, true, false, false, true, false, false, false, false,
               false);
    const uint32_t tex_edge_threshold_mode =
        G_RM_TEX_EDGE | G_RM_TEX_EDGE2 | G_AC_THRESHOLD;
    CheckState("TEX_EDGE + AC_THRESHOLD (threshold-0 menu strip)", tex_edge_threshold_mode,
               one_cycle, false, true, false, false, true, false, false, true,
               false, false);
    CheckState("AC_DITHER + AC threshold bits", 0x0C084003u, one_cycle, false,
               true, false, false, false, true, false, false, false, false);
    CheckState("CVG_X_ALPHA + XLU blend AC_NONE", G_RM_AA_ZB_XLU_LINE | G_RM_AA_ZB_XLU_LINE2,
               one_cycle, false, true, true, false, false, false, false, false,
               false, false);
    CheckState("invisible blender", 0x03110000u, one_cycle, false,
               true, false, false, false, false, false, false, true, false);
    const Fast::N64RdpRenderState blend_color_fog =
        Fast::n64_derive_rdp_state(0x80000000u, one_cycle, false);
    Check(blend_color_fog.fog && blend_color_fog.blend_color_fog,
          "G_BL_CLR_BL derives fog + blend-color-fog state");
    Check(!blend_color_fog.alpha_compute && !blend_color_fog.blend_enable,
          "blend-color-fog without AC/alpha blend needs no alpha computation");
    CheckState("grayscale flag", 0x0C084001u, one_cycle, true,
               true, false, false, false, false, false, true, false, false);

    // 4. Real SDK shader templates processed by Prism.
    const Fast::N64RdpRenderState prim_edge =
        Fast::n64_derive_rdp_state(0x55307Du, one_cycle, false);
    const Fast::N64RdpRenderState cutout_state =
        Fast::n64_derive_rdp_state(0x0C084001u, one_cycle, false);
    const Fast::N64RdpRenderState tex_edge_only =
        Fast::n64_derive_rdp_state(0x553078u, one_cycle, false);
    const Fast::N64RdpRenderState tex_edge_threshold =
        Fast::n64_derive_rdp_state(tex_edge_threshold_mode, one_cycle, false);
    const Fast::N64RdpRenderState xlu_no_threshold =
        Fast::n64_derive_rdp_state(0xC81049D8u, two_cycle, false);
    const Fast::N64RdpRenderState xlu_threshold =
        Fast::n64_derive_rdp_state(0xC81049D9u, two_cycle, false);
    const Fast::N64RdpRenderState opaque_no_threshold =
        Fast::n64_derive_rdp_state(0xC8112038u, two_cycle, false);

    CheckAllTemplates("cutout_state", shader_root, cutout_state, true);
    CheckAllTemplates("prim_edge", shader_root, prim_edge, true);
    CheckAllTemplates("tex_edge_threshold0", shader_root, tex_edge_threshold, true);
    CheckAllTemplates("xlu_threshold", shader_root, xlu_threshold, true);
    CheckAllTemplates("tex_edge_only", shader_root, tex_edge_only, false);
    CheckAllTemplates("xlu_no_threshold", shader_root, xlu_no_threshold, false);
    CheckAllTemplates("opaque_no_threshold", shader_root, opaque_no_threshold, false);

    // Prim-depth+edge deko3d fragment shader keeps prim depth and exact threshold
    // cutout; legacy TEX_EDGE-only keeps the 0.19 approximation.
    {
        std::string prim_edge_deko;
        Check(ProcessTemplate(TemplatePath(shader_root, Platform::Deko3d),
                              FeaturesFromState(prim_edge), false, &prim_edge_deko),
              "prim_edge deko3d fragment processes");
        Check(Contains(prim_edge_deko, "gl_FragDepth = prim_depth;"),
              "prim_edge fragment writes prim_depth");
        CheckOrderedStore(prim_edge_deko,
                          "if (alpha_compare < alpha_threshold) discard;",
                          "if (texel.a > 0.19) texel.a = 1.0; else discard;",
                          "prim_edge threshold check precedes legacy 0.19 edge cutoff");
        Check(Contains(prim_edge_deko, "in vec4 vInput1;"),
              "prim_edge alpha-compute path carries vec4 alpha input");
        std::string prim_edge_deko_vs;
        Check(ProcessTemplate(TemplatePath(shader_root, Platform::Deko3d),
                              FeaturesFromState(prim_edge), true, &prim_edge_deko_vs),
              "prim_edge deko3d vertex processes");
        Check(Contains(prim_edge_deko_vs, "in vec4 aInput1;"),
              "prim_edge vertex attribute layout uses vec4 for alpha");
    }
    {
        std::string edge_deko;
        Check(ProcessTemplate(TemplatePath(shader_root, Platform::Deko3d),
                              FeaturesFromState(tex_edge_only), false, &edge_deko),
              "TEX_EDGE-only deko3d fragment processes");
        Check(Contains(edge_deko,
                       "if (texel.a > 0.19) texel.a = 1.0; else discard;"),
              "TEX_EDGE-only keeps legacy 0.19 fallback");
        Check(!Contains(edge_deko, "if (alpha_compare < alpha_threshold) discard;"),
              "TEX_EDGE-only has no threshold test");
    }
    {
        std::string opaque_deko;
        Check(ProcessTemplate(TemplatePath(shader_root, Platform::Deko3d),
                              FeaturesFromState(opaque_no_threshold), false,
                              &opaque_deko),
              "AC_NONE opaque fragment processes");
        Check(!Contains(opaque_deko, "if (alpha_compare < alpha_threshold) discard;"),
              "AC_NONE opaque shader has no threshold discard");
        Check(Contains(opaque_deko, "vOutColor = vec4(texel, 1.0);"),
              "AC_NONE opaque shader keeps opaque output path");
    }

    // 5. State transitions and repeated shader selection/cache reuse: the same
    // synthetic option fixture is processed across opaque -> cutout (blend off)
    // -> translucent -> cutout+prim-depth -> translucent+threshold -> cutout
    // again; returning to a state produces byte-identical shader source and no
    // threshold/no-blend state leaks into a different variant.
    {
        const FeatureSet opaque_f = FeaturesFromState(opaque_no_threshold);
        const FeatureSet cutout_f = FeaturesFromState(cutout_state);
        const FeatureSet xlu_f = FeaturesFromState(xlu_no_threshold);
        const FeatureSet prim_edge_f = FeaturesFromState(prim_edge);
        const FeatureSet xlu_threshold_f = FeaturesFromState(xlu_threshold);
        const FeatureSet* sequence[] = {
            &opaque_f, &cutout_f, &xlu_f, &prim_edge_f, &xlu_threshold_f,
            &cutout_f, &opaque_f,
        };
        std::string first_opaque, first_cutout, first_xlu, first_prim_edge;
        std::string last_opaque, last_cutout;
        for (size_t i = 0; i < sizeof(sequence) / sizeof(sequence[0]); ++i) {
            std::string shader;
            Check(ProcessTemplate(TemplatePath(shader_root, Platform::Deko3d),
                                  *sequence[i], false, &shader),
                  "state-transition deko3d fragment processes");
            const bool threshold = Contains(
                shader, "if (alpha_compare < alpha_threshold) discard;");
            const bool texedge = Contains(shader, "if (texel.a > 0.19)");
            if (i == 0) first_opaque = shader;
            if (i == 1) { first_cutout = shader; Check(threshold && !texedge, "cutout transition uses threshold without 0.19"); }
            if (i == 2) { first_xlu = shader; Check(!threshold, "translucent transition has no threshold"); }
            if (i == 3) {
                first_prim_edge = shader;
                Check(threshold && texedge, "prim_edge transition uses threshold + TEX_EDGE cutoff");
                CheckOrderedStore(shader,
                                  "if (alpha_compare < alpha_threshold) discard;",
                                  "if (texel.a > 0.19) texel.a = 1.0; else discard;",
                                  "prim_edge transition threshold precedes edge cutoff");
            }
            if (i == 4) {
                Check(threshold, "translucent threshold transition uses threshold");
                Check(Contains(shader, "in vec4 vInput1;"),
                      "translucent threshold keeps alpha input");
            }
            if (i == 5) {
                last_cutout = shader;
                Check(shader == first_cutout,
                      "returning to cutout reuses identical shader source");
            }
            if (i == 6) {
                last_opaque = shader;
                Check(shader == first_opaque,
                      "returning to opaque reuses identical shader source");
            }
        }
        Check(first_opaque != first_cutout &&
                  first_cutout != first_xlu &&
                  first_xlu != first_prim_edge,
              "opaque/cutout/translucent/prim_edge shader variants stay distinct");
        Check(Contains(first_opaque, "vOutColor = vec4(texel, 1.0);") &&
                  Contains(first_opaque, "in vec3 vInput1;"),
              "opaque state uses vec3 inputs and opaque output");
        Check(Contains(first_cutout, "in vec4 vInput1;"),
              "cutout fragment uses vec4 alpha varying");
        Check(Contains(first_xlu, "in vec4 vInput1;") &&
                  !Contains(first_xlu, "discard"),
              "translucent AC_NONE keeps alpha inputs without threshold discard");
        Check(last_opaque == first_opaque && last_cutout == first_cutout,
              "repeated state selection is deterministic");
        // Vertex attribute layout is also driven by alpha computation: opaque
        // states carry vec3 inputs, cutout/translucent states carry vec4.
        for (const FeatureSet* state : sequence) {
            std::string vs;
            Check(ProcessTemplate(TemplatePath(shader_root, Platform::Deko3d),
                                  *state, true, &vs),
                  "state-transition deko3d vertex processes");
            if (state == &opaque_f) {
                Check(Contains(vs, "in vec3 aInput1;") &&
                          !Contains(vs, "in vec4 aInput1;"),
                      "opaque vertex layout uses vec3 input");
            } else {
                Check(Contains(vs, "in vec4 aInput1;"),
                      "alpha-compute vertex layout uses vec4 input");
            }
        }
    }

    TestTaskStartStateAndViewportDepth();
    TestFirstCycleAlphaPreservation();
    TestWorldCellCombinerInputs(shader_root);
    TestCombinedAlphaSlotSemantics(shader_root);
    TestCombinerOverloadedSlots();
    TestCombinerMaxInputCapacity();
    TestTwoCycleAlphaCompareReference(shader_root);
    TestAlphaDitherRandomThreshold(shader_root);
    TestCoverageDoesNotForceAlphaCompare(shader_root);

    std::printf("RESULT: %s checks=%d failures=%d\n",
                g_failures == 0 ? "PASS" : "FAIL", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}

#endif
