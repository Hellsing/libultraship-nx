#!/usr/bin/env python3
"""Host tests for the SDK UAM isolation audit CLI.

Uses synthetic nm/readelf tool stubs so it runs without devkitA64 or a Switch
build; set UAM_AUDIT_BUILD_DIR to a real SDK build directory to additionally
run the audit against real objects.
"""

from __future__ import annotations

import importlib.util
import os
import pathlib
import subprocess
import sys
import tempfile
import unittest

REPO = pathlib.Path(__file__).resolve().parents[2]
TOOL = REPO / "tools" / "audit_uam_isolation.py"


def load_module():
    spec = importlib.util.spec_from_file_location("audit_uam_isolation", TOOL)
    module = importlib.util.module_from_spec(spec)
    assert spec.loader is not None
    spec.loader.exec_module(module)
    return module


NM_ALL = """\
0000000000000000 T _ZN3uam4initEb
0000000000000010 T _ZN3uam7compileENS_5StageEPKc
0000000000000020 T _ZN3uam8shutdownEv
0000000000000030 T private_func
0000000000000040 u unique_weak
0000000000000050 d private_data
"""

NM_LOCAL_GOOD = """\
0000000000000000 T _ZN3uam4initEb
0000000000000010 T _ZN3uam7compileENS_5StageEPKc
0000000000000020 T _ZN3uam8shutdownEv
0000000000000030 T uamp_private_func
0000000000000040 u uamp_unique_weak
0000000000000050 d uamp_private_data
0000000000000060 t uamp__ZN21dead_variable_visitorD5Ev
"""

READELF_ALL = """\
COMDAT group section [    1] `.group' [_ZN21dead_variable_visitorD5Ev] contains 1 sections:
COMDAT group section [    2] `.group' [_ZN3uam4initEb] contains 1 sections:
"""

READELF_LOCAL_GOOD = """\
COMDAT group section [    1] `.group' [uamp__ZN21dead_variable_visitorD5Ev] contains 1 sections:
COMDAT group section [    2] `.group' [_ZN3uam4initEb] contains 1 sections:
"""


class UamIsolationAuditTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.mod = load_module()

    def test_parser_helpers(self):
        symbols = self.mod.parse_nm_defined(NM_ALL)
        self.assertEqual(len(symbols), 6)
        self.assertTrue(self.mod.is_external_type("T"))
        self.assertTrue(self.mod.is_external_type("u"))
        self.assertFalse(self.mod.is_external_type("t"))
        self.assertFalse(self.mod.is_external_type(""))
        groups = self.mod.parse_group_signatures(READELF_ALL)
        self.assertEqual(groups, ["_ZN21dead_variable_visitorD5Ev", "_ZN3uam4initEb"])
        self.assertEqual(
            self.mod.linked_libegl_members("libEGL.a(foo.o) x\nLinker script and memory map\nlibEGL.a(bar.o)"),
            {"foo.o"},
        )
        self.assertEqual(
            self.mod.parse_archive_symbols("libEGL.a:foo.o: 000000 T sym_a\nlibEGL.a:foo.o: 000010 T sym_b\n"),
            {"foo.o": {"sym_a", "sym_b"}},
        )

    def _write_stub(self, path: pathlib.Path, body: str) -> pathlib.Path:
        path.write_text(body, encoding="utf-8")
        if os.name == "nt":
            cmd = path.with_suffix(".cmd")
            cmd.write_text(f'@"{sys.executable}" "{path}" %*\r\n', encoding="utf-8")
            return cmd
        path.chmod(0o755)
        return path

    def _run_cli(self, local_nm: str, local_readelf: str):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        root = pathlib.Path(tmp.name)
        all_obj = root / "uam_all.o"
        local_obj = root / "uam_local.o"
        all_obj.write_bytes(b"")
        local_obj.write_bytes(b"")
        nm_script = root / "fake_nm.py"
        readelf_script = root / "fake_readelf.py"
        # Distinguish the object by argv[-1].
        nm_script.write_text(
            "import sys\n"
            "name = sys.argv[-1]\n"
            f"sys.stdout.write({NM_ALL!r} if name.endswith('uam_all.o') else {local_nm!r})\n",
            encoding="utf-8",
        )
        readelf_script.write_text(
            "import sys\n"
            "name = sys.argv[-1]\n"
            f"sys.stdout.write({READELF_ALL!r} if name.endswith('uam_all.o') else {local_readelf!r})\n",
            encoding="utf-8",
        )
        nm_arg = str(self._write_stub(nm_script, nm_script.read_text(encoding="utf-8")))
        readelf_arg = str(self._write_stub(readelf_script, readelf_script.read_text(encoding="utf-8")))
        proc = subprocess.run(
            [sys.executable, str(TOOL), "--uam-all", str(all_obj),
             "--uam-local", str(local_obj), "--nm", nm_arg,
             "--readelf", readelf_arg],
            stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
            encoding="utf-8", errors="replace",
        )
        return proc

    def test_cli_passes_on_isolated_objects(self):
        proc = self._run_cli(NM_LOCAL_GOOD, READELF_LOCAL_GOOD)
        self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr)
        self.assertIn("AUDIT isolation result=PASS", proc.stdout)
        self.assertIn("PASS defined_external_isolated", proc.stdout)
        self.assertIn("PASS comdat_group_signatures_isolated", proc.stdout)

    def test_cli_fails_on_unrenamed_private_symbol_negative_control(self):
        bad = NM_LOCAL_GOOD.replace("T uamp_private_func", "T private_func")
        proc = self._run_cli(bad, READELF_LOCAL_GOOD)
        self.assertNotEqual(proc.returncode, 0, proc.stdout + proc.stderr)
        self.assertIn("AUDIT isolation result=FAIL", proc.stdout)
        self.assertIn("FAIL defined_external_isolated", proc.stdout)

    def test_cli_fails_on_unrenamed_group_negative_control(self):
        bad = READELF_LOCAL_GOOD.replace("[uamp__ZN21dead_variable_visitorD5Ev]",
                                         "[_ZN21dead_variable_visitorD5Ev]")
        proc = self._run_cli(NM_LOCAL_GOOD, bad)
        self.assertNotEqual(proc.returncode, 0, proc.stdout + proc.stderr)
        self.assertIn("FAIL comdat_group_signatures_isolated", proc.stdout)

    def test_cli_fails_when_public_api_renamed_negative_control(self):
        bad = NM_LOCAL_GOOD.replace("T _ZN3uam4initEb", "T uamp__ZN3uam4initEb")
        proc = self._run_cli(bad, READELF_LOCAL_GOOD)
        self.assertNotEqual(proc.returncode, 0, proc.stdout + proc.stderr)
        self.assertIn("FAIL public_uam_api_preserved", proc.stdout)

    @unittest.skipUnless(os.environ.get("UAM_AUDIT_BUILD_DIR"),
                         "requires a real SDK Switch build directory")
    def test_real_sdk_build_objects(self):
        build = os.environ["UAM_AUDIT_BUILD_DIR"]
        proc = subprocess.run(
            [sys.executable, str(TOOL), "--build-dir", build],
            stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
            encoding="utf-8", errors="replace",
        )
        self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr)
        self.assertIn("AUDIT isolation result=PASS", proc.stdout)


if __name__ == "__main__":
    unittest.main()
