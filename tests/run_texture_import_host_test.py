#!/usr/bin/env python3
"""Build and run the Fast3D TMEM texture-import host regression.

Compiles tests/fast/texture_import_host_test.cpp against the real
include/fast/n64_tmem.h and include/fast/texture_cache.h with GCC under strict
ASan+UBSan (undefined-behavior recovery disabled). Synthetic fixtures only; no
game ROM, extracted assets or game project checkout are used.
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
TEST_SRC = REPO / "tests" / "fast" / "texture_import_host_test.cpp"
DEFAULT_ROOT = REPO / "build" / "tests" / "texture_import"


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


def clean_dir(path: Path, allowed_parent: Path) -> None:
    if path == allowed_parent or not path.is_relative_to(allowed_parent):
        raise SystemExit("root must be a strict child of build/tests/")
    if path.exists():
        shutil.rmtree(path)
    path.mkdir(parents=True)


def main(argv=None) -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--root", default=str(DEFAULT_ROOT))
    args = parser.parse_args(argv)

    if not (REPO / "include" / "fast" / "n64_tmem.h").is_file():
        raise SystemExit(f"not in SDK root: {REPO}")
    root = Path(args.root).resolve()
    tests_root = (REPO / "build" / "tests").resolve()
    root.mkdir(parents=True, exist_ok=True)
    build_root = root / "run"
    clean_dir(build_root, tests_root)

    include_q = shlex.quote(shell_path(REPO / "include"))
    test_q = shlex.quote(shell_path(TEST_SRC))
    exe_q = shlex.quote(shell_path(build_root / "texture_import_host_test"))
    cmd = (
        "set -e; "
        f"g++ -std=c++20 -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined "
        f"-fno-omit-frame-pointer -I{include_q} {test_q} -o {exe_q}; "
        f"UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 {exe_q}"
    )
    rc = run_shell(cmd)
    if rc != 0:
        print("texture import host test FAILED", file=sys.stderr)
        return rc
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
