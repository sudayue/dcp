#!/usr/bin/env python3
"""验证参考工具拒绝原源/执行副本/程序/数据身份变化，不替代科学回归。"""

import json
from pathlib import Path
import tempfile
import unittest

import RunReference as reference


class ReferenceIdentityTest(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory(prefix="dcp-original-guard-")
        self.addCleanup(self.directory.cleanup)
        self.root = Path(self.directory.name)

    def source_fixture(self):
        original = self.root / "original" / "Value.cpp"
        staged = self.root / "output" / "source" / "Value.cpp"
        original.parent.mkdir()
        staged.parent.mkdir(parents=True)
        original.write_text("原源身份占位\n")
        staged.write_bytes(original.read_bytes())
        output = self.root / "output"
        (output / "SourceManifest.json").write_text(json.dumps({
            "globalDirectory": str(original.parent), "sources": [
                {"path": "Value.cpp", "sha256": reference.digest(original),
                 "adaptedSha256": reference.digest(staged)}]}))
        reference.verify_sources(output)
        return output, original, staged

    def test_original_change_rejected(self):
        output, original, _ = self.source_fixture()
        original.write_text("源已发生变化\n")
        with self.assertRaisesRegex(ValueError, "源码或隔离适配摘要变化"):
            reference.verify_sources(output)

    def test_staged_change_rejected(self):
        output, _, staged = self.source_fixture()
        staged.write_text("未登记适配\n")
        with self.assertRaisesRegex(ValueError, "源码或隔离适配摘要变化"):
            reference.verify_sources(output)

    def test_executable_change_rejected(self):
        output, _, _ = self.source_fixture()
        executable = output / "reference-program"
        executable.write_bytes(b"frozen-program")
        (output / "DriverManifest.json").write_text(json.dumps({
            "sourceManifestSha256": reference.digest(output / "SourceManifest.json"), "adapters": [],
            "privateIncludes": [], "executables": [{"path": str(executable), "sha256": reference.digest(executable)}]}))
        reference.verify_driver(output)
        executable.write_bytes(b"unregistered-program")
        with self.assertRaisesRegex(ValueError, "参考程序已变化"):
            reference.verify_driver(output)

    def test_identical_content_with_changed_file_identity_rejected(self):
        data = self.root / "data"
        data.mkdir()
        path = data / "identity-only.bin"
        path.write_bytes(b"same-content")
        status = path.stat()
        identity = {"path": str(path), "device": status.st_dev, "inode": status.st_ino,
                    "size": status.st_size, "mtimeNs": status.st_mtime_ns, "ctimeNs": status.st_ctime_ns,
                    "sha256": reference.digest(path)}
        (data / "Manifest.json").write_text(json.dumps({"generatedFiles": [
            {"relativePath": path.name, "identity": identity}]}))
        reference.data_identity(data)
        replacement = data / "replacement.bin"
        replacement.write_bytes(path.read_bytes())
        replacement.replace(path)
        with self.assertRaisesRegex(ValueError, "冻结文件身份不同"):
            reference.data_identity(data)


if __name__ == "__main__":
    unittest.main(verbosity=2)
