#!/usr/bin/env python3
"""验证组件资产归属、配置保留、事务登记与失败回滚，全部使用临时前缀。"""

import copy
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import platform
import shutil
import sqlite3
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

sys.dont_write_bytecode = True
ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts/deploy"))
import component_manager as manager
import process_control as control


class ComponentContractTest(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory(prefix="dcp-components-")
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)
        self.prefix = self.root / "installed"
        self.prefix.mkdir()

    def package(self, component="acoustic_tl", text="v1", registration=None):
        root = self.root / (component + "-" + text)
        root.mkdir()
        assets = {f"plugins/{component}/bin/algorithm": text,
                  "tools/shared.txt": "相同公共资产", "conf/plugins/example.yaml": text,
                  "share/dcp/plugin_schema.sql": (ROOT / "resources/db/plugin_schema.sql").read_text()}
        files = []
        for name, value in assets.items():
            path = root / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(value)
            files.append({"path": name, "sha256": manager.hash_file(path), "mode": 0o644})
        manifest = {"format_version": 1, "component": component,
                    "build": {"system": platform.system(), "arch": platform.machine().lower()}, "files": files}
        if registration: manifest["registration"] = registration
        (root / "package.json").write_text(json.dumps(manifest))
        return root

    def registration(self, digest="a" * 64):
        return {"plugin_id": "test.acoustic", "display_name": "声场测试", "source": "builtin", "adapter": "",
                "version": "1.0", "package_digest": digest}

    def test_upgrade_preserves_config_and_uninstall_retains_other_component_assets(self):
        first = self.package(registration=self.registration())
        manager.install(first, self.prefix)
        config = self.prefix / "conf/plugins/example.yaml"
        config.write_text("用户端点")
        manager.install(self.package("model"), self.prefix)
        manager.install(self.package(text="v2", registration=self.registration()), self.prefix)
        self.assertEqual(config.read_text(), "用户端点")
        self.assertEqual(config.with_suffix(".yaml.new").read_text(), "v2")
        self.assertEqual((self.prefix / "plugins/acoustic_tl/bin/algorithm").read_text(), "v2")
        manager.uninstall("acoustic_tl", self.prefix)
        self.assertFalse((self.prefix / "plugins/acoustic_tl/bin/algorithm").exists())
        self.assertTrue((self.prefix / "plugins/model/bin/algorithm").exists())
        self.assertTrue((self.prefix / "tools/shared.txt").exists())
        self.assertTrue(config.exists())
        self.assertTrue((self.prefix / "db/plugin.db").exists())

    def test_conflicting_release_rolls_back_and_preserves_unrelated_registration(self):
        manager.install(self.package(registration=self.registration()), self.prefix)
        database = self.prefix / "db/plugin.db"
        with sqlite3.connect(database) as connection:
            connection.execute("UPDATE plugin SET enabled=0 WHERE plugin_id='test.acoustic'")
            connection.execute("INSERT INTO plugin VALUES('test.other','其他','builtin','',1)")
        with self.assertRaises(manager.RegistryError):
            manager.install(self.package(text="v2", registration=self.registration("b" * 64)), self.prefix)
        self.assertEqual((self.prefix / "plugins/acoustic_tl/bin/algorithm").read_text(), "v1")
        self.assertFalse((self.prefix / "conf/plugins/example.yaml.new").exists())
        with sqlite3.connect(database) as connection:
            self.assertEqual(connection.execute("SELECT enabled FROM plugin WHERE plugin_id='test.acoustic'").fetchone(), (0,))
            self.assertEqual(connection.execute("SELECT count(*) FROM plugin WHERE plugin_id='test.other'").fetchone(), (1,))
        manifest = manager.manifests(self.prefix)["acoustic_tl"]
        self.assertEqual(manifest["registration"]["package_digest"], "a" * 64)

    def test_copy_failure_restores_replaced_assets_and_manifest(self):
        manager.install(self.package(), self.prefix)
        original = (self.prefix / "manifests/acoustic_tl.json").read_bytes()
        package = self.package(text="v2")
        copy_file = shutil.copy2
        def injected(source, target, **kwargs):
            if Path(source) == package / "tools/shared.txt": raise OSError("注入文件写入失败")
            return copy_file(source, target, **kwargs)
        with mock.patch.object(manager.shutil, "copy2", side_effect=injected):
            with self.assertRaises(OSError): manager.install(package, self.prefix)
        self.assertEqual((self.prefix / "plugins/acoustic_tl/bin/algorithm").read_text(), "v1")
        self.assertEqual((self.prefix / "manifests/acoustic_tl.json").read_bytes(), original)

    def test_uninstall_preserves_locally_modified_asset(self):
        manager.install(self.package(), self.prefix)
        asset = self.prefix / "plugins/acoustic_tl/bin/algorithm"
        asset.write_text("用户替换")
        manager.uninstall("acoustic_tl", self.prefix)
        self.assertEqual(asset.read_text(), "用户替换")

    def test_package_tampering_and_path_escape_fail_before_writes(self):
        root = self.package()
        manifest = json.loads((root / "package.json").read_text())
        (root / "tools/shared.txt").write_text("损坏")
        with self.assertRaises(ValueError): manager.install(root, self.prefix)
        self.assertFalse((self.prefix / "db/plugin.db").exists())
        for name in ("../outside", "/tmp/absolute", "foo/../../escape", "foo\\escape"):
            with self.subTest(name=name), self.assertRaises(ValueError): manager.safe_path(self.prefix, name)
        outside = self.root / "outside"
        outside.mkdir()
        (self.prefix / "plugins").symlink_to(outside, target_is_directory=True)
        with self.assertRaises(ValueError): manager.safe_path(self.prefix, "plugins/model/bin/algorithm")
        self.assertEqual(list(outside.iterdir()), [])

    def test_absolute_package_link_and_wrong_architecture_are_rejected(self):
        root = self.package()
        manifest = json.loads((root / "package.json").read_text())
        path = root / "tools/link"
        path.symlink_to(root / "tools/shared.txt")
        manifest["files"].append({"path": "tools/link", "link": str(root / "tools/shared.txt")})
        (root / "package.json").write_text(json.dumps(manifest))
        with self.assertRaises(ValueError): manager.load_package(root)

        manifest["files"].pop()
        manifest["build"]["arch"] = "wrong-architecture"
        (root / "package.json").write_text(json.dumps(manifest))
        with self.assertRaises(ValueError): manager.load_package(root)

    def test_state_directory_links_fail_before_installing_any_assets(self):
        root = self.package()
        outside = self.root / "outside-state"
        outside.mkdir()
        for name in ("db", "manifests"):
            with self.subTest(name=name):
                link = self.prefix / name
                link.symlink_to(outside, target_is_directory=True)
                try:
                    with self.assertRaises(ValueError):
                        manager.install(root, self.prefix)
                    self.assertFalse((self.prefix / "plugins").exists())
                    self.assertEqual(list(outside.iterdir()), [])
                finally:
                    link.unlink()

    def test_manifest_file_link_is_rejected_without_reading_outside_state(self):
        outside = self.root / "outside.json"
        outside.write_text("{}")
        folder = self.prefix / "manifests"
        folder.mkdir()
        (folder / "acoustic_tl.json").symlink_to(outside)
        with self.assertRaises(ValueError):
            manager.install(self.package(), self.prefix)
        self.assertEqual(outside.read_text(), "{}")
        self.assertFalse((self.prefix / "db").exists())

    def test_lock_file_link_cannot_modify_outside_file(self):
        outside = self.root / "outside-lock"
        outside.write_text("用户锁内容")
        (self.prefix / ".component-install.lock").symlink_to(outside)
        result = subprocess.run([sys.executable, str(ROOT / "scripts/deploy/component_manager.py"),
                                 "install", "--source", str(self.package()), "--prefix", str(self.prefix)],
                                capture_output=True, text=True)
        self.assertNotEqual(result.returncode, 0)
        self.assertEqual(outside.read_text(), "用户锁内容")
        self.assertFalse((self.prefix / "db").exists())

    def test_shared_asset_conflict_and_unmanaged_file_are_rejected(self):
        manager.install(self.package(), self.prefix)
        shared = self.prefix / "tools/shared.txt"
        shared.write_text("已改动的共享资产")
        with self.assertRaises(ValueError): manager.install(self.package("model"), self.prefix)
        self.assertEqual(shared.read_text(), "已改动的共享资产")
        self.assertFalse((self.prefix / "plugins/model/bin/algorithm").exists())

    def test_live_process_blocks_install_and_uninstall(self):
        manager.install(self.package(), self.prefix)
        record = self.prefix / "run/current.pid"
        executable = self.prefix / "plugins/acoustic_tl/bin/algorithm"
        manager.write_json(record, {"pid": os.getpid(), "start_ticks": control.process_stat(os.getpid()),
                                    "executable": str(executable)})
        with self.assertRaises(ValueError): manager.install(self.package(text="v2"), self.prefix)
        with self.assertRaises(ValueError): manager.uninstall("acoustic_tl", self.prefix)
        manager.install(self.package("model"), self.prefix)
        manager.uninstall("model", self.prefix)
        self.assertIsNotNone(control.process_stat(os.getpid()))


if __name__ == "__main__":
    unittest.main()
