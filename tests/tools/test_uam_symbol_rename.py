#!/usr/bin/env python3
"""Host tests for the Switch uam private-symbol rename list generator.

Runs without devkitA64 or a Switch build by using synthetic nm/readelf text
fixtures. Set UAM_RENAME_TEST_OBJECT to a real partial-linked uam_all.o and
UAM_RENAME_TEST_EXPECTED to an expected rename list to additionally verify the
real-object extraction path.
"""

from __future__ import annotations

import importlib.util
import os
import pathlib
import sys
import tempfile
import unittest

TOOL = pathlib.Path(__file__).resolve().parents[2] / "tools" / "uam_symbol_rename.py"


def load_module():
    spec = importlib.util.spec_from_file_location("uam_symbol_rename", TOOL)
    module = importlib.util.module_from_spec(spec)
    assert spec.loader is not None
    spec.loader.exec_module(module)
    return module


NM_FIXTURE = """\
0000000000000000 T global_text
0000000000000010 D global_data
0000000000000020 V weak_v
0000000000000030 W weak_w
0000000000000040 u unique_symbol
0000000000000050 n local_named_group
0000000000000060 t local_text
0000000000000070 b local_bss
0000000000000080 T _ZN3uam4initEb
0000000000000090 T _ZN3uam7compileENS_5StageEPKc
00000000000000a0 T _ZN3uam8shutdownEv
00000000000000b0 T duplicate_symbol
00000000000000c0 T duplicate_symbol
"""

READELF_FIXTURE = """\
There are 4 section headers, starting at offset 0x100:

COMDAT group section [    1] `.group' [_ZN14NvShaderHeader10SetVtgOmapEj] contains 1 sections:
   [Index]    Name
   [    2]    .text._ZN14NvShaderHeader10SetVtgOmapEj

COMDAT group section [    2] `.group' [_ZN21dead_variable_visitorD5Ev] contains 6 sections:
   [Index]    Name
   [    3]    .text._ZN21dead_variable_visitorD5Ev

COMDAT group section [    3] `.group' [_ZN3uam4initEb] contains 1 sections:
   [Index]    Name
   [    4]    .text._ZN3uam4initEb

COMDAT group section [    4] `.group' [global_text] contains 1 sections:
"""

class UamSymbolRenameTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.mod = load_module()

    def test_synthetic_extraction_covers_private_symbols_and_groups(self):
        text = self.mod.build_rename_text(NM_FIXTURE, READELF_FIXTURE)
        lines = text.splitlines()
        expected = sorted([
            "global_text",
            "global_data",
            "weak_v",
            "weak_w",
            "unique_symbol",
            "local_named_group",
            "duplicate_symbol",
            "_ZN14NvShaderHeader10SetVtgOmapEj",
            "_ZN21dead_variable_visitorD5Ev",
        ])
        self.assertEqual(lines, [f"{name} uamp_{name}" for name in expected])
        # Public uam:: API and local lowercase symbols are not renamed.
        self.assertNotIn("_ZN3uam4initEb", text)
        self.assertNotIn("local_text", text)
        self.assertNotIn("local_bss", text)

    def test_groups_only_cover_comdat_lines_and_merge_with_nm_symbols(self):
        groups = self.mod.parse_group_signatures(READELF_FIXTURE)
        self.assertEqual(
            groups,
            [
                "_ZN14NvShaderHeader10SetVtgOmapEj",
                "_ZN21dead_variable_visitorD5Ev",
                "_ZN3uam4initEb",
                "global_text",
            ],
        )
        self.assertEqual(
            self.mod.collect_private_symbols("", READELF_FIXTURE),
            ["_ZN14NvShaderHeader10SetVtgOmapEj", "_ZN21dead_variable_visitorD5Ev", "global_text"],
        )

    def test_negative_control_empty_input_is_rejected(self):
        with self.assertRaises(self.mod.RenameError):
            self.mod.build_rename_text("", "")
        with self.assertRaises(self.mod.RenameError):
            self.mod.build_rename_text(
                "0000000000000000 T _ZN3uam4initEb\n",
                "COMDAT group section [    1] `.group' [_ZN3uam4initEb] contains 1 sections:\n",
            )

    def test_main_writes_lf_output_via_injected_tools(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = pathlib.Path(tmp)
            nm = root / "nm.py"
            readelf = root / "readelf.py"
            nm.write_text(
                "#!/usr/bin/env python3\n"
                "import sys\n"
                "assert sys.argv[1] == '--defined-only'\n"
                f"sys.stdout.write({NM_FIXTURE!r})\n",
                encoding="utf-8",
            )
            readelf.write_text(
                "#!/usr/bin/env python3\n"
                "import sys\n"
                "assert sys.argv[1:3] == ['-W', '--section-groups']\n"
                f"sys.stdout.write({READELF_FIXTURE!r})\n",
                encoding="utf-8",
            )
            obj = root / "uam_all.o"
            obj.write_bytes(b"")
            out = root / "uam_rename.txt"
            # On Windows, use a Python wrapper command via a small .cmd shim;
            # on other hosts the script file is directly executable.
            if os.name == "nt":
                nm_cmd = root / "nm.cmd"
                re_cmd = root / "readelf.cmd"
                nm_cmd.write_text(f'@"{sys.executable}" "{nm}" %*\r\n', encoding="utf-8")
                re_cmd.write_text(f'@"{sys.executable}" "{readelf}" %*\r\n', encoding="utf-8")
                nm_arg, re_arg = str(nm_cmd), str(re_cmd)
            else:
                nm.chmod(0o755)
                readelf.chmod(0o755)
                nm_arg, re_arg = str(nm), str(readelf)
            rc = self.mod.main([
                "--object", str(obj),
                "--output", str(out),
                "--nm", nm_arg,
                "--readelf", re_arg,
            ])
            self.assertEqual(rc, 0)
            data = out.read_bytes()
            self.assertNotIn(b"\r", data)
            self.assertIn(b"global_text uamp_global_text\n", data)

    @unittest.skipUnless(os.environ.get("UAM_RENAME_TEST_OBJECT"),
                         "requires a real partial-linked uam_all.o")
    def test_real_object_matches_expected(self):
        obj = os.environ["UAM_RENAME_TEST_OBJECT"]
        expected_path = os.environ.get("UAM_RENAME_TEST_EXPECTED")
        with tempfile.TemporaryDirectory() as tmp:
            out = pathlib.Path(tmp) / "uam_rename.txt"
            argv = ["--object", obj, "--output", str(out)]
            if not os.environ.get("DEVKITPRO"):
                raise unittest.SkipTest("requires DEVKITPRO for devkitA64 binutils")
            rc = self.mod.main(argv)
            self.assertEqual(rc, 0)
            actual = out.read_bytes()
        if expected_path:
            expected = pathlib.Path(expected_path).read_bytes()
            self.assertEqual(actual, expected)


if __name__ == "__main__":
    unittest.main()
