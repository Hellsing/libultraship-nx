#!/usr/bin/env python3
"""Build/run host test for the SDK Config atomic-save/backup implementation.

Compiles the actual src/ship/config/Config.cpp with minimal platform stubs
and the cached nlohmann/json header from an existing native build (or the
local build/_deps directory).
"""
from __future__ import annotations

import shlex
import shutil
import subprocess
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parents[1]
ROOT = REPO / "build" / "tests" / "config_save"


def wsl_path(path: Path) -> str:
    text = str(path.resolve())
    if len(text) < 3 or text[1] != ":":
        return text.replace("\\", "/")
    return "/mnt/" + text[0].lower() + text[2:].replace("\\", "/")


def find_json_include() -> Path | None:
    candidates = [
        REPO / "build" / "_deps" / "nlohmann_json-src" / "include",
        REPO / "build" / "tests" / "deps" / "nlohmann_json" / "include",
    ]
    candidates += [p / "include" for p in sorted((REPO / "build").glob("*/_deps/nlohmann_json-src"))]
    # Cached dependency headers from an SSSV native build (out-of-tree).
    sssv_out = REPO.parent.parent / "SSSV" / "out" / "native"
    if sssv_out.is_dir():
        candidates += [p / "include" for p in sorted(sssv_out.glob("build-*/_deps/nlohmann_json-src"))]
    for path in candidates:
        if (path / "nlohmann" / "json.hpp").is_file():
            return path
    return None


def main() -> int:
    json_include = find_json_include()
    if json_include is None:
        print("SKIP: nlohmann/json headers not found")
        return 77
    if ROOT.exists():
        shutil.rmtree(ROOT)
    ROOT.mkdir(parents=True)
    exe = ROOT / "config_save_host_test"
    sources = [
        REPO / "src/ship/config/Config.cpp",
        REPO / "tests/fixtures/config_save_host_test.cpp",
    ]
    includes = [
        REPO / "tests/fixtures/config_host_stubs",
        REPO / "include",
        json_include,
    ]
    cmd = (
        "g++ -std=c++20 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined "
        "-fno-sanitize-recover=undefined "
        + " ".join("-I" + shlex.quote(wsl_path(p)) for p in includes)
        + " " + " ".join(shlex.quote(wsl_path(p)) for p in sources)
        + " -o " + shlex.quote(wsl_path(exe))
        + " && cd " + shlex.quote(wsl_path(ROOT)) + " && " + shlex.quote(wsl_path(exe))
    )
    proc = subprocess.run(["wsl", "bash", "-lc", cmd], capture_output=True, text=True)
    if proc.stdout:
        print(proc.stdout, end="")
    if proc.stderr:
        print(proc.stderr, end="", file=sys.stderr)
    return proc.returncode


if __name__ == "__main__":
    raise SystemExit(main())
