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
```

* `tests/tools/test_uam_symbol_rename.py` — synthetic nm/readelf fixtures and
  optional real `uam_all.o` verification (`UAM_RENAME_TEST_OBJECT`,
  `UAM_RENAME_TEST_EXPECTED`) for the private symbol/COMDAT rename list.
* `tests/tools/test_uam_isolation_audit.py` — parser/CLI tests with synthetic
  objects, negative controls, and optional real SDK build verification
  (`UAM_AUDIT_BUILD_DIR`).
* `tests/tools/test_git_patch.py` — canonical patch application is idempotent,
  CRLF-normalized to LF additions, and never resets a dirty checkout.
* `tests/tools/test_sdk_contracts.py` — source contracts for Fast3D RDP state
  semantics, shader templates, diagnostics default-off, and no game-specific
  identifiers in the SDK.
* `tests/run_render_diagnostics_test.py` — builds the diagnostics unit test
  twice under ASan+UBSan: with `LUS_ENABLE_RENDER_DIAGNOSTICS=1` (stage/trace
  delivery, channel toggles, 4096-event bounds, thread safety, no-callback
  consumer) and with the option disabled (all hooks compile out and no
  diagnostic strings are emitted).
* `tests/run_render_semantics_host_test.py` — processes the real SDK shader
  templates with the real Prism processor and checks prim-depth normalization,
  alpha-threshold derivation and template structure. It also runs the
  `--legacy-pinned`-equivalent negative control against the checked-in pre-fix
  deko3d template fixture (`tests/fixtures/legacy_fast3d_shaders/`, copied from
  upstream commit `90af8e5d52e0999048d5a24256c2d242e5a3a4bc`).

Scope limitation: `render_semantics_host_test.cpp` uses a constant
`HostAppendFormula()` returning `vec4(0.0)`. It validates state derivation and
template feature selection, not real combiner arithmetic or first-cycle alpha
preservation. Combiner-generation tests exercise the real generation path
separately.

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
