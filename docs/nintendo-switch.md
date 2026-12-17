# Nintendo Switch SDK fork

This repository (`Hellsing/libultraship-nx`) is an independent Nintendo Switch
SDK fork of `MintCarasique/libultraship-nx`. It is intended for native N64
source ports on Switch, not for one specific game.

## Lineage and upstream synchronization

| Remote | URL | Role |
|---|---|---|
| `origin` | `https://github.com/Hellsing/libultraship-nx.git` | SDK fork (`switch` branch) |
| `upstream` | `https://github.com/MintCarasique/libultraship-nx.git` | Base upstream (`switch` branch) |

* Development branch: `switch`.
* Upstream base revision before fork commits:
  `90af8e5d52e0999048d5a24256c2d242e5a3a4bc`.
* Upstream history, attribution, copyright notices and licenses are preserved.
* Synchronization strategy: merge or cherry-pick upstream `switch` changes as a
  separate, reviewable step on top of fork commits; do not mix unrelated
  upstream updates into SDK feature/fix commits. Never rewrite published
  history or force-push.

## SDK-owned changes

1. **UAM symbol isolation** (`cmake/dependencies/switch.cmake`,
   `tools/uam_symbol_rename.py`): the partial-linked `uam_all.o` private symbol
   and COMDAT group-signature rename list is generated without a POSIX shell
   pipeline, covering uppercase/GNU unique/weak symbols and COMDAT `.group`
   signatures while preserving the public `uam::` API.
2. **Fast3D render corrections** (`include/fast/n64_rdp.h`,
   `include/fast/n64_tmem.h`, `include/fast/combiner_generation.h`,
   interpreter, backends and four shader templates): 15-bit prim-depth
   normalization by 32768 with state-change
   flushes, independent alpha compute vs GPU blending, dynamic
   `blend_color.a` alpha threshold across deko3d/OpenGL/DX11/Metal, widened
   shader-id encoding, and RDP alpha semantics. Two-cycle combiners retain
   first-cycle alpha; all four fragment templates capture clamped cycle-0 alpha
   as the alpha-compare reference while preserving final-cycle output;
   `G_AC_DITHER` uses random-threshold fragment rejection and the OpenGL
   backend uploads frame/noise uniforms per draw; and `G_AC_*` comparison is
   separate from `CVG_X_ALPHA`, `ALPHA_CVG_SEL`, `AA_EN` and GPU blending.
   Combiner RGB generation resolves over-loaded mux values by slot (for
   example C-slot 7 is `COMBINED_ALPHA`, not A-slot `NOISE`), supports
   `SHADE_ALPHA` inputs in combiner generation and VBO packing, and forces
   alpha computation when `COMBINED_ALPHA` consumes cycle-0 alpha.
   Texture import tracks a bounded table of loaded TMEM regions
   (base word, byte span, load generation), resolves each tile against the
   covering load, maps interior linear-block mip levels by TMEM byte offset
   with mask-derived dimensions/stride, preserves legacy same/other-slot
   fallback payloads, clamps level reads to the loaded span, rejects
   partial-row remainders and invalid/oversized upload dimensions, keeps
   interior-level row sizing authoritative in triangle UV normalization, and
   tracks per-slot source identity so eviction, span shrink and fallback
   changes invalidate previously imported GPU textures.
   Mutable source buffers can be invalidated by byte range through the existing
   `OTR_G_INVALTEXCACHE` opcode (`0x34`): its low 24 bits carry an optional
   range length while `w1` carries the base address, preserving zero-low-bit
   exact-delete/full-clear compatibility and removing every cached key whose
   source address lies in `[base, base + length)` without flushing unrelated
   entries (`gsSPInvalidateTexCacheRange`, host-tested in
   `tests/run_texture_cache_host_test.py`).
   Fast3D still has no per-pixel coverage buffer: non-blended `CVG_X_ALPHA`
   keeps the legacy 0.19 cutout approximation and the coverage flags are
   recorded rather than rendered. Alpha compare uses the existing float
   `WRAP`/`clamp` pipeline; the two-cycle compare reference clamps to
   `[-0.51, 1.51]` while cycle-1 `SHADER_COMBINED` inputs use the existing
   `[-1.01, 1.01]` wrap range, and host tests check generated template
   structure/real combiner matrices rather than GPU shader execution.
3. **Generic renderer diagnostics** (`include/fast/render_diagnostics.h`,
   `src/fast/render_diagnostics.cpp`): compile-time option
   `LUS_ENABLE_RENDER_DIAGNOSTICS` (default `OFF`, propagated `PUBLIC` when
   enabled). When enabled, consumers register optional thread-safe stage/trace
   callbacks; trace messages are bounded to 4096 per channel and stages are
   independent generic renderer steps. The registration API is also available
   as inline inert no-ops in OFF builds. Callbacks are snapshotted under a
   lock and invoked outside it, so clearing callbacks does not wait for an
   already in-flight callback; keep user data alive until emitters quiesce or
   use stateless callbacks. Disabled builds emit no diagnostic symbols or
   strings and compile out diagnostic bookkeeping; no consumer callbacks are
   required.
4. **NintendoSwitch build compatibility** (`cmake/switch_compat.cmake`,
   `cmake/compat/annex_k.h`, `cmake/dependencies/git-patch.cmake`,
   `cmake/dependencies/normalize_patch.py`, `.gitattributes`,
   `cmake/toolchains/nintendo-switch-devkitpro.cmake`,
   `cmake/Platform/NintendoSwitch.cmake`): portlibs/libnx include and link
   roots, POSIX/GNU feature macros, Annex K shims for libzip, Horizon
   `clonefile`/`FICLONERANGE` overrides, safe LF-deterministic canonical patch
   application without destructive resets, `__SWITCH__` guards for `dlfcn`
   users, prism PIC, SDL2/GLAD/nx linkage and a minimal standalone toolchain
   for builds without `switch-pkg-config`.

## Standalone build

Requirements: devkitA64 toolchain and Switch portlibs installed under
`DEVKITPRO` (`deko3d`, `uam`, `switch-sdl2`, `switch-glad`, `switch-zlib`,
`switch-libpng`), CMake >= 3.24, Ninja, Git, Python 3. CMake fetches pinned
third-party sources (ImGui, spdlog, libzip, tinyxml2, nlohmann_json, prism,
monocypher, ThreadPool, stb) with the SDK's canonical patches; no game project
or ROM is needed.

```sh
cmake -S . -B build/standalone-switch -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE=$PWD/cmake/toolchains/nintendo-switch-devkitpro.cmake \
  -DCMAKE_MODULE_PATH=$PWD/cmake \
  -DLUS_BUILD_TESTS=OFF
cmake --build build/standalone-switch
```

Pass `-DCMAKE_MODULE_PATH=$PWD/cmake` so CMake finds the SDK's
minimal `Platform/NintendoSwitch.cmake` (the toolchain also sets the same
cache path). The same command works from
`tests/switch_minimal` to link a game-independent executable consumer.

## Options

| Option | Default | Purpose |
|---|---|---|
| `LUS_ENABLE_RENDER_DIAGNOSTICS` | `OFF` | Compile generic stage/trace hooks; `ON` enables consumer callback registration |
| `LUS_BUILD_TESTS` | `OFF` | Build host googletest suite when supported |
| `LUS_DEKO3D_DEBUG` | `OFF` | Link debug deko3d (`deko3dd`) |
| `ENABLE_SCRIPTING` | `OFF` | TCC scripting (not used on Switch) |
| `INCLUDE_MPQ_SUPPORT` | `OFF` | StormLib MPQ support |

See `tests/README.md` for the standalone host regression commands and scope
limitations.
