#!/usr/bin/env python3
"""Build and run the SDK Fast3D render-semantics host regression.

Compiles include/fast/n64_rdp.h and processes the real SDK shader templates
with the real Prism processor under WSL GCC ASan+UBSan. The negative control
uses the checked-in pre-fix deko3d shader fixture and must reproduce the
original defects. No game project checkout, game ROM or extracted assets are used.
"""

from __future__ import annotations

import argparse
import os
import shlex
import shutil
import subprocess
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parents[1]
TEST_SRC = REPO / "tests" / "fast" / "render_semantics_host_test.cpp"
COMBINER_SRC = REPO / "src" / "fast" / "combiner_generation.cpp"
SDK_SHADERS = REPO / "src" / "fast" / "shaders"
LEGACY_SHADERS = REPO / "tests" / "fixtures" / "legacy_fast3d_shaders"
PRISM_URL = "https://github.com/KiritoDv/prism-processor.git"
PRISM_COMMIT = "1de054450e7b3c5f777d2e3dfcb228ad120c329d"
DEFAULT_ROOT = REPO / "build" / "tests" / "render_semantics"


def shell_path(path: Path) -> str:
    resolved = path.resolve()
    text = str(resolved)
    if os.name != "nt":
        return text
    if len(text) < 3 or text[1] != ":":
        return text.replace("\\", "/")
    return "/mnt/" + text[0].lower() + text[2:].replace("\\", "/")


def run_shell(cmd: str) -> int:
    argv = ["wsl", "bash", "-lc", cmd] if os.name == "nt" else ["bash", "-lc", cmd]
    proc = subprocess.run(argv, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                          text=True, errors="replace")
    if proc.stdout:
        print(proc.stdout, end="")
    return proc.returncode


def find_prism(explicit: str | None) -> Path:
    if explicit:
        path = Path(explicit).resolve()
        if (path / "src" / "prism" / "processor.cpp").is_file():
            return path
        raise SystemExit(f"--prism does not look like a prism checkout: {path}")
    env = os.environ.get("PRISM_SRC")
    if env:
        path = Path(env).resolve()
        if (path / "src" / "prism" / "processor.cpp").is_file():
            return path
    candidates = [REPO / "build" / "_deps" / "prism-src"]
    candidates.extend(sorted(REPO.glob("build*/_deps/prism-src")))
    candidates.extend(sorted((REPO / "build").glob("*/_deps/prism-src")))
    for path in candidates:
        if (path / "src" / "prism" / "processor.cpp").is_file():
            return path.resolve()

    cache = (REPO / "build" / "tests" / "deps" / "prism").resolve()
    if not (cache / "src" / "prism" / "processor.cpp").is_file():
        cache.parent.mkdir(parents=True, exist_ok=True)
        if cache.exists():
            shutil.rmtree(cache)
        print(f"cloning prism {PRISM_COMMIT} into {cache}")
        clone = subprocess.run(
            ["git", "clone", "--no-checkout", PRISM_URL, str(cache)],
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
            errors="replace",
        )
        if clone.returncode != 0:
            raise SystemExit(f"failed to clone prism:\n{clone.stdout}")
        checkout = subprocess.run(
            ["git", "-C", str(cache), "checkout", "--detach", PRISM_COMMIT],
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
            errors="replace",
        )
        if checkout.returncode != 0:
            raise SystemExit(f"failed to checkout prism:\n{checkout.stdout}")
    head = subprocess.run(["git", "-C", str(cache), "rev-parse", "HEAD"],
                          capture_output=True, text=True)
    if head.returncode != 0 or head.stdout.strip() != PRISM_COMMIT:
        raise SystemExit(f"cached prism is not at {PRISM_COMMIT}")
    return cache


def clean_dir(path: Path, allowed_parent: Path) -> None:
    if path == allowed_parent or not path.is_relative_to(allowed_parent):
        raise SystemExit("root must be a strict child of build/tests/")
    if path.exists():
        shutil.rmtree(path)
    path.mkdir(parents=True)


def make_spdlog_stub(root: Path) -> Path:
    include = root / "host_include"
    target = include / "spdlog" / "spdlog.h"
    target.parent.mkdir(parents=True, exist_ok=True)
    target.write_text(
        "#pragma once\n"
        "#define SPDLOG_TRACE(...) ((void)0)\n"
        "#define SPDLOG_DEBUG(...) ((void)0)\n"
        "#define SPDLOG_INFO(...) ((void)0)\n"
        "#define SPDLOG_WARN(...) ((void)0)\n"
        "#define SPDLOG_ERROR(...) ((void)0)\n"
        "#define SPDLOG_CRITICAL(...) ((void)0)\n",
        encoding="utf-8", newline="\n")
    return include


def compile_and_run(root: Path, prism: Path, shader_root: Path, legacy: bool) -> int:
    include = make_spdlog_stub(root)
    name = "legacy_control" if legacy else "render_semantics_host_test"
    exe = root / name
    obj_dir = root / "obj"
    obj_dir.mkdir(exist_ok=True)
    invoke_o = obj_dir / "invoke.o"
    flags = "-DLUS_RENDER_SEMANTICS_LEGACY_CONTROL" if legacy else ""
    prism_q = shlex.quote(shell_path(prism))
    sdk_q = shlex.quote(shell_path(REPO))
    test_q = shlex.quote(shell_path(TEST_SRC))
    combiner_q = shlex.quote(shell_path(COMBINER_SRC))
    include_q = shlex.quote(shell_path(include))
    invoke_q = shlex.quote(shell_path(invoke_o))
    exe_q = shlex.quote(shell_path(exe))
    shader_q = shlex.quote(shell_path(shader_root))
    common = (
        f"-std=c++20 -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined "
        f"-fno-omit-frame-pointer "
        f"-I{sdk_q}/include -I{prism_q} -I{prism_q}/src -I{prism_q}/lib "
        f"-I{include_q} {flags}"
    )
    cmd = (
        "set -e; "
        f"gcc -std=c11 -O1 -g -c {prism_q}/src/prism/utils/invoke.c -o {invoke_q}; "
        f"g++ {common} "
        f"{prism_q}/src/prism/processor.cpp {prism_q}/src/prism/ast.cpp "
        f"{prism_q}/src/prism/lexer.cpp {prism_q}/src/prism/utils/gv.cpp "
        f"{test_q} {combiner_q} {invoke_q} -o {exe_q}; "
        f"UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 {exe_q} {shader_q}"
    )
    return run_shell(cmd)


def main(argv=None) -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--prism", default=None)
    parser.add_argument("--root", default=str(DEFAULT_ROOT))
    args = parser.parse_args(argv)

    if not (REPO / "src" / "fast" / "interpreter.cpp").is_file():
        raise SystemExit(f"not in SDK root: {REPO}")
    prism = find_prism(args.prism)
    root = Path(args.root).resolve()
    tests_root = (REPO / "build" / "tests").resolve()
    root.mkdir(parents=True, exist_ok=True)
    normal_root = root / "normal"
    legacy_root = root / "legacy"
    clean_dir(normal_root, tests_root)
    clean_dir(legacy_root, tests_root)

    rc = compile_and_run(normal_root, prism, SDK_SHADERS, legacy=False)
    if rc != 0:
        print("render semantics host test FAILED", file=sys.stderr)
        return rc
    rc = compile_and_run(legacy_root, prism, LEGACY_SHADERS, legacy=True)
    if rc != 0:
        print("render semantics negative control FAILED", file=sys.stderr)
        return rc
    print("RENDER_SEMANTICS_HOST_TEST: PASS")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
