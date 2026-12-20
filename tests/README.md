# Tests

All tests in this directory are game-independent: they need no game ROM,
extracted game assets, or game project checkout.

## Host tests

Run from the repository root (Python 3 + WSL/GCC on Windows, native bash/GCC
elsewhere):

```sh
python -m unittest discover -s tests/tools -v
python tests/run_render_diagnostics_test.py
python tests/run_render_semantics_host_test.py
python tests/run_texture_import_host_test.py
python tests/run_texture_cache_host_test.py
python tests/run_config_save_host_test.py
```

* `tests/tools/test_uam_symbol_rename.py` — synthetic nm/readelf fixtures and
  optional real `uam_all.o` verification (`UAM_RENAME_TEST_OBJECT`,
  `UAM_RENAME_TEST_EXPECTED`) for the private symbol/COMDAT rename list.
* `tests/tools/test_uam_isolation_audit.py` — parser/CLI tests with synthetic
  objects, negative controls, and optional real SDK build verification
  (`UAM_AUDIT_BUILD_DIR`).
* `tests/tools/test_git_patch.py` — canonical patch application is idempotent,
  CRLF-normalized to LF additions, and never resets a dirty checkout.
* `tests/tools/test_sdk_contracts.py` - source contracts for Fast3D RDP state
  semantics (alpha compare enum, coverage flags, legacy texture-edge
  approximation), shader-expression backend handling of
  `SHADER_COMBINED_ALPHA` and interpreter `SHADE_ALPHA` input packing, all four
  shader templates (captured cycle-0 alpha compare, random-threshold dither,
  OpenGL per-draw uniforms), diagnostics default-off and inert OFF API, PUBLIC
  option propagation, zero-mask TMEM geometry and interior-layout texture-cache
  key wiring, and no game-specific identifiers in the SDK. Task-start RDP
  defaults (`G_ZS_PIXEL`, alpha-compare/render-mode reset after `SpReset`),
  viewport Z scale/translate fallback and capture, and the shared vertex
  clip-Z selection (`n64_vertex_clip_z`: screen-space/TEXRECT rectangles keep
  legacy near depth; 3D triangles use the N64 viewport mapping) are pinned at
  the source level here and numerically checked by
  `run_render_semantics_host_test.py`.
* `tests/run_render_diagnostics_test.py` - builds the diagnostics unit test
  twice under strict ASan+UBSan (`-fno-sanitize-recover=undefined`): with
  `LUS_ENABLE_RENDER_DIAGNOSTICS=1` (stage/trace
  delivery, channel toggles, 4096-event bounds, thread safety, no-callback
  consumer) and with the option disabled (all hooks compile out, the
  registration API links as inert no-ops, and no diagnostic strings are
  emitted).
* `tests/run_texture_import_host_test.py` - compiles
  `include/fast/n64_tmem.h` and `include/fast/texture_cache.h` under strict
  ASan+UBSan (`-fno-sanitize-recover=undefined`) and checks the synthetic TMEM
  fixtures: a 0xAB8-byte RGBA16 mip chain at TMEM 0, 16x32 I8 at 0x180, 8x16
  I8 at 0x1C0, render tiles at TMEM words
  0/0x100/0x140/0x150/0x154/0x156, and a 32x192 I8 source image whose 16-bit
  2048-texel LoadBlock at source 0x400 fills 4096 bytes at TMEM word 0 with an
  I8 render tile at TMEM word 0x100 (zero-mask and explicit-mask variants).
  It asserts per-region resolution/offset/layout, zero-mask tile geometry from
  explicit coordinates with whole-row clamping (32x128 declared -> 32x64
  addressable, 2048-byte interior view), I8 intensity/alpha decode and UV/tri
  consistency against an independent synthetic reference, explicit-mask and
  32x32 starfield preservation, legitimate 1x1 tiles, HD-scaled and null
  address planning, partial rows/insufficient bytes/unsupported or invalid
  coordinates, overlapping loads/newest-generation priority, source-key and
  interior-layout texture-cache identity (including cache-map separation and
  legacy 7-argument compatibility), RGBA16 stride and decoded mip pixels,
  fallback-slot preservation, bounded-region eviction, all supported format
  layouts, fail-closed empty lookup, and a legacy two-slot negative control.
  A two-load synthetic I4 fixture covers stale shared SL/SH registers wider
  than the tile Line register at TMEM 0xC0..0xF0: the resolver derives a
  16-texel line-stride view with asymmetric odd-row texel checks, source-key
  geometry assertions, 16b/32b format variants, and fail-closed guards for
  lines that cannot hold a whole texel. Import-dimension parity fixtures check
  the portable `n64_plan_import_dimensions` planner across I4, RGBA16/32,
  IA4, CI4/CI8, mask/CLAMP/unclamped/unsupported cases and the exact-base I4
  stale-tile crop (16x256 planned to 16x32, normalized bottom V row 15 versus
  the old mixed-geometry row 120); texture-cache keys include the planned
  import width/height and keep trimmed vs untrimmed uploads as distinct map
  entries. The SDK contract test requires every raw importer (RGBA32,
  IA4/IA8/IA16, I4/I8, Ci4/Ci8) and the RGBA16 plan to use the shared planner.
* `tests/run_config_save_host_test.py` - compiles the real
  `src/ship/config/Config.cpp` against minimal stubs and verifies safe atomic
  config persistence: unique temp/backup siblings never clobber user `.tmp`
  files, existing valid config is backed up/restored on crash or failed-read
  recovery, invalid backups are left untouched, non-regular paths are refused,
  and unrelated settings are preserved on reload.
* `tests/run_texture_cache_host_test.py` - compiles the extracted
  `include/fast/texture_cache.h` core and real RGBA16 decoder helpers under
  strict ASan+UBSan (`-fno-sanitize-recover=undefined`) with synthetic mutable
  buffers. It reproduces stale same-address
  texture reuse across chunked (`G_LOADBLOCK`) and subregion (`G_LOADTILE`)
  cache keys, proves range invalidation evicts every key in
  `[base, base + length)` while preserving adjacent entries, verifies repeated
  A -> B -> A transitions, and covers backward compatibility for exact delete,
  full clear, and fail-closed invalid ranges.
* `tests/run_render_semantics_host_test.py` - builds under strict ASan+UBSan
  (`-fno-sanitize-recover=undefined`) and processes the real SDK shader
  templates with the real Prism processor and the real
  `GenerateColorCombiner`/`gfx_cc_get_features` implementation. It checks
  prim-depth normalization, task-start RDP default state (`other_mode_l/h`
  reset) and N64 viewport window-Z / clip-Z conversion (including a sample
  prim-depth crossing and zero-`w` finiteness), alpha compare/dither/coverage
  state derivation, first-cycle alpha preservation for two-cycle alpha compare,
  captured
  wrapped/clamped cycle-0 alpha and final-cycle output preservation in all four
  templates, random-threshold dither rejection, OpenGL frame/noise uniform
  refresh contract, and template feature selection. Combiner regressions cover
  the two world-cell `SHADE_ALPHA` combiners, slot-aware disambiguation of
  over-loaded mux value 7 (`COMBINED_ALPHA` in C, `NOISE` in A, `K4` in B,
  zero in D), `COMBINED_ALPHA` forcing the alpha texel path, other overloaded
  slots (`SCALE`/`K5`/`ONE`), and a full seven-input mapping. It also runs the
  legacy negative control against the checked-in pre-fix deko3d template
  fixture (`tests/fixtures/legacy_fast3d_shaders/`, copied from upstream commit
  `90af8e5d52e0999048d5a24256c2d242e5a3a4bc`).

Scope limitation: template processing in `render_semantics_host_test.cpp` uses
a constant `HostAppendFormula()` returning `vec4(0.0)`, so template checks
validate state derivation, feature selection, captured alpha logic, and
generated code structure rather than executing GLSL/HLSL/Metal math on a GPU or
compiling the generated shaders. Combiner matrix generation is tested through
the real `GenerateColorCombiner` path independently of the template formula.
Fast3D has no per-pixel coverage buffer; non-blended `CVG_X_ALPHA` keeps the
legacy 0.19 cutout approximation and coverage flags are recorded only.
Two-cycle compare clamps alpha to `[-0.51, 1.51]` while cycle-1 `SHADER_COMBINED`
inputs keep the existing `[-1.01, 1.01]` wrap range.

## Nintendo Switch standalone build and minimal consumer

```sh
cmake -S . -B build/standalone-switch -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE=$PWD/cmake/toolchains/nintendo-switch-devkitpro.cmake \
  -DCMAKE_MODULE_PATH=$PWD/cmake \
  -DLUS_BUILD_TESTS=OFF
cmake --build build/standalone-switch
```

`tests/switch_minimal` is a minimal game-independent executable consumer that
links `libultraship` and calls a public SDK symbol:

```sh
cmake -S tests/switch_minimal -B build/switch-minimal -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE=$PWD/cmake/toolchains/nintendo-switch-devkitpro.cmake \
  -DCMAKE_MODULE_PATH=$PWD/cmake
cmake --build build/switch-minimal
```
