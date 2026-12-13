# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later
"""Offline checks for public source preparation; no downloads or hardware."""
import importlib.util
import io
from pathlib import Path
import tarfile
import tempfile
import subprocess
import unittest

ROOT = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location("dependencies", ROOT / "tools/prepare_dependencies.py")
dep = importlib.util.module_from_spec(spec)
spec.loader.exec_module(dep)


class Dependencies(unittest.TestCase):
    def test_released_core_api_is_in_scope(self):
        dep.validate_core_scope({"modem/api/module_api.h": b"", "modem/common/types.hpp": b"",
                                 "modem/m110a/tx.cpp": b"", "modem/m141/rx.cpp": b""})
        for name in ("modem/wale/source.cpp", "modem/m110b/source.cpp", "modem/unreleased/source.cpp"):
            with self.subTest(name=name), self.assertRaises(ValueError):
                dep.validate_core_scope({name: b""})

    def test_identity_is_path_sensitive_and_order_independent(self):
        self.assertEqual(dep.identity({"a": b"1", "b": b"2"}), dep.identity({"b": b"2", "a": b"1"}))
        self.assertNotEqual(dep.identity({"a": b"1"}), dep.identity({"b": b"1"}))

    def test_generated_files_are_rejected(self):
        for name in ("__pycache__/x.pyc", "build/a.txt", "out/cache", "x.obj", "CMakeFiles/cache"):
            with self.subTest(name=name), self.assertRaises(ValueError):
                dep.validate_name(name)

    def test_unsafe_paths_are_rejected(self):
        for name in ("../escape", "/absolute", "a/../../escape", "C:/escape", "a\\b"):
            with self.subTest(name=name), self.assertRaises(ValueError):
                dep.validate_name(name)

    def test_archive_links_are_rejected(self):
        output = io.BytesIO()
        with tarfile.open(fileobj=output, mode="w") as archive:
            member = tarfile.TarInfo("link")
            member.type = tarfile.SYMTYPE
            member.linkname = "outside"
            archive.addfile(member)
        with self.assertRaises(ValueError):
            dep.read_archive(output.getvalue())

    def test_vendor_links_materialize_without_host_symlinks(self):
        output = io.BytesIO()
        with tarfile.open(fileobj=output, mode="w") as archive:
            member = tarfile.TarInfo("AGENTS.md")
            member.size = 4
            archive.addfile(member, io.BytesIO(b"text"))
            link = tarfile.TarInfo("CLAUDE.md")
            link.type = tarfile.SYMTYPE
            link.linkname = "AGENTS.md"
            archive.addfile(link)
        files = dep.read_vendor_archive(output.getvalue())
        self.assertEqual(files, {"AGENTS.md": b"text", "CLAUDE.md": b"text"})

    def test_vendor_escape_missing_and_cyclic_links_fail(self):
        for target in ("../outside", "missing", "link", "/absolute"):
            output = io.BytesIO()
            with tarfile.open(fileobj=output, mode="w") as archive:
                link = tarfile.TarInfo("link")
                link.type = tarfile.SYMTYPE
                link.linkname = target
                archive.addfile(link)
            with self.subTest(target=target), self.assertRaises(ValueError):
                dep.read_vendor_archive(output.getvalue())

    def test_install_reuses_identical_tree_and_rejects_changed_tree(self):
        with tempfile.TemporaryDirectory() as temporary:
            output = Path(temporary) / "dependency"
            files = {"include/a.hpp": b"public source"}
            first = dep.install(files, output)
            self.assertEqual(first, dep.install(files, output))
            (output / "include/a.hpp").write_bytes(b"changed")
            with self.assertRaises(ValueError):
                dep.install(files, output)

    def test_existing_git_output_is_not_mistaken_for_clean_source(self):
        with tempfile.TemporaryDirectory() as temporary:
            output = Path(temporary) / "dependency"
            output.mkdir()
            subprocess.run(["git", "init", "-q", str(output)], check=True)
            (output / "a.hpp").write_bytes(b"original")
            subprocess.run(["git", "-C", str(output), "add", "a.hpp"], check=True)
            subprocess.run(["git", "-C", str(output), "-c", "user.name=Test", "-c",
                            "user.email=test@example.invalid", "commit", "-qm", "fixture"], check=True)
            (output / "a.hpp").write_bytes(b"dirty compiled content")
            self.assertEqual(dep.read_source(output), {"a.hpp": b"original"})
            with self.assertRaises(ValueError):
                dep.install({"a.hpp": b"original"}, output)
            self.assertEqual((output / "a.hpp").read_bytes(), b"dirty compiled content")
            with self.assertRaises(ValueError):
                dep.read_files(output, clean_owned=False)

    def test_plain_source_reads_every_file_and_rejects_cache(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            (root / "COPYING").write_bytes(b"licence")
            self.assertEqual(dep.read_source(root), {"COPYING": b"licence"})
            (root / "cache.pyc").write_bytes(b"bytecode")
            with self.assertRaises(ValueError):
                dep.read_source(root)


if __name__ == "__main__":
    unittest.main()
