#!/usr/bin/env python3
"""Audit UAM build objects for private symbol and COMDAT group isolation.

Inspects the real build products of a Nintendo Switch SDK build:

  * uam/uam_all.o   - partial-linked uam private object before renaming
  * uam/uam_local.o - uam_all.o after objcopy --redefine-syms

and optionally a linked ELF/linker map/libEGL archive. Checks:

  * all private defined external symbols and private COMDAT .group signatures
    from uam_all.o are prefixed with uamp_ in uam_local.o;
  * GNU unique symbols (nm type lowercase u) are covered;
  * the public uam:: init/compile/shutdown APIs stay unprefixed;
  * no private group signature collides with linked libEGL members (when
    --map/--libegl are supplied);
  * the UAM DominatorTree vtable destructor slots and Function destructor are
    present in the linked ELF (when --elf is supplied).

Prints ``AUDIT isolation result=PASS|FAIL checks=<n> failures=<m>`` and exits
0 only when every check passes.
"""

from __future__ import annotations

import argparse
import os
import pathlib
import re
import struct
import subprocess
import sys

PUBLIC_PREFIX = "_ZN3uam"
PUBLIC_API = {
    "_ZN3uam4initEb",
    "_ZN3uam7compileENS_5StageEPKc",
    "_ZN3uam8shutdownEv",
}
DOMTREE_VTABLE = "uamp__ZTVN7nv50_ir13DominatorTreeE"
DOMTREE_D1 = "uamp__ZN7nv50_ir13DominatorTreeD1Ev"
DOMTREE_D2 = "uamp__ZN7nv50_ir13DominatorTreeD2Ev"
DOMTREE_D0 = "uamp__ZN7nv50_ir13DominatorTreeD0Ev"
FUNCTION_DTOR = "uamp__ZN7nv50_ir8FunctionD1Ev"
ELF_MAGIC = b"\x7fELF"


def default_devkitpro() -> pathlib.Path:
    candidates = [
        os.environ.get("DEVKITPRO", "").replace("\\", "/"),
        "C:/devkitPro",
        "/opt/devkitpro",
    ]
    for candidate in candidates:
        if not candidate:
            continue
        root = pathlib.Path(candidate)
        if (root / "devkitA64" / "bin").is_dir():
            return root
    return pathlib.Path(candidates[1] if len(candidates) > 1 else ".")


def find_tool(bin_dir: pathlib.Path, name: str, explicit: str = "") -> str:
    if explicit:
        return explicit
    for candidate in (bin_dir / f"{name}.exe", bin_dir / name):
        if candidate.is_file():
            return str(candidate)
    raise FileNotFoundError(f"tool not found under {bin_dir}: {name}")


def run(argv: list[str]) -> str:
    proc = subprocess.run(
        argv,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        encoding="utf-8",
        errors="replace",
    )
    if proc.returncode != 0:
        raise RuntimeError(
            f"command failed ({proc.returncode}): {' '.join(argv)}\n{proc.stderr[-1000:]}"
        )
    return proc.stdout


def parse_nm_defined(text: str) -> list[tuple[str, str, str]]:
    symbols: list[tuple[str, str, str]] = []
    for line in text.splitlines():
        fields = line.split()
        if len(fields) >= 3:
            symbols.append((fields[0], fields[1], fields[2]))
        elif len(fields) == 2:
            symbols.append(("", fields[0], fields[1]))
    return symbols


def is_external_type(symbol_type: str) -> bool:
    if not symbol_type:
        return False
    t = symbol_type[0]
    # GNU nm uses uppercase letters for global definitions and lowercase
    # u/v/w for special global symbols (unique/weak); local signature symbols
    # are handled separately via readelf section groups.
    return t.isupper() or t in ("u", "v", "w")


def parse_group_signatures(text: str) -> list[str]:
    signatures: list[str] = []
    for line in text.splitlines():
        if not line.startswith("COMDAT group section"):
            continue
        m = re.search(r"\.group' \[([^\]]+)\]", line)
        if m is None:
            m = re.search(r"\[([^\]]+)\] contains ", line)
        if m is not None:
            signatures.append(m.group(1))
    return signatures


def parse_elf_addresses(text: str) -> dict[str, int]:
    addresses: dict[str, int] = {}
    for addr, _typ, name in parse_nm_defined(text):
        if addr:
            try:
                addresses[name] = int(addr, 16)
            except ValueError:
                pass
    return addresses


def linked_libegl_members(map_text: str) -> set[str]:
    head = map_text.split("Linker script and memory map", 1)[0]
    return set(re.findall(r"libEGL\.a\(([^)]+)\)", head))


def parse_archive_symbols(text: str, marker: str = "libEGL.a:") -> dict[str, set[str]]:
    members: dict[str, set[str]] = {}
    for line in text.splitlines():
        if marker not in line:
            continue
        _prefix, rest = line.split(marker, 1)
        if ":" not in rest:
            continue
        member, tail = rest.split(":", 1)
        fields = tail.split()
        if len(fields) >= 2:
            members.setdefault(member, set()).add(fields[-1])
    return members


def read_elf_vaddr(data: bytes, vaddr: int, size: int) -> bytes:
    if not data.startswith(ELF_MAGIC) or len(data) < 64:
        raise ValueError("not a 64-bit little-endian ELF")
    if data[4] != 2 or data[5] != 1:
        raise ValueError("only ELF64 little-endian is supported")
    e_shoff = struct.unpack_from("<Q", data, 0x28)[0]
    e_shentsize = struct.unpack_from("<H", data, 0x3A)[0]
    e_shnum = struct.unpack_from("<H", data, 0x3C)[0]
    for index in range(e_shnum):
        off = e_shoff + index * e_shentsize
        (_name, sh_type, _flags, sh_addr, sh_offset, sh_size) = struct.unpack_from(
            "<IIQQQQ", data, off
        )
        if sh_type == 8:  # SHT_NOBITS
            continue
        if sh_addr <= vaddr and vaddr + size <= sh_addr + sh_size:
            file_off = sh_offset + (vaddr - sh_addr)
            return data[file_off:file_off + size]
    raise ValueError(f"virtual address 0x{vaddr:x} is not in a file-backed section")


def sample(items: list[str], limit: int = 4) -> str:
    if not items:
        return "[]"
    shown = ",".join(items[:limit])
    suffix = f",...(+{len(items) - limit})" if len(items) > limit else ""
    return f"[{shown}{suffix}]"


def main(argv: list[str]) -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--build-dir", default="",
                    help="SDK build directory containing uam/uam_all.o and uam/uam_local.o")
    ap.add_argument("--uam-all", default="", help="override uam_all.o path")
    ap.add_argument("--uam-local", default="", help="override uam_local.o path")
    ap.add_argument("--elf", default="", help="optional linked ELF for vtable/destructor checks")
    ap.add_argument("--map", default="", help="optional linker map for libEGL collision checks")
    ap.add_argument("--bin-dir", default="",
                    help="directory holding aarch64-none-elf-{nm,readelf} (default: DEVKITPRO/devkitA64/bin)")
    ap.add_argument("--nm", default="", help="override aarch64-none-elf-nm")
    ap.add_argument("--readelf", default="", help="override aarch64-none-elf-readelf")
    ap.add_argument("--libegl", default="",
                    help="libEGL.a path (default: DEVKITPRO/portlibs/switch/lib/libEGL.a)")
    args = ap.parse_args(argv)

    if args.build_dir:
        build = pathlib.Path(args.build_dir)
        uam_all = pathlib.Path(args.uam_all) if args.uam_all else build / "uam" / "uam_all.o"
        uam_local = pathlib.Path(args.uam_local) if args.uam_local else build / "uam" / "uam_local.o"
    else:
        if not args.uam_all or not args.uam_local:
            ap.error("provide --build-dir or both --uam-all and --uam-local")
        uam_all = pathlib.Path(args.uam_all)
        uam_local = pathlib.Path(args.uam_local)
    elf = pathlib.Path(args.elf) if args.elf else None
    map_file = pathlib.Path(args.map) if args.map else None
    devkitpro = default_devkitpro()
    bin_dir = pathlib.Path(args.bin_dir) if args.bin_dir else devkitpro / "devkitA64" / "bin"
    libegl = pathlib.Path(args.libegl) if args.libegl else (
        devkitpro / "portlibs" / "switch" / "lib" / "libEGL.a"
    )

    checks: list[tuple[str, bool, str]] = []

    def check(name: str, ok: bool, detail: str = "") -> None:
        checks.append((name, bool(ok), detail))

    try:
        required = [uam_all, uam_local]
        if elf is not None:
            required.append(elf)
        if map_file is not None:
            required.append(map_file)
        missing = [str(p) for p in required if not p.is_file()]
        check("build_products_exist", not missing, f"missing={missing}")
        if missing:
            raise RuntimeError(f"required build products missing: {missing}")

        nm = find_tool(bin_dir, "aarch64-none-elf-nm", args.nm)
        readelf = find_tool(bin_dir, "aarch64-none-elf-readelf", args.readelf)

        all_symbols = parse_nm_defined(run([nm, "--defined-only", str(uam_all)]))
        all_external = [(t, n) for _a, t, n in all_symbols if is_external_type(t)]
        public_all = sorted({n for _t, n in all_external if n.startswith(PUBLIC_PREFIX)})
        all_groups = parse_group_signatures(
            run([readelf, "-W", "--section-groups", str(uam_all)])
        )
        private_external = {n for _t, n in all_external
                            if not n.startswith(PUBLIC_PREFIX)}
        private_groups_all = {s for s in all_groups
                              if not s.startswith(PUBLIC_PREFIX)}
        expected_private = private_external | private_groups_all
        unique_symbols = sorted({n for _a, t, n in all_symbols if t == "u"})

        check("public_api_set", set(public_all) == PUBLIC_API,
              f"public={public_all}")
        check("nm_defined_symbols_parsed", len(all_symbols) > 0,
              f"defined_symbols={len(all_symbols)} "
              f"defined_lowercase_u={len(unique_symbols)} {sample(unique_symbols)}")

        local_symbols = parse_nm_defined(run([nm, "--defined-only", str(uam_local)]))
        local_names = {n for _a, _t, n in local_symbols}
        local_external = [(t, n) for _a, t, n in local_symbols if is_external_type(t)]
        local_groups = parse_group_signatures(
            run([readelf, "-W", "--section-groups", str(uam_local)])
        )

        local_external_names = {n for _t, n in local_external}
        missing_public = sorted(n for n in public_all if n not in local_names)
        localized_public = sorted(n for n in public_all if n not in local_external_names)
        renamed_public = sorted(n for n in local_names
                                if n.startswith("uamp_") and n[len("uamp_"):] in public_all)
        check("public_uam_api_preserved",
              not missing_public and not localized_public and not renamed_public,
              f"missing={missing_public} localized={localized_public} "
              f"renamed={renamed_public}")

        unprefixed_external = sorted({
            n for _t, n in local_external
            if not n.startswith("uamp_") and not n.startswith(PUBLIC_PREFIX)
        })
        check("defined_external_isolated", not unprefixed_external,
              f"count={len(unprefixed_external)} {sample(unprefixed_external)}")

        non_uamp_groups = sorted(
            s for s in local_groups
            if not s.startswith("uamp_") and not s.startswith(PUBLIC_PREFIX)
        )
        check("comdat_group_signatures_isolated",
              len(local_groups) > 0 and not non_uamp_groups,
              f"count={len(non_uamp_groups)} total={len(local_groups)} "
              f"{sample(non_uamp_groups)}")

        missing_renamed = sorted(
            n for n in expected_private if f"uamp_{n}" not in local_names
        )
        check("expected_private_symbols_renamed",
              len(expected_private) > 0 and not missing_renamed,
              f"expected={len(expected_private)} missing={len(missing_renamed)} "
              f"{sample(missing_renamed)}")

        missing_unique = sorted(
            n for n in unique_symbols if f"uamp_{n}" not in local_names
        )
        check("gnu_unique_symbols_isolated", not missing_unique,
              f"count={len(unique_symbols)} missing={len(missing_unique)} "
              f"{sample(missing_unique)}")

        if map_file is not None:
            linked_members = linked_libegl_members(
                map_file.read_text(encoding="utf-8", errors="replace")
            )
            check("libegl_archive_present", libegl.is_file(), str(libegl))
            if not libegl.is_file():
                raise RuntimeError(f"libEGL archive missing: {libegl}")
            by_member = parse_archive_symbols(
                run([nm, "-A", "--defined-only", str(libegl)])
            )
            linked_libegl_names: set[str] = set()
            for member in linked_members:
                linked_libegl_names |= by_member.get(member, set())
            collisions = sorted(
                s for s in local_groups
                if not s.startswith("uamp_") and not s.startswith(PUBLIC_PREFIX)
                and s in linked_libegl_names
            )
            check("no_linked_libegl_group_collisions",
                  len(linked_members) > 0 and bool(linked_libegl_names) and not collisions,
                  f"linked_members={len(linked_members)} "
                  f"linked_libegl_symbols={len(linked_libegl_names)} "
                  f"collisions={len(collisions)} {sample(collisions)}")

        if elf is not None:
            elf_data = elf.read_bytes()
            elf_addrs = parse_elf_addresses(run([nm, "--defined-only", str(elf)]))
            vtable = elf_addrs.get(DOMTREE_VTABLE)
            d1_targets = {elf_addrs[n] for n in (DOMTREE_D1, DOMTREE_D2)
                          if n in elf_addrs}
            d0_target = elf_addrs.get(DOMTREE_D0)
            if vtable is None:
                check("domtree_vtable_dtor_slots", False,
                      f"{DOMTREE_VTABLE} missing from ELF")
            else:
                raw = read_elf_vaddr(elf_data, vtable, 32)
                slot_d1, slot_d0 = struct.unpack_from("<QQ", raw, 16)
                ok = (slot_d1 != 0 and slot_d1 in d1_targets
                      and slot_d0 != 0 and d0_target is not None
                      and slot_d0 == d0_target)
                check("domtree_vtable_dtor_slots", ok,
                      f"vtable=0x{vtable:x} slot+0x10=0x{slot_d1:x} "
                      f"expected_d1/d2={[hex(x) for x in sorted(d1_targets)]} "
                      f"slot+0x18=0x{slot_d0:x} "
                      f"expected_d0={hex(d0_target) if d0_target is not None else None}")
            check("uam_function_dtor_present", FUNCTION_DTOR in elf_addrs,
                  f"{FUNCTION_DTOR}={hex(elf_addrs[FUNCTION_DTOR]) if FUNCTION_DTOR in elf_addrs else None}")
    except Exception as exc:  # keep a machine-readable FAIL result on any error
        check("audit_execution", False, str(exc).replace("\n", " ")[:500])

    failures = sum(1 for _n, ok, _d in checks if not ok)
    print(f"AUDIT isolation result={'PASS' if failures == 0 else 'FAIL'} "
          f"checks={len(checks)} failures={failures}")
    for name, ok, detail in checks:
        print(f"{'PASS' if ok else 'FAIL'} {name} {detail}".rstrip())
    return 0 if failures == 0 else 1


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
