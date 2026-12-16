#!/usr/bin/env python3
"""Host tests for cmake/dependencies/git-patch.cmake safety properties."""

from __future__ import annotations

import os
import pathlib
import shutil
import subprocess
import sys
import tempfile
import unittest

REPO = pathlib.Path(__file__).resolve().parents[2]
SCRIPT = REPO / "cmake" / "dependencies" / "git-patch.cmake"


def find_cmake() -> str | None:
    candidates = [
        shutil.which("cmake"),
        r"C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe",
        r"C:\Program Files\CMake\bin\cmake.exe",
    ]
    for candidate in candidates:
        if candidate and pathlib.Path(candidate).is_file():
            return candidate
    return None


CMAKE = find_cmake()


class GitPatchTests(unittest.TestCase):
    def setUp(self):
        if CMAKE is None:
            self.skipTest("cmake executable not found")
        self.tmp = tempfile.TemporaryDirectory()
        self.repo = pathlib.Path(self.tmp.name) / "repo"
        self.repo.mkdir()
        self._git("init", "-q")
        self._git("config", "user.email", "test@example.invalid")
        self._git("config", "user.name", "Test")
        self._git("config", "core.autocrlf", "true")
        (self.repo / "file.txt").write_bytes(b"one\ntwo\nthree\n")
        self._git("add", "file.txt")
        self._git("commit", "-q", "-m", "base")
        self.patch = pathlib.Path(self.tmp.name) / "change.patch"
        self.patch.write_bytes(
            b"diff --git a/file.txt b/file.txt\n"
            b"--- a/file.txt\n"
            b"+++ b/file.txt\n"
            b"@@ -1,3 +1,3 @@\n"
            b" one\n"
            b"-two\n"
            b"+TWO\n"
            b" three\n"
        )

    def tearDown(self):
        self.tmp.cleanup()

    def _git(self, *args: str) -> subprocess.CompletedProcess:
        return subprocess.run(["git", "-C", str(self.repo), *args],
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                              text=True, encoding="utf-8", errors="replace")

    def _run_patch(self, patch: pathlib.Path) -> subprocess.CompletedProcess:
        normalized = pathlib.Path(self.tmp.name) / "normalized.patch"
        return subprocess.run(
            [CMAKE, f"-Dpatch_file={patch}",
             f"-Dnormalized_patch_file={normalized}",
             f"-DPython3_EXECUTABLE={sys.executable}",
             f"-Dnormalize_patch_script={REPO / 'cmake' / 'dependencies' / 'normalize_patch.py'}",
             "-P", str(SCRIPT)],
            cwd=str(self.repo),
            stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
            encoding="utf-8", errors="replace",
        )

    def test_apply_is_idempotent_and_crlf_tolerant(self):
        crlf_patch = pathlib.Path(self.tmp.name) / "change-crlf.patch"
        crlf_patch.write_bytes(self.patch.read_bytes().replace(b"\n", b"\r\n"))
        first = self._run_patch(crlf_patch)
        self.assertEqual(first.returncode, 0, first.stdout + first.stderr)
        self.assertEqual((self.repo / "file.txt").read_bytes(), b"one\nTWO\nthree\n")
        second = self._run_patch(crlf_patch)
        self.assertEqual(second.returncode, 0, second.stdout + second.stderr)
        self.assertIn("already applied", second.stdout)
        self.assertEqual((self.repo / "file.txt").read_bytes(), b"one\nTWO\nthree\n")

    def test_conflicting_dirty_tree_is_not_destructively_reset(self):
        (self.repo / "file.txt").write_bytes(b"user change\n")
        (self.repo / "other.txt").write_text("keep me\n", encoding="utf-8")
        proc = self._run_patch(self.patch)
        self.assertNotEqual(proc.returncode, 0, proc.stdout + proc.stderr)
        self.assertEqual((self.repo / "file.txt").read_bytes(), b"user change\n")
        self.assertEqual((self.repo / "other.txt").read_text(encoding="utf-8"), "keep me\n")
        self.assertIn("refusing to reset", proc.stderr)


if __name__ == "__main__":
    unittest.main()
