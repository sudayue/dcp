#!/usr/bin/env python3
"""验证组件资产归属、配置保留、事务登记与失败回滚，全部使用临时前缀。"""

from contextlib import closing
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
import struct
import sys
import tempfile
import tarfile
import unittest
from unittest import mock

sys.dont_write_bytecode = True
ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts/deploy"))
import component_manager as manager
import process_control as control

PACKAGE_SPEC = importlib.util.spec_from_file_location("dcp_package", ROOT / "scripts/build/package.py")
packaging = importlib.util.module_from_spec(PACKAGE_SPEC)
PACKAGE_SPEC.loader.exec_module(packaging)


class ComponentContractTest(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory(prefix="dcp-components-")
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)
        self.prefix = self.root / "installed"
        self.prefix.mkdir()

    def package(self, component="acoustic", text="v1", registration=None):
        root = self.root / (component + "-" + text)
        root.mkdir()
        assets = {f"plugins/{component}/bin/algorithm": text,
                  "tools/shared.txt": "相同公共资产", f"conf/plugins/{component}/example.yaml": text,
                  "share/dcp/plugin_schema.sql": (ROOT / "resources/db/plugin_schema.sql").read_text(),
                  "share/dcp/catalog/plugin_catalogs.json": (ROOT / "config/plugin_catalogs.json").read_text(),
                  "share/dcp/catalog/PROPOGATION.json": (ROOT / "config/PROPOGATION.json").read_text()}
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
        return {"plugin_id": "test.acoustic", "display_name": "声场测试", "adapter": "",
                "version": "1.0", "package_digest": digest}

    def test_install_imports_all_catalog_identities_and_repeat_preserves_unrelated_rows(self):
        manager.install(self.package("model"), self.prefix)
        database = self.prefix / "db/plugin.db"
        with closing(sqlite3.connect(database)) as connection, connection:
            self.assertEqual(connection.execute("PRAGMA user_version").fetchone(), (8,))
            self.assertEqual(connection.execute("SELECT count(*) FROM plugin WHERE adapter='model'").fetchone(), (14,))
            self.assertEqual(connection.execute("SELECT count(*) FROM plugin WHERE plugin_id='model.propogation.1'").fetchone(), (1,))
            columns = {row[1] for row in connection.execute("PRAGMA table_info(plugin)")}
            self.assertNotIn("enabled", columns)
            connection.execute("INSERT INTO plugin VALUES('test.other','用户身份','',NULL,NULL)")
            before = connection.execute("SELECT * FROM plugin_release ORDER BY plugin_id,version").fetchall()
        manager.install(self.package("model", "v2"), self.prefix)
        with closing(sqlite3.connect(database)) as connection:
            self.assertEqual(connection.execute("SELECT count(*) FROM plugin WHERE adapter='model'").fetchone(), (14,))
            self.assertEqual(connection.execute("SELECT display_name FROM plugin WHERE plugin_id='test.other'").fetchone(), ("用户身份",))
            self.assertEqual(connection.execute("SELECT * FROM plugin_release ORDER BY plugin_id,version").fetchall(), before)

    def test_upgrade_retires_legacy_assets_and_preserves_user_state(self):
        old = self.package("acoustic_tl")
        manifest = json.loads((old / "package.json").read_text())
        for entry in manifest["files"]:
            target = self.prefix / entry["path"]
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(old / entry["path"], target)
        manager.write_json(self.prefix / "manifests/acoustic_tl.json", manifest)
        config = self.prefix / "conf/plugins/acoustic_tl/example.yaml"
        config.write_text("用户旧配置")
        user_data = self.prefix / "data/environment.nc"
        user_data.parent.mkdir()
        user_data.write_bytes(b"user-data")
        result = subprocess.run([sys.executable, ROOT / "scripts/deploy/component_manager.py", "uninstall",
                                 "acoustic_tl", "--prefix", self.prefix], capture_output=True, text=True)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertFalse((self.prefix / "plugins/acoustic_tl/bin/algorithm").exists())
        manager.install(self.package("acoustic"), self.prefix)
        self.assertTrue((self.prefix / "plugins/acoustic/bin/algorithm").exists())
        self.assertEqual(config.read_text(), "用户旧配置")
        self.assertEqual(user_data.read_bytes(), b"user-data")

    def test_watchdog_service_renders_nondefault_prefix_with_spaces(self):
        package = self.package("platform")
        name = "systemd/dcp-watchdog.service"
        template = package / name
        template.parent.mkdir()
        shutil.copy2(ROOT / "scripts/deploy/systemd/dcp-watchdog.service", template)
        manifest = json.loads((package / "package.json").read_text())
        manifest["files"].append({"path": name, "sha256": manager.hash_file(template), "mode": 0o644})
        (package / "package.json").write_text(json.dumps(manifest))
        prefix = self.root / "custom installation"
        manager.install(package, prefix)
        rendered = (prefix / name).read_text()
        self.assertIn(f'WorkingDirectory={prefix}', rendered)
        self.assertIn(f'ExecStart="{prefix}/bin/dcp-watchdog"', rendered)
        self.assertIn("Type=notify", rendered)
        self.assertIn("KillMode=mixed", rendered)
        self.assertNotIn("@PREFIX@", rendered)
        self.assertNotIn("/opt/dcp", rendered)

    def test_upgrade_preserves_config_and_uninstall_retains_other_component_assets(self):
        first = self.package(registration=self.registration())
        manager.install(first, self.prefix)
        config = self.prefix / "conf/plugins/acoustic/example.yaml"
        config.write_text("用户端点")
        manager.install(self.package("model"), self.prefix)
        manager.install(self.package(text="v2", registration=self.registration()), self.prefix)
        self.assertEqual(config.read_text(), "用户端点")
        self.assertEqual(config.with_suffix(".yaml.new").read_text(), "v2")
        self.assertEqual((self.prefix / "plugins/acoustic/bin/algorithm").read_text(), "v2")
        manager.uninstall("acoustic", self.prefix)
        self.assertFalse((self.prefix / "plugins/acoustic/bin/algorithm").exists())
        self.assertTrue((self.prefix / "plugins/model/bin/algorithm").exists())
        self.assertTrue((self.prefix / "tools/shared.txt").exists())
        self.assertTrue(config.exists())
        self.assertTrue((self.prefix / "db/plugin.db").exists())

    def test_conflicting_release_rolls_back_and_preserves_unrelated_registration(self):
        manager.install(self.package(registration=self.registration()), self.prefix)
        database = self.prefix / "db/plugin.db"
        with closing(sqlite3.connect(database)) as connection, connection:
            connection.execute("UPDATE plugin SET display_name='用户登记展示名' WHERE plugin_id='test.acoustic'")
            connection.execute("INSERT INTO plugin VALUES('test.other','其他','',NULL,NULL)")
        with self.assertRaises(manager.RegistryError):
            manager.install(self.package(text="v2", registration=self.registration("b" * 64)), self.prefix)
        self.assertEqual((self.prefix / "plugins/acoustic/bin/algorithm").read_text(), "v1")
        self.assertFalse((self.prefix / "conf/plugins/acoustic/example.yaml.new").exists())
        with closing(sqlite3.connect(database)) as connection, connection:
            self.assertEqual(connection.execute("SELECT display_name FROM plugin WHERE plugin_id='test.acoustic'").fetchone(), ("用户登记展示名",))
            self.assertEqual(connection.execute("SELECT count(*) FROM plugin WHERE plugin_id='test.other'").fetchone(), (1,))
        manifest = manager.manifests(self.prefix)["acoustic"]
        self.assertEqual(manifest["registration"]["package_digest"], "a" * 64)

    def test_copy_failure_restores_replaced_assets_and_manifest(self):
        manager.install(self.package(), self.prefix)
        original = (self.prefix / "manifests/acoustic.json").read_bytes()
        package = self.package(text="v2")
        copy_file = shutil.copy2
        def injected(source, target, **kwargs):
            if Path(source) == package / "tools/shared.txt":
                Path(target).write_text("部分写入")
                raise OSError("注入文件写入失败")
            return copy_file(source, target, **kwargs)
        with mock.patch.object(manager.shutil, "copy2", side_effect=injected):
            with self.assertRaises(OSError): manager.install(package, self.prefix)
        self.assertEqual((self.prefix / "plugins/acoustic/bin/algorithm").read_text(), "v1")
        self.assertEqual((self.prefix / "manifests/acoustic.json").read_bytes(), original)
        self.assertEqual(list(self.prefix.rglob("*.pending")), [])

    def test_manifest_failure_restores_files_and_registration(self):
        manager.install(self.package(registration=self.registration()), self.prefix)
        original = (self.prefix / "manifests/acoustic.json").read_bytes()
        registration = self.registration()
        registration["version"] = "2.0"
        package = self.package(text="v2", registration=registration)
        with mock.patch.object(manager, "write_json", side_effect=OSError("注入清单写入失败")):
            with self.assertRaises(OSError):
                manager.install(package, self.prefix)
        self.assertEqual((self.prefix / "plugins/acoustic/bin/algorithm").read_text(), "v1")
        self.assertEqual((self.prefix / "manifests/acoustic.json").read_bytes(), original)
        self.assertEqual(list(self.prefix.rglob("*.pending")), [])
        with closing(sqlite3.connect(self.prefix / "db/plugin.db")) as connection, connection:
            self.assertEqual(connection.execute("SELECT version FROM plugin_release WHERE plugin_id='test.acoustic'").fetchall(), [("1.0",)])

    def test_commit_failure_restores_manifest_assets_and_database(self):
        manager.install(self.package(registration=self.registration()), self.prefix)
        original = (self.prefix / "manifests/acoustic.json").read_bytes()
        registration = self.registration()
        registration["version"] = "2.0"
        package = self.package(text="v2", registration=registration)
        connect = sqlite3.connect
        class FailingCommit(sqlite3.Connection):
            def commit(self):
                raise sqlite3.OperationalError("注入提交失败")
        with mock.patch.object(manager.sqlite3, "connect", side_effect=lambda *a, **kw: connect(*a, factory=FailingCommit, **kw)):
            with self.assertRaises(sqlite3.OperationalError):
                manager.install(package, self.prefix)
        self.assertEqual((self.prefix / "plugins/acoustic/bin/algorithm").read_text(), "v1")
        self.assertEqual((self.prefix / "manifests/acoustic.json").read_bytes(), original)
        self.assertFalse((self.prefix / "conf/plugins/acoustic/example.yaml.new").exists())
        with closing(connect(self.prefix / "db/plugin.db")) as connection, connection:
            self.assertEqual(connection.execute("SELECT version FROM plugin_release WHERE plugin_id='test.acoustic'").fetchall(), [("1.0",)])

    def test_existing_staging_directory_is_preserved_and_does_not_block_upgrade(self):
        manager.install(self.package(), self.prefix)
        original = (self.prefix / "manifests/acoustic.json").read_bytes()
        staging = self.prefix / "tools/shared.txt.pending"
        staging.mkdir()
        manager.install(self.package(text="v2"), self.prefix)
        self.assertEqual((self.prefix / "plugins/acoustic/bin/algorithm").read_text(), "v2")
        self.assertNotEqual((self.prefix / "manifests/acoustic.json").read_bytes(), original)
        self.assertTrue(staging.is_dir())

    def test_staging_cleanup_failure_still_rolls_back_assets_and_registration(self):
        manager.install(self.package(registration=self.registration()), self.prefix)
        original = (self.prefix / "manifests/acoustic.json").read_bytes()
        registration = self.registration()
        registration["version"] = "2.0"
        package = self.package(text="v2", registration=registration)
        staging = self.prefix / "tools/shared.txt.pending"
        copy_file, unlink = shutil.copy2, Path.unlink
        def fail_copy(source, destination, **kwargs):
            if Path(source) == package / "tools/shared.txt":
                Path(destination).write_text("部分写入")
                raise OSError("注入文件写入失败")
            return copy_file(source, destination, **kwargs)
        def fail_cleanup(path, *args, **kwargs):
            if path.name == "shared.txt" and path.parent.name.startswith(".dcp-install-"):
                raise OSError("注入暂存文件清理失败")
            return unlink(path, *args, **kwargs)
        with mock.patch.object(manager.shutil, "copy2", side_effect=fail_copy), \
             mock.patch.object(Path, "unlink", new=fail_cleanup):
            with self.assertRaises(OSError):
                manager.install(package, self.prefix)
        self.assertEqual((self.prefix / "plugins/acoustic/bin/algorithm").read_text(), "v1")
        self.assertEqual((self.prefix / "manifests/acoustic.json").read_bytes(), original)
        with closing(sqlite3.connect(self.prefix / "db/plugin.db")) as connection:
            self.assertEqual(connection.execute("SELECT version FROM plugin_release WHERE plugin_id='test.acoustic'").fetchall(), [("1.0",)])

    def change_shared(self, package, text):
        path = package / "tools/shared.txt"
        path.write_text(text)
        manifest = json.loads((package / "package.json").read_text())
        for entry in manifest["files"]:
            if entry["path"] == "tools/shared.txt":
                entry["sha256"] = manager.hash_file(path)
        (package / "package.json").write_text(json.dumps(manifest))

    def test_preexisting_pending_file_and_link_survive_successful_install(self):
        for kind in ("file", "link"):
            with self.subTest(kind=kind):
                prefix = self.root / kind
                (prefix / "tools").mkdir(parents=True)
                outside = self.root / (kind + "-user-data")
                outside.write_text("用户内容")
                pending = prefix / "tools/shared.txt.pending"
                if kind == "file": pending.write_text("用户暂存")
                else: pending.symlink_to(outside)
                manager.install(self.package("model", kind), prefix)
                self.assertEqual(outside.read_text(), "用户内容")
                self.assertTrue(pending.exists())
                if kind == "file": self.assertEqual(pending.read_text(), "用户暂存")
                else: self.assertEqual(pending.readlink(), outside)

    def test_shared_owners_upgrade_together_and_nonparticipants_remain_protected(self):
        manager.install(self.package("acoustic"), self.prefix)
        manager.install(self.package("model"), self.prefix)
        first = self.package("acoustic", "v2")
        second = self.package("model", "v2")
        self.change_shared(first, "新公共资产")
        self.change_shared(second, "新公共资产")
        with self.assertRaisesRegex(ValueError, "共享资产"):
            manager.install(first, self.prefix)
        manager.install([first, second], self.prefix)
        self.assertEqual((self.prefix / "tools/shared.txt").read_text(), "新公共资产")
        for component in ("acoustic", "model"):
            manifest = json.loads((self.prefix / "manifests" / (component + ".json")).read_text())
            entry = next(value for value in manifest["files"] if value["path"] == "tools/shared.txt")
            self.assertTrue(manager.matches(self.prefix / entry["path"], entry))
        manager.uninstall("acoustic", self.prefix)
        self.assertEqual((self.prefix / "tools/shared.txt").read_text(), "新公共资产")

    def test_batch_manifest_failure_rolls_back_all_owners_and_registration(self):
        manager.install(self.package("acoustic", registration=self.registration()), self.prefix)
        manager.install(self.package("model"), self.prefix)
        old = {component: (self.prefix / "manifests" / (component + ".json")).read_bytes()
               for component in ("acoustic", "model")}
        registration = self.registration()
        registration["version"] = "2.0"
        first = self.package("acoustic", "v2", registration)
        second = self.package("model", "v2")
        for package in (first, second): self.change_shared(package, "新公共资产")
        write = manager.write_json
        def fail_second(path, value):
            if path.name == "model.json": raise OSError("注入第二组件清单失败")
            return write(path, value)
        with mock.patch.object(manager, "write_json", side_effect=fail_second):
            with self.assertRaises(OSError): manager.install([first, second], self.prefix)
        self.assertEqual((self.prefix / "tools/shared.txt").read_text(), "相同公共资产")
        for component, manifest in old.items():
            self.assertEqual((self.prefix / "manifests" / (component + ".json")).read_bytes(), manifest)
            self.assertEqual((self.prefix / "plugins" / component / "bin/algorithm").read_text(), "v1")
        with closing(sqlite3.connect(self.prefix / "db/plugin.db")) as connection:
            self.assertEqual(connection.execute("SELECT version FROM plugin_release WHERE plugin_id='test.acoustic'").fetchall(), [("1.0",)])

    def test_batch_disagreement_and_omitted_owner_fail_before_any_write(self):
        manager.install(self.package("acoustic"), self.prefix)
        manager.install(self.package("model"), self.prefix)
        manager.install(self.package("platform"), self.prefix)
        first = self.package("acoustic", "v2")
        second = self.package("model", "v2")
        for package in (first, second): self.change_shared(package, "新公共资产")
        with self.assertRaisesRegex(ValueError, "未参与升级"):
            manager.install([first, second], self.prefix)
        manager.uninstall("platform", self.prefix)
        self.change_shared(second, "另一公共资产")
        with self.assertRaisesRegex(ValueError, "批量包内"):
            manager.install([first, second], self.prefix)
        self.assertEqual((self.prefix / "tools/shared.txt").read_text(), "相同公共资产")
        self.assertEqual((self.prefix / "plugins/acoustic/bin/algorithm").read_text(), "v1")

    def test_install_control_and_uninstall_share_one_exclusive_lock(self):
        package = self.package()
        with manager.lifecycle_lock(self.prefix):
            for command in ([sys.executable, ROOT / "scripts/deploy/component_manager.py", "install", "--source", package,
                             "--prefix", self.prefix],
                            [sys.executable, ROOT / "scripts/deploy/component_manager.py", "uninstall", "acoustic",
                             "--prefix", self.prefix],
                            [sys.executable, ROOT / "scripts/deploy/process_control.py", "--prefix", self.prefix, "start", "platform"],
                            [sys.executable, ROOT / "scripts/deploy/process_control.py", "--prefix", self.prefix, "stop", "all"]):
                result = subprocess.run(list(map(str, command)), capture_output=True, text=True)
                self.assertNotEqual(result.returncode, 0)
                self.assertIn("资源暂时不可用", result.stderr) if "资源暂时不可用" in result.stderr else self.assertIn("Resource temporarily unavailable", result.stderr)
        self.assertFalse((self.prefix / "db").exists())
        manager.install(package, self.prefix)

    def test_elf_inspection_rejects_wrong_architecture_and_absolute_rpath(self):
        path = self.root / "program"
        path.write_bytes(b"plain file")
        self.assertIsNone(packaging.inspect_elf(path, "x86_64"))
        path.write_bytes(b"\x7fELF")
        with self.assertRaisesRegex(ValueError, "ELF 头"):
            packaging.inspect_elf(path, "x86_64")
        header = bytearray(20)
        header[:4] = b"\x7fELF"
        header[5] = 1
        struct.pack_into("<H", header, 18, 183)
        path.write_bytes(header)
        with self.assertRaisesRegex(ValueError, "架构"):
            packaging.inspect_elf(path, "x86_64")
        struct.pack_into("<H", header, 18, 62)
        path.write_bytes(header)
        versions = "GLIBC_2.17 GLIBCXX_3.4.29 CXXABI_1.3.13"
        with mock.patch.object(packaging.subprocess, "check_output", side_effect=[versions, "RUNPATH [/tmp/build]"]):
            with self.assertRaisesRegex(ValueError, "RPATH"):
                packaging.inspect_elf(path, "x86_64")
        with mock.patch.object(packaging.subprocess, "check_output", side_effect=[versions, "RUNPATH [$ORIGIN/../lib]\nShared library: [libm.so.6]"]):
            result = packaging.inspect_elf(path, "x86_64")
        self.assertEqual(result.requirements, {"glibc": (2,17), "glibcxx": (3,4,29), "cxxabi": (1,3,13)})
        self.assertEqual(result.dependencies, ["libm.so.6"])

    def test_uninstall_preserves_locally_modified_asset(self):
        manager.install(self.package(), self.prefix)
        asset = self.prefix / "plugins/acoustic/bin/algorithm"
        asset.write_text("用户替换")
        manager.uninstall("acoustic", self.prefix)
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
        (folder / "acoustic.json").symlink_to(outside)
        with self.assertRaises(ValueError):
            manager.install(self.package(), self.prefix)
        self.assertEqual(outside.read_text(), "{}")
        self.assertFalse((self.prefix / "db").exists())

    def test_lock_file_link_cannot_modify_outside_file(self):
        outside = self.root / "outside-lock"
        outside.write_text("用户锁内容")
        (self.prefix / ".dcp-lifecycle.lock").symlink_to(outside)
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
        executable = self.prefix / "plugins/acoustic/bin/algorithm"
        manager.write_json(record, {"pid": os.getpid(), "start_ticks": control.process_stat(os.getpid()),
                                    "executable": str(executable)})
        with self.assertRaises(ValueError): manager.install(self.package(text="v2"), self.prefix)
        with self.assertRaises(ValueError): manager.uninstall("acoustic", self.prefix)
        manager.install(self.package("model"), self.prefix)
        manager.uninstall("model", self.prefix)
        self.assertIsNotNone(control.process_stat(os.getpid()))


class FullBundleContractTest(unittest.TestCase):
    setUp = ComponentContractTest.setUp
    package = ComponentContractTest.package

    def bundle(self, tag="v1"):
        root = self.root / ("bundle-" + tag)
        root.mkdir()
        build = {"version": "1.6.1", "system": platform.system(), "arch": platform.machine().lower(),
                 "build_mode": "release"}
        index = {"format_version": 2, "build": build, "components": [], "files": []}
        for component in ("platform", "acoustic", "model"):
            source = self.package(component, tag)
            if component == "platform":
                config_name, config = "conf/platform.yaml", ROOT / "config/platform.yaml"
            else:
                config_name = f"conf/plugins/{component}/example.yaml"
                config = ROOT / f"config/plugins/{component}/example.yaml"
            path = source / config_name
            path.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(config, path)
            manifest = json.loads((source / "package.json").read_text())
            manifest["files"] = [entry for entry in manifest["files"] if entry["path"] != config_name]
            manifest["files"].append({"path": config_name, "sha256": manager.hash_file(path), "mode": 0o644})
            manifest["build"] = build
            (source / "package.json").write_text(json.dumps(manifest))
            folder = root / "components" / component
            folder.parent.mkdir(exist_ok=True)
            source.rename(folder)
            index["components"].append({"component": component, "path": f"components/{component}",
                                        "manifest_sha256": manager.hash_file(folder / "package.json")})
        (root / "install.sh").write_text("#!/bin/sh\n")
        index["files"].append({"path": "install.sh", "sha256": manager.hash_file(root / "install.sh"), "mode": 0o755})
        (root / "package.json").write_text(json.dumps(index))
        return root

    def install_bundle(self, source):
        with mock.patch.object(manager, "_start_installed_watchdog"):
            manager.install_bundle(source, self.prefix, "manual")

    def test_index_and_components_have_one_identity(self):
        source = self.bundle()
        index, paths, identity = manager.load_bundle(source)
        self.assertEqual(set(paths), manager.COMPONENTS)
        self.assertEqual(identity, manager.hash_file(source / "package.json"))
        self.assertEqual(index["build"]["build_mode"], "release")
        with self.assertRaisesRegex(ValueError, "全量"):
            manager.load_bundle(paths["acoustic"])

    def test_tampering_and_incomplete_index_fail_before_stop_or_write(self):
        source = self.bundle()
        original = json.loads((source / "package.json").read_text())
        malformed = []
        value = copy.deepcopy(original)
        value["components"].pop()
        malformed.append(value)
        value = copy.deepcopy(original)
        value["components"][1]["path"] = "../outside"
        malformed.append(value)
        value = copy.deepcopy(original)
        value["components"][1]["manifest_sha256"] = "0" * 64
        malformed.append(value)
        value = copy.deepcopy(original)
        value["build"]["build_mode"] = "other"
        malformed.append(value)
        value = copy.deepcopy(original)
        value["files"][0]["path"] = ""
        malformed.append(value)
        for value in malformed:
            (source / "package.json").write_text(json.dumps(value))
            with mock.patch.object(manager, "_stop_existing_installation") as stop:
                with self.assertRaises(ValueError): manager.install_bundle(source, self.prefix, "manual")
                stop.assert_not_called()
            self.assertFalse((self.prefix / "db").exists())
        (source / "package.json").write_text(json.dumps(original))
        (source / "install.sh").write_text("篡改引导入口")
        with self.assertRaisesRegex(ValueError, "摘要"):
            manager.load_bundle(source)

    def test_first_install_enables_acoustic_and_keeps_model_unconfigured(self):
        source = self.bundle()
        self.install_bundle(source)
        self.assertEqual(set(manager.manifests(self.prefix)), manager.COMPONENTS)
        state = manager.load_state(self.prefix)
        self.assertEqual(state["enabled_instances"], ["acoustic_node01"])
        self.assertEqual(state["service_manager"], "manual")
        self.assertEqual(state["bundle_id"], manager.hash_file(source / "package.json"))
        self.assertEqual((self.prefix / "conf/plugins/acoustic/acoustic_node01.yaml").read_bytes(),
                         (ROOT / "config/plugins/acoustic/example.yaml").read_bytes())
        self.assertIn("role: combined", (self.prefix / "conf/platform.yaml").read_text())
        self.assertEqual([path.stem for path in (self.prefix / "conf/plugins/model").glob("*.yaml")], ["example"])

    def test_upgrade_preserves_removed_components_disabled_intent_and_config(self):
        self.install_bundle(self.bundle())
        manager.uninstall("model", self.prefix)
        state = manager.load_state(self.prefix)
        state["enabled_instances"] = []
        manager.save_state(self.prefix, state)
        config = self.prefix / "conf/platform.yaml"
        config.write_text("platform:\n  role: control\n  rpc_endpoint: 127.0.0.1:9720\n")
        self.install_bundle(self.bundle("v2"))
        self.assertEqual(set(manager.manifests(self.prefix)), {"platform", "acoustic"})
        self.assertEqual(manager.load_state(self.prefix)["removed_components"], ["model"])
        self.assertEqual(manager.load_state(self.prefix)["enabled_instances"], [])
        self.assertIn("role: control", config.read_text())
        self.assertEqual((self.prefix / "plugins/acoustic/bin/algorithm").read_text(), "v2")

    def test_component_reinstall_requires_exact_current_bundle(self):
        source = self.bundle()
        self.install_bundle(source)
        manager.uninstall("model", self.prefix)
        with self.assertRaisesRegex(ValueError, "完整包身份"):
            manager.install_component(self.bundle("v2"), self.prefix, "model")
        self.assertNotIn("model", manager.manifests(self.prefix))
        manager.install_component(source, self.prefix, "model")
        self.assertIn("model", manager.manifests(self.prefix))
        self.assertEqual(manager.load_state(self.prefix)["removed_components"], [])
        self.assertEqual(manager.load_state(self.prefix)["enabled_instances"], ["acoustic_node01"])

    def test_state_failure_rolls_back_files_default_instance_and_database(self):
        with mock.patch.object(manager, "save_state", side_effect=OSError("注入状态提交失败")):
            with self.assertRaises(OSError): self.install_bundle(self.bundle())
        self.assertFalse((self.prefix / ".dcp-installation.json").exists())
        self.assertFalse((self.prefix / "db/plugin.db").exists())
        self.assertFalse((self.prefix / "conf/plugins/acoustic/acoustic_node01.yaml").exists())
        self.assertEqual(manager.manifests(self.prefix), {})
        self.assertFalse((self.prefix / "plugins/acoustic/bin/algorithm").exists())

    def test_uninstall_state_failure_restores_assets_and_component_manifest(self):
        self.install_bundle(self.bundle())
        state = (self.prefix / ".dcp-installation.json").read_bytes()
        manifest = (self.prefix / "manifests/acoustic.json").read_bytes()
        with mock.patch.object(manager, "save_state", side_effect=OSError("注入卸载提交失败")):
            with self.assertRaises(OSError): manager.uninstall("acoustic", self.prefix)
        self.assertEqual((self.prefix / "plugins/acoustic/bin/algorithm").read_text(), "v1")
        self.assertEqual((self.prefix / ".dcp-installation.json").read_bytes(), state)
        self.assertEqual((self.prefix / "manifests/acoustic.json").read_bytes(), manifest)

    def test_stop_and_start_happen_outside_file_transaction_lock(self):
        source = self.bundle()
        def assert_unlocked(*args):
            with manager.lifecycle_lock(self.prefix): pass
        with mock.patch.object(manager, "_stop_existing_installation", side_effect=assert_unlocked), \
             mock.patch.object(manager, "_start_installed_watchdog", side_effect=assert_unlocked):
            manager.install_bundle(source, self.prefix, "manual")

    def test_systemd_prerequisite_fails_before_stopping_old_project(self):
        with mock.patch.object(manager.os, "geteuid", return_value=1000), \
             mock.patch.object(manager, "_stop_existing_installation") as stop:
            with self.assertRaisesRegex(ValueError, "root"):
                manager.install_bundle(self.bundle(), self.prefix)
            stop.assert_not_called()
        self.assertFalse((self.prefix / "db").exists())

    def test_start_failure_keeps_installed_intent_and_stops_restart(self):
        with mock.patch.object(manager, "_start_installed_watchdog", side_effect=subprocess.CalledProcessError(1, "start")), \
             mock.patch.object(manager.subprocess, "run") as run:
            with self.assertRaisesRegex(ValueError, "文件安装已完成"):
                manager.install_bundle(self.bundle(), self.prefix, "manual")
            self.assertEqual(run.call_args.args[0][-2:], ["watchdog", "stop"])
        self.assertEqual(set(manager.manifests(self.prefix)), manager.COMPONENTS)
        self.assertEqual(manager.load_state(self.prefix)["enabled_instances"], ["acoustic_node01"])

    def test_public_package_entry_rejects_old_split_commands(self):
        for arguments in (("platform", "release"), ("plugin", "acoustic", "release")):
            result = subprocess.run(["bash", str(ROOT / "scripts/build/package.sh"), *arguments],
                                    capture_output=True, text=True)
            self.assertEqual(result.returncode, 2)
            self.assertIn("不再生成公开分包", result.stderr)

    def test_package_creates_one_full_archive_and_indexed_components(self):
        workspace = self.root / "workspace"
        build = workspace / "build/release"
        build.mkdir(parents=True)
        metadata = {"version": "1.6.1", "system": platform.system(), "arch": platform.machine().lower()}
        (build / "dcp-build-metadata.json").write_text(json.dumps(metadata))
        calls = []
        def prepare(component, configured, stage, values):
            self.assertEqual(configured, build)
            stage.mkdir(parents=True)
            calls.append(component)
            files = {}
            if component == "platform":
                files = {"tools/component_manager.py": "print('工具')", "install.sh": "#!/bin/sh\n",
                         "uninstall.sh": "#!/bin/sh\n"}
            manifest = {"format_version": 1, "component": component, "build": values, "files": []}
            for name, content in files.items():
                path = stage / name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text(content)
                manifest["files"].append({"path": name, "sha256": manager.hash_file(path), "mode": 0o644})
            (stage / "package.json").write_text(json.dumps(manifest))
            return manifest
        with mock.patch.object(packaging, "ROOT", workspace), \
             mock.patch.object(packaging, "prepare_component", side_effect=prepare):
            archive = packaging.package("release")
        self.assertEqual(calls, ["platform", "acoustic", "model"])
        self.assertEqual(archive.name, "dcp-1.6.1-linux-" + platform.machine().lower() + "-release.tar.gz")
        self.assertEqual(set(path.name for path in archive.parent.iterdir()), {archive.name, archive.name + ".sha256"})
        extracted = self.root / "extracted"
        with tarfile.open(archive) as stream:
            stream.extractall(extracted, filter="data")
        index, sources, identity = manager.load_bundle(extracted / archive.name.removesuffix(".tar.gz"))
        self.assertEqual(index["build"]["build_mode"], "release")
        self.assertEqual(set(sources), manager.COMPONENTS)
        self.assertEqual((archive.parent / (archive.name + ".sha256")).read_text().split()[0], manager.hash_file(archive))


if __name__ == "__main__":
    unittest.main()
