#!/usr/bin/env python3
"""固定原核闭包、无偏移补丁和受管构建副本回归。"""

import hashlib
import importlib.util
import json
from pathlib import Path
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
SPEC = importlib.util.spec_from_file_location("prepare_fastaf_source", ROOT / "scripts/build/prepare_fastaf_source.py")
MODULE = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(MODULE)


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


class PrepareFastAfSourceTest(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.base = Path(self.temporary.name)
        (self.base / "snapshot/src").mkdir(parents=True)
        (self.base / "patches").mkdir()
        self.source = self.base / "snapshot/src/Kernel.cpp"
        self.source.write_text("old\n")
        self.patch = self.base / "patches/control.patch"
        self.patch.write_text("--- a/src/Kernel.cpp\n+++ b/src/Kernel.cpp\n@@ -1 +1 @@\n-old\n+new\n")
        self.manifest = self.base / "SourceManifest.json"
        self.output = self.base / "build/source"
        self.update_manifest()

    def tearDown(self):
        self.temporary.cleanup()

    def update_manifest(self):
        self.manifest.write_text(json.dumps({
            "format_version": 1,
            "source": "/不存在的/Global/fastAfModel",
            "snapshot": "snapshot",
            "files": [{"path": "src/Kernel.cpp", "sha256": digest(self.source)}],
            "patches": [{"path": "patches/control.patch", "sha256": digest(self.patch)}],
        }))

    def test_offline_copy_patch_and_idempotence(self):
        first = MODULE.prepare(self.manifest, self.output)
        self.assertEqual((self.output / "src/Kernel.cpp").read_text(), "new\n")
        self.assertEqual(self.source.read_text(), "old\n")
        before = {path: path.stat().st_mtime_ns for path in self.output.rglob("*") if path.is_file()}
        self.assertEqual(MODULE.prepare(self.manifest, self.output), first)
        after = {path: path.stat().st_mtime_ns for path in self.output.rglob("*") if path.is_file()}
        self.assertEqual(before, after)

    def test_real_closed_snapshot_applies(self):
        result = MODULE.prepare(ROOT / "resources/fastaf/SourceManifest.json", self.output)
        self.assertEqual(len(result["files"]), 52)
        self.assertIn("FastAcousticLocal", (self.output / "FastAcoustic.cpp").read_text())
        self.assertNotIn("LocalTLModel.h", (self.output / "FastAcoustic.cpp").read_text())

    def test_missing_extra_and_hash_mismatch(self):
        self.source.unlink()
        with self.assertRaisesRegex(ValueError, "闭包"):
            MODULE.prepare(self.manifest, self.output)
        self.source.write_text("modified\n")
        with self.assertRaisesRegex(ValueError, "SHA256"):
            MODULE.prepare(self.manifest, self.output)
        self.update_manifest()
        (self.base / "snapshot/Extra.h").write_text("extra")
        with self.assertRaisesRegex(ValueError, "闭包"):
            MODULE.prepare(self.manifest, self.output)

    def test_patch_hash_and_context_mismatch(self):
        self.patch.write_text(self.patch.read_text().replace("-old", "-different"))
        with self.assertRaisesRegex(ValueError, "SHA256"):
            MODULE.prepare(self.manifest, self.output)
        self.update_manifest()
        with self.assertRaisesRegex(ValueError, "上下文失配"):
            MODULE.prepare(self.manifest, self.output)
        self.assertFalse(self.output.exists())

    def test_modified_generated_source_is_never_overwritten(self):
        MODULE.prepare(self.manifest, self.output)
        target = self.output / "src/Kernel.cpp"
        target.write_text("user change\n")
        with self.assertRaisesRegex(ValueError, "被修改"):
            MODULE.prepare(self.manifest, self.output)
        self.assertEqual(target.read_text(), "user change\n")

    def test_extra_generated_source_is_rejected(self):
        MODULE.prepare(self.manifest, self.output)
        (self.output / "Extra.cpp").write_text("user change\n")
        with self.assertRaisesRegex(ValueError, "闭包"):
            MODULE.prepare(self.manifest, self.output)

    def test_unmanaged_destination_and_path_escape_are_rejected(self):
        self.output.mkdir(parents=True)
        with self.assertRaisesRegex(ValueError, "非受管"):
            MODULE.prepare(self.manifest, self.output)
        with self.assertRaisesRegex(ValueError, "路径不合法"):
            MODULE.safe_relative("../outside")
        with self.assertRaisesRegex(ValueError, "不得覆盖"):
            MODULE.prepare(self.manifest, self.base / "snapshot")


if __name__ == "__main__":
    unittest.main()
