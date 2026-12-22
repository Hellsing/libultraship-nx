#!/usr/bin/env python3
"""Source-contract tests for SDK-owned Fast3D semantics and independence."""

from __future__ import annotations

import pathlib
import re
import unittest

REPO = pathlib.Path(__file__).resolve().parents[2]


def read(rel: str) -> str:
    return (REPO / rel).read_text(encoding="utf-8")


class SdkContractTests(unittest.TestCase):
    def test_n64_rdp_helper_contract(self):
        helper = read("include/fast/n64_rdp.h")
        for needle in ("n64_prim_depth_to_clip", "32768.0f",
                       "n64_alpha_threshold_from_blend_color", "255.0f",
                       "n64_alpha_compare_passes", "n64_derive_rdp_state",
                       "alpha_compute", "blend_enable", "alpha_threshold",
                       "texture_edge", "N64AlphaCompare", "coverage_modulation",
                       "alpha_coverage_select", "aa_coverage"):
            self.assertIn(needle, helper)
        self.assertNotIn("32767.0f", helper)

    def test_fog_and_wide_texrect_helper_contract(self):
        fog = read("include/fast/n64_fog.h")
        for needle in ("n64_fog_factor", "w > 0.0f", "ndc_z", "static_cast<float>(fog_mul)",
                       "255.0f"):
            self.assertIn(needle, fog)
        texrect = read("include/fast/n64_texrect.h")
        for needle in ("N64WideTexRectFields", "n64_sign_extend_24",
                       "n64_decode_wide_texrect", "cmd1_w0 >> 24", "cmd1_w0 & 0xFFFFFFu"):
            self.assertIn(needle, texrect)
        interp = read("src/fast/interpreter.cpp")
        self.assertIn('#include "fast/n64_fog.h"', interp)
        self.assertIn('#include "fast/n64_texrect.h"', interp)
        self.assertIn("n64_fog_factor(z, w, mRsp->fog_mul, mRsp->fog_offset)", interp)
        rdp = read("include/fast/n64_rdp.h")
        for needle in ("n64_scissor_compress_x", "n64_scissor_compress_width"):
            self.assertIn(needle, rdp)
        scissor = interp[interp.index("void Interpreter::GfxDpSetScissor("):]
        scissor = scissor[:scissor.index("\n}\n")]
        self.assertIn("if (mCompressScissorForAspect)", scissor)
        self.assertIn("n64_scissor_compress_x", scissor)
        self.assertIn("n64_scissor_compress_width", scissor)
        gbi = read("include/libultraship/libultra/gbi.h")
        self.assertIn("Gfx *_g1 = _g0 + 1;", gbi)
        self.assertIn("Gfx *_g2 = _g0 + 2;", gbi)
        self.assertNotIn("winv = std::numeric_limits<int16_t>::max()", interp)
        self.assertNotIn("float fog_z = z * winv *", interp)
        handler = interp[interp.index("bool gfx_tex_rect_wide_handler_custom"):]
        handler = handler[:handler.index("\n}\n")]
        self.assertIn("n64_decode_wide_texrect(", handler)
        self.assertNotIn("tile = C1(24, 3);", handler)
        debugger = read("src/libultraship/window/gui/GfxDebuggerWindow.cpp")
        self.assertIn('#include "fast/n64_texrect.h"', debugger)
        wide_case = debugger[debugger.index("case OTR_G_TEXRECT_WIDE:"):]
        wide_case = wide_case[:wide_case.index("break;", wide_case.index("nodeWithText"))]
        self.assertIn("n64_decode_wide_texrect(", wide_case)
        self.assertNotIn("C1(24, 3)", wide_case)

    def test_task_start_default_rdp_state_and_viewport_depth_contract(self):
        # Value and numerical behavior checks for these helpers live in
        # tests/fast/render_semantics_host_test.cpp::TestTaskStartStateAndViewportDepth.
        helper = read("include/fast/n64_rdp.h")
        for needle in ("N64_RDP_TASK_DEFAULT_OTHER_MODE_L",
                       "N64_RDP_TASK_DEFAULT_OTHER_MODE_H",
                       "n64_apply_task_start_defaults",
                       "N64_RDP_VIEWPORT_Z_DEFAULT_SCALE",
                       "N64_RDP_VIEWPORT_Z_DEFAULT_TRANS",
                       "n64_viewport_window_z",
                       "n64_viewport_clip_z",
                       "n64_vertex_clip_z"):
            self.assertIn(needle, helper, f"missing in n64_rdp.h: {needle}")
        helper_fn = helper[helper.index("inline float n64_vertex_clip_z("):]
        helper_fn = helper_fn[:helper_fn.index("\n}\n")]
        self.assertIn("if (is_rect) {", helper_fn)
        self.assertIn("(clip_z + clip_w) / 2.0f", helper_fn)
        self.assertIn("return n64_viewport_clip_z(clip_z, clip_w, vscale_z, vtrans_z, "
                      "z_is_from_0_to_1);", helper_fn)

        interp = read("src/fast/interpreter.cpp")
        constructor = interp.index("Interpreter::Interpreter()")
        constructor_end = interp.index("\n}\n", constructor)
        constructor_body = interp[constructor:constructor_end]
        self.assertIn("mRdp->viewport_z_scale = N64_RDP_VIEWPORT_Z_DEFAULT_SCALE;",
                      constructor_body)
        self.assertIn("mRdp->viewport_z_trans = N64_RDP_VIEWPORT_Z_DEFAULT_TRANS;",
                      constructor_body)
        start = interp.index("void Interpreter::Run(")
        end = interp.index("mGetPixelDepthPending.clear();", start)
        run_prologue = interp[start:end]
        self.assertIn("SpReset();", run_prologue)
        self.assertIn("n64_apply_task_start_defaults(mRdp->other_mode_l, mRdp->other_mode_h);",
                      run_prologue)
        self.assertLess(run_prologue.index("SpReset();"),
                        run_prologue.index("n64_apply_task_start_defaults"))
        viewport = interp.index("void Interpreter::CalcAndSetViewport(")
        viewport_end = interp.index("\n}\n", viewport)
        viewport_body = interp[viewport:viewport_end]
        self.assertIn("mRdp->viewport_z_scale = viewport->vscale[2];", viewport_body)
        self.assertIn("mRdp->viewport_z_trans = viewport->vtrans[2];", viewport_body)
        tri = interp.index("void Interpreter::GfxSpTri1(")
        tri_end = interp.index("mBufVbo[mBufVboLen++] = v_arr[i]->x;", tri)
        tri_body = interp[tri:tri_end]
        clip_call = ("z = n64_vertex_clip_z(is_rect, z, w, mRdp->viewport_z_scale, "
                     "mRdp->viewport_z_trans,")
        self.assertIn(clip_call, tri_body)

    def test_interpreter_contract(self):
        interp = read("src/fast/interpreter.cpp")
        for needle in ("n64_derive_rdp_state", "n64_prim_depth_to_clip",
                       "n64_alpha_threshold_from_blend_color",
                       "SetUseAlpha(flags.blend_enable)", "SHADER_OPT(BLEND_ENABLE)",
                       "flags.alpha_compute", "key.shader_id = 0",
                       "SetAlphaThreshold"):
            self.assertIn(needle, interp)
        handler_start = interp.index("bool gfx_set_prim_depth_handler_rdp")
        handler_end = interp.index("bool gfx_geometry_mode_handler_f3dex2", handler_start)
        handler = interp[handler_start:handler_end]
        self.assertLess(handler.index("gfx->Flush();"),
                        handler.index("gfx->mRdp->prim_depth = depth;"))
        blend_start = interp.index("void Interpreter::GfxDpSetBlendColor(")
        blend_end = interp.index("\n}\n", blend_start)
        blend = interp[blend_start:blend_end]
        self.assertLess(blend.index("Flush();"), blend.index("mRdp->blend_color.r = r;"))

    def test_shader_key_layout_contract(self):
        header = read("include/fast/interpreter.h")
        generation = read("include/fast/combiner_generation.h")
        for needle in ("BLEND_ENABLE", "SHADER_ID_SHIFT = 18", "opt_blend",
                       "ShaderIdUnmask(uint64_t id)"):
            self.assertIn(needle, generation)
        self.assertIn("GenerateColorCombiner", generation)
        self.assertNotIn("PRISM_SHADER", header)
        api = read("include/fast/backends/gfx_rendering_api.h")
        for needle in ("SetAlphaThreshold", "mCurrentAlphaThreshold", "mAlphaThresholdDirty"):
            self.assertIn(needle, api)
        dx = read("src/fast/backends/gfx_direct3d11.cpp")
        metal = read("src/fast/backends/gfx_metal.cpp")
        ogl = read("src/fast/backends/gfx_opengl.cpp")
        deko = read("src/fast/backends/gfx_deko3d.cpp")
        self.assertIn("opt_blend", dx)
        self.assertIn("opt_blend", metal)
        for text in (dx, metal, ogl, deko):
            self.assertIn("SetAlphaThreshold", text)

    def test_combiner_alpha_mux_and_slot_semantics_contract(self):
        header = read("include/fast/combiner_generation.h")
        self.assertIn("SHADER_COMBINED_ALPHA", header)
        generation = read("src/fast/combiner_generation.cpp")
        for needle in ("case G_CCMUX_SHADE_ALPHA:", "SHADER_COMBINED_ALPHA",
                       "nextInputNumber > SHADER_INPUT_7"):
            self.assertIn(needle, generation)
        interp = read("src/fast/interpreter.cpp")
        self.assertIn("case G_CCMUX_SHADE_ALPHA:", interp)
        start = interp.index("case G_CCMUX_SHADE_ALPHA:")
        self.assertIn("v_arr[i]->color.a", interp[start:start + 260])
        backends = {
            "src/fast/backends/gfx_opengl.cpp": "texel.a",
            "src/fast/backends/gfx_direct3d11.cpp": "texel.a",
            "src/fast/backends/gfx_metal_shader.cpp": "texel.w",
        }
        for rel, component in backends.items():
            text = read(rel)
            self.assertIn("case SHADER_COMBINED_ALPHA:", text, rel)
            case_start = text.index("case SHADER_COMBINED_ALPHA:")
            self.assertIn(component, text[case_start:case_start + 400], rel)

    def test_tmem_texture_region_contract(self):
        tmem = read("include/fast/n64_tmem.h")
        for needle in ("n64_tmem_record_load", "n64_tmem_find_covering", "n64_tmem_resolve_tile",
                       "N64TmemLevelLayout", "level_offset_bytes", "n64_plan_rgba16_import",
                       "n64_decode_rgba16_texels", "n64_tmem_level_layout", "generation",
                       "base_word", "span_bytes"):
            self.assertIn(needle, tmem)
        self.assertNotIn("result.payload_region_index = static_cast<int>(legacy_slot);", tmem)
        interp = read("src/fast/interpreter.cpp")
        for needle in ("ResolveTextureSource(tile)", "source.fallback_line_size_bytes",
                       "n64_tmem_record_load(mRdp->tmem_regions", "if (!source.found)",
                       "ImportTextureRgba16(tile, importReplacement, source)"):
            self.assertIn(needle, interp)
        self.assertNotIn("mRdp->loaded_texture[mRdp->texture_tile[tile].tmem_index]", interp)

    def test_tmem_review_followup_contract(self):
        tmem = read("include/fast/n64_tmem.h")
        for needle in ("#include <cmath>", "#include <cstdint>",
                       "N64TmemTriTextureSizes", "n64_tmem_compute_tri_texture_sizes",
                       "N64TmemSourceKey", "n64_tmem_needs_import",
                       "N64TmemViewPlan", "n64_tmem_make_view_plan",
                       "n64_tmem_load_tile_span_bytes", "n64_tmem_image_rect_region",
                       "n64_texture_upload_dimensions_valid", "n64_tmem_resolve_tile_if",
                       "uint64_t generation"):
            self.assertTrue(needle in tmem, f"missing in n64_tmem.h: {needle}")
        self.assertTrue("lookup_region_index" not in tmem, "duplicate lookup_region_index remains")
        self.assertTrue("payload_region_index" not in tmem, "duplicate payload_region_index remains")
        header = read("include/fast/interpreter.h")
        self.assertTrue("struct LoadedTextureView" in header, "missing LoadedTextureView")
        start = header.index("struct ResolvedTextureSource")
        end = header.index("};", start)
        source = header[start:end]
        self.assertTrue("LoadedTextureView texture" in source, "ResolvedTextureSource not scalar view")
        self.assertTrue("LoadedTexture lookup_texture" not in source, "duplicate lookup_texture remains")
        self.assertTrue("LoadedTexture texture" not in source, "ResolvedTextureSource owns shared_ptr copy")
        interp = read("src/fast/interpreter.cpp")
        self.assertTrue("mRdp->loaded_regions[index].addr != nullptr" in interp,
                        "resolver does not skip null-address regions")
        self.assertTrue("if (!imageRegion.valid || loadtex.addr == nullptr)" in interp,
                        "ImageRectangle does not validate payload before recording")
        self.assertTrue("loadtex.tex_flags = 0;" in interp, "ImageRectangle does not clear stale flags")
        self.assertGreaterEqual(interp.count("!n64_texture_upload_dimensions_valid("), 8,
                                "importers lack upload dimension guards")

    def test_tmem_geometry_cache_contract(self):
        tmem = read("include/fast/n64_tmem.h")
        for needle in ("n64_tmem_level_axis_extent", "n64_tmem_level_layout",
                       "tile.uls, tile.ult, tile.lrs, tile.lrt",
                       "result.layout.height = rows",
                       "n64_tmem_format_bits",
                       "layout.row_bytes = tile.line_size_bytes",
                       "N64ImportDimensionParams", "n64_plan_import_dimensions"):
            self.assertIn(needle, tmem)
        cache = read("include/fast/texture_cache.h")
        for needle in ("uint32_t layout_width", "uint32_t layout_height",
                       "uint32_t layout_row_bytes", "uint32_t import_width",
                       "uint32_t import_height", "MakeTextureCacheKeyForLayout",
                       "interiorLevel ? layoutWidth : 0u",
                       "interiorLevel ? layoutHeight : 0u",
                       "interiorLevel ? layoutRowBytes : 0u",
                       "importWidth, importHeight"):
            self.assertIn(needle, cache)
        interp = read("src/fast/interpreter.cpp")
        start = interp.find("MakeTextureCacheKeyForLayout(")
        self.assertNotEqual(start, -1, "missing MakeTextureCacheKeyForLayout call")
        end = interp.find("importDims.height);", start)
        self.assertNotEqual(end, -1, "missing cache-key import-dimension argument tail")
        block = " ".join(interp[start:end + len("importDims.height);")].split())
        self.assertIn(
            "source.interior_level, source.key.layout_width, "
            "source.key.layout_height, source.key.layout_row_bytes, "
            "importDims.width, importDims.height)",
            block)
        self.assertIn("static N64TmemImportDimensions PlanImportDimensionsForTile(", interp)
        self.assertIn("n64_plan_import_dimensions(", interp)

    def test_tmem_import_trim_parity_contract(self):
        tmem = read("include/fast/n64_tmem.h")
        for needle in ("N64TmemImportDimensions", "N64ImportDimensionParams",
                       "n64_tmem_trim_import_dimensions", "n64_plan_import_dimensions"):
            self.assertTrue(needle in tmem, f"missing in n64_tmem.h: {needle}")
        plan_start = tmem.index("inline N64Rgba16ImportPlan n64_plan_rgba16_import(")
        plan_end = tmem.index("\n}\n", plan_start)
        self.assertTrue("n64_plan_import_dimensions(" in tmem[plan_start:plan_end],
                        "RGBA16 import plan does not use shared import dimension planner")
        interp = read("src/fast/interpreter.cpp")
        for fn in ("ImportTextureRgba32", "ImportTextureIA4", "ImportTextureIA8",
                   "ImportTextureIA16", "ImportTextureI4", "ImportTextureI8",
                   "ImportTextureCi4", "ImportTextureCi8"):
            start = interp.index(f"void Interpreter::{fn}(")
            end = interp.index("\n}\n", start)
            body = interp[start:end]
            self.assertTrue("PlanImportDimensionsForTile(" in body,
                            f"{fn} does not use shared import dimension planner")
            self.assertTrue("width = dims.width;" in body and "height = dims.height;" in body,
                            f"{fn} does not assign planned dimensions")

    def test_templates_use_captured_alpha_for_dynamic_threshold(self):
        expected = {
            "src/fast/shaders/deko3d/default.shader.glsl":
                "if (alpha_compare < alpha_threshold) discard;",
            "src/fast/shaders/opengl/default.shader.glsl":
                "if (alpha_compare < alpha_threshold) discard;",
            "src/fast/shaders/directx/default.shader.hlsl":
                "if (alpha_compare < alpha_threshold) discard;",
            "src/fast/shaders/metal/default.shader.metal":
                "if (alpha_compare < drawUniforms.alpha_threshold) discard_fragment();",
        }
        for rel, needle in expected.items():
            text = read(rel)
            self.assertIn("float alpha_compare = 0.0;", text, rel)
            self.assertIn("alpha_compare = texel.", text, rel)
            self.assertIn("alpha_compare = WRAP(alpha_compare, -0.51, 1.51);", text, rel)
            self.assertIn("alpha_compare = clamp(alpha_compare, 0.0, 1.0);", text, rel)
            self.assertIn(needle, text, rel)
            self.assertNotIn("if (texel.a < alpha_threshold) discard;", text, rel)
            self.assertNotIn("if (texel.w < drawUniforms.alpha_threshold) discard_fragment();", text, rel)
            self.assertNotIn("8.0 / 256.0", text, rel)
            self.assertIn("0.19", text, rel)
            self.assertLess(text.index("alpha_compare = texel."),
                            text.index("alpha_compare = WRAP("))
            self.assertLess(text.index("alpha_compare = WRAP("),
                            text.index("alpha_compare <"))
            self.assertLess(text.index("alpha_compare <"),
                            text.index("> 0.19"))

    def test_alpha_dither_uses_random_threshold_discard(self):
        expected = {
            "src/fast/shaders/deko3d/default.shader.glsl":
                ("gl_FragCoord.xy * noise_scale", "float(frame_count)", "discard;"),
            "src/fast/shaders/opengl/default.shader.glsl":
                ("gl_FragCoord.xy * noise_scale", "float(frame_count)", "discard;"),
            "src/fast/shaders/directx/default.shader.hlsl":
                ("screenSpace.xy * noise_scale", "noise_frame", "discard;"),
            "src/fast/shaders/metal/default.shader.metal":
                ("in.position.xy * frameUniforms.noiseScale",
                 "float(frameUniforms.frameCount)", "discard_fragment();"),
        }
        for rel, (coord, frame, discard) in expected.items():
            text = read(rel)
            self.assertIn("if (alpha_compare < random(", text, rel)
            self.assertIn(coord, text, rel)
            self.assertIn(frame, text, rel)
            pos = text.index("if (alpha_compare < random(")
            line_end = text.find("\n", pos)
            self.assertGreater(line_end, pos)
            self.assertIn(discard, text[pos:line_end], rel)
            self.assertNotIn("texel.a *=", text, rel)
            self.assertNotIn("texel.w *=", text, rel)
            self.assertNotIn("floor(clamp(random", text, rel)
            self.assertNotIn("round(saturate(random", text, rel)

    def test_opengl_refreshes_frame_and_noise_uniforms_per_draw(self):
        ogl = read("src/fast/backends/gfx_opengl.cpp")
        start = ogl.index("void GfxRenderingAPIOGL::SetPerDrawUniforms()")
        end = ogl.index("\n}\n", start)
        body = ogl[start:end]
        self.assertIn("glUniform1i(mCurrentShaderProgram->frameCountLocation, mFrameCount);", body)
        self.assertIn("glUniform1f(mCurrentShaderProgram->noiseScaleLocation, mCurrentNoiseScale);", body)
        self.assertNotIn("SetUniforms(new_prg);", ogl)

    def test_render_diagnostics_compile_option_defaults_off(self):
        root = read("CMakeLists.txt")
        match = re.search(r"option\(LUS_ENABLE_RENDER_DIAGNOSTICS[^\n]*\)", root)
        self.assertIsNotNone(match)
        self.assertIn(" OFF)", match.group(0))
        fast = read("src/fast/CMakeLists.txt")
        self.assertIn('list(FILTER Source_Files__TopLevel EXCLUDE REGEX "^render_diagnostics\\\\.cpp$")', fast)
        self.assertIn("if(LUS_ENABLE_RENDER_DIAGNOSTICS)", fast)
        self.assertIn("target_compile_definitions(libultraship PUBLIC LUS_ENABLE_RENDER_DIAGNOSTICS=1)", fast)
        header = read("include/fast/render_diagnostics.h")
        self.assertIn("inline void SetRenderDiagnostics", header)
        self.assertIn("inline bool IsRenderDiagChannelEnabled", header)

    def test_sdk_source_contains_no_game_specific_identifiers(self):
        patterns = [re.compile(r"SSSV", re.IGNORECASE), re.compile(r"sssvnx", re.IGNORECASE)]
        roots = ["include", "src", "cmake", "tools", "CMakeLists.txt"]
        hits = []
        for root in roots:
            path = REPO / root
            files = [path] if path.is_file() else sorted(p for p in path.rglob("*") if p.is_file())
            for file in files:
                if file.suffix in (".o", ".a", ".elf", ".png", ".jpg", ".dksh"):
                    continue
                if "__pycache__" in file.parts or file.name.endswith(".pyc"):
                    continue
                try:
                    text = file.read_text(encoding="utf-8")
                except UnicodeDecodeError:
                    continue
                for pattern in patterns:
                    if pattern.search(text):
                        hits.append(f"{file.relative_to(REPO)}: {pattern.pattern}")
        self.assertEqual(hits, [], "SDK must not carry game-specific identifiers")


if __name__ == "__main__":
    unittest.main()
