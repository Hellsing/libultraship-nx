#!/usr/bin/env python3
"""Generate the uam private symbol rename list for the Switch build.

uam embeds Mesa's GLSL compiler, and so does switch-mesa's libEGL pulled in by
SDL for the OpenGL fallback. To keep uam's private definitions from colliding
with libEGL members, uam is partially linked into one object and every symbol
it defines except its public ``uam::`` API is prefixed with ``uamp_`` using
``objcopy --redefine-syms``. Renaming (rather than localizing) also renames
COMDAT group signatures so the linker never merges uam's inline functions or
vtables with libEGL's.

The rename list is the sorted union of:

* defined external symbols from ``nm --defined-only`` whose type is an
  uppercase symbol type or one of the GNU special global types
  ``u`` (unique), ``v``/``w`` (weak) and ``n``; and
* private COMDAT group signatures extracted from
  ``readelf -W --section-groups`` (``nm`` does not list every local COMDAT
  signature, which previously omitted destructors and vtables).

Public ``_ZN3uam`` symbols (init/compile/shutdown) and COMDAT groups rooted at
the public API are never renamed.

This script performs the extraction itself rather than relying on a POSIX
shell pipeline, so the SDK builds on hosts without GNU sh/awk/grep.
"""

from __future__ import annotations

import argparse
import os
import re
import subprocess
import sys
from pathlib import Path

PUBLIC_PREFIX = "_ZN3uam"
COMDAT_GROUP_RE = re.compile(r"^COMDAT group section .*?\.group'\s*\[([^\]]+)\]")


class RenameError(RuntimeError):
    pass


def is_renamed_symbol_type(symbol_type: str) -> bool:
    # Matches the original awk filter: a single uppercase type letter, or one
    # of the GNU special global symbol types u/v/w (plus n).
    return bool(symbol_type) and (
        (len(symbol_type) == 1 and symbol_type.isupper()) or symbol_type in ("u", "v", "w", "n")
    )


def parse_nm_defined(text: str) -> list[tuple[str, str, str]]:
    symbols: list[tuple[str, str, str]] = []
    for line in text.splitlines():
        if not line.strip():
            continue
        fields = line.split()
        if len(fields) >= 3:
            symbols.append((fields[0], fields[1], fields[2]))
        elif len(fields) == 2:
            symbols.append(("", fields[0], fields[1]))
    return symbols


def parse_group_signatures(text: str) -> list[str]:
    signatures: list[str] = []
    for line in text.splitlines():
        if not line.startswith("COMDAT group section"):
            continue
        match = COMDAT_GROUP_RE.search(line)
        if match is not None:
            signatures.append(match.group(1))
    return signatures


def collect_private_symbols(nm_text: str, readelf_text: str) -> list[str]:
    names: set[str] = set()
    for _address, symbol_type, name in parse_nm_defined(nm_text):
        if is_renamed_symbol_type(symbol_type):
            names.add(name)
    names.update(parse_group_signatures(readelf_text))
    return sorted(name for name in names if not name.startswith(PUBLIC_PREFIX))


def build_rename_text(nm_text: str, readelf_text: str) -> str:
    symbols = collect_private_symbols(nm_text, readelf_text)
    if not symbols:
        raise RenameError("no private uam symbols found in nm/readelf output")
    return "".join(f"{name} uamp_{name}\n" for name in symbols)


def run_tool(argv: list[str]) -> str:
    proc = subprocess.run(
        argv,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        encoding="utf-8",
        errors="replace",
    )
    if proc.returncode != 0:
        raise RenameError(
            f"command failed ({proc.returncode}): {' '.join(argv)}\n{proc.stderr.strip()[-1000:]}"
        )
    return proc.stdout


def find_tool(explicit: str | None, bin_dir: str | None, name: str) -> str:
    if explicit:
        return explicit
    candidates: list[Path] = []
    if bin_dir:
        candidates.extend([Path(bin_dir) / f"{name}.exe", Path(bin_dir) / name])
    env_dir = os.environ.get("DEVKITPRO")
    if env_dir:
        dkp_bin = Path(env_dir) / "devkitA64" / "bin"
        candidates.extend([dkp_bin / f"{name}.exe", dkp_bin / name])
    for path in candidates:
        if path.is_file():
            return str(path)
    raise RenameError(f"tool not found: {name} (pass --bin-dir or set DEVKITPRO)")


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--object", required=True, help="partial-linked uam_all.o")
    parser.add_argument("--output", required=True, help="rename list for objcopy --redefine-syms")
    parser.add_argument("--nm", default="", help="aarch64-none-elf-nm path")
    parser.add_argument("--readelf", default="", help="aarch64-none-elf-readelf path")
    parser.add_argument("--bin-dir", default="", help="directory containing devkitA64 binutils")
    args = parser.parse_args(argv)

    try:
        nm = find_tool(args.nm or None, args.bin_dir or None, "aarch64-none-elf-nm")
        readelf = find_tool(args.readelf or None, args.bin_dir or None, "aarch64-none-elf-readelf")
        obj = str(Path(args.object).resolve())
        nm_text = run_tool([nm, "--defined-only", obj])
        readelf_text = run_tool([readelf, "-W", "--section-groups", obj])
        text = build_rename_text(nm_text, readelf_text)
        output = Path(args.output)
        output.parent.mkdir(parents=True, exist_ok=True)
        output.write_text(text, encoding="utf-8", newline="\n")
    except (RenameError, OSError) as exc:
        print(f"uam_symbol_rename: ERROR: {exc}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
