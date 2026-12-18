#!/usr/bin/env python3
"""Build and run the SDK render-diagnostics host tests (enabled and disabled)."""

from __future__ import annotations

import argparse
import os
import shlex
import shutil
import subprocess
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parents[1]
TEST_SRC = REPO / "tests" / "fast" / "render_diagnostics_host_test.cpp"
IMPL_SRC = REPO / "src" / "fast" / "render_diagnostics.cpp"
DEFAULT_ROOT = REPO / "build" / "tests" / "render_diagnostics"


def wsl_path(path: Path) -> str:
    resolved = path.resolve()
    text = str(resolved)
    if len(text) < 3 or text[1] != ":":
        return text.replace("\\", "/")
    return "/mnt/" + text[0].lower() + text[2:].replace("\\", "/")


def run_shell(cmd: str) -> int:
    if os.name == "nt":
        proc = subprocess.run(["wsl", "bash", "-lc", cmd],
                              stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                              text=True, errors="replace")
    else:
        proc = subprocess.run(["bash", "-lc", cmd],
                              stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                              text=True, errors="replace")
    if proc.stdout:
        print(proc.stdout, end="")
    return proc.returncode


def main(argv=None) -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--root", default=str(DEFAULT_ROOT))
    args = parser.parse_args(argv)

    root = Path(args.root).resolve()
    root.mkdir(parents=True, exist_ok=True)
    q = shlex.quote
    include = q(wsl_path(REPO / "include"))
    test_src = q(wsl_path(TEST_SRC))
    impl_src = q(wsl_path(IMPL_SRC))
    on_exe = q(wsl_path(root / "render_diagnostics_on"))
    off_exe = q(wsl_path(root / "render_diagnostics_off"))
    common = ("-std=c++20 -O1 -g -fsanitize=address,undefined "
              "-fno-sanitize-recover=undefined -fno-omit-frame-pointer -pthread")

    on_cmd = (
        "set -e; "
        f"g++ {common} -I{include} -DLUS_ENABLE_RENDER_DIAGNOSTICS=1 "
        f"{test_src} {impl_src} -o {on_exe}; "
        f"UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 {on_exe}"
    )
    rc = run_shell(on_cmd)
    if rc != 0:
        print("render diagnostics enabled test FAILED", file=sys.stderr)
        return rc

    off_cmd = (
        "set -e; "
        f"g++ {common} -I{include} {test_src} -o {off_exe}; "
        f"UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 {off_exe}; "
        f"! grep -a -q OFF_MARKER_SHOULD_NOT_APPEAR {off_exe}; "
        f"echo 'OFF_VARIANT: PASS no diagnostic strings emitted'"
    )
    rc = run_shell(off_cmd)
    if rc != 0:
        print("render diagnostics disabled test FAILED", file=sys.stderr)
        return rc
    print("RENDER_DIAGNOSTICS_HOST_TEST: PASS")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
