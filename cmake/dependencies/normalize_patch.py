#!/usr/bin/env python3
"""Write an LF-normalized copy of a source patch for deterministic git apply."""

from __future__ import annotations

import pathlib
import sys


def main(argv: list[str]) -> int:
    if len(argv) != 3:
        print("usage: normalize_patch.py <source-patch> <output-patch>", file=sys.stderr)
        return 2
    source = pathlib.Path(argv[1])
    output = pathlib.Path(argv[2])
    data = source.read_bytes()
    normalized = data.replace(b"\r\n", b"\n").replace(b"\r", b"\n")
    output.parent.mkdir(parents=True, exist_ok=True)
    output.write_bytes(normalized)
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv))
