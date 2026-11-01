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
from deployment_state import process_stat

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
        self.command_dir = self.root / "commands"

    def package(self, component="acoustic", text="v1", registration=None):
        root = self.root / (component + "-" + text)
        root.mkdir()
        assets = {f"plugins/{component}/bin/algorithm": text,
                  "tools/shared.txt": "相同公共资产",
                  "share/dcp/plugin_schema.sql": (ROOT / "resources/db/plugin_schema.sql").read_text(),
                  "share/dcp/plugin_catalog.sql": (ROOT / "resources/db/plugin_catalog.sql").read_text()}
        if component != "model":
            assets[f"plugins/{component}/conf/example.yaml"] = text
        files = []
        for name, value in assets.items():
            path = root / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(value)
            files.append({"path": name, "sha256": manager.hash_file(path), "mode": 0o644})
        manifest = {"format_version": 1, "component": component,
                    "build": {"system": platform.system(), "arch": platform.machine().lower()}, "files": files}
        if component in {"acoustic", "model"}:
            manifest["plugin_executable"] = f"plugins/{component}/bin/algorithm"
        if component == "acoustic":
            manifest["config_root"] = f"plugins/{component}/conf"
        if registration: manifest["registration"] = registration
        (root / "package.json").write_text(json.dumps(manifest))
        return root

    def test_upgrade_copies_legacy_instance_config_and_preserves_explicit_paths(self):
        source = self.package()
        manager.install(source, self.prefix)
        manifest_path = self.prefix / "manifests/acoustic.json"
        manifest = json.loads(manifest_path.read_text())
        manifest["config_root"] = "conf/plugins/acoustic"
        manager.write_json(manifest_path, manifest)
        old = self.prefix / "conf/plugins/acoustic/custom.yaml"
        old.parent.mkdir(parents=True)
        content = b"instance_name: custom\npayload_directory: /custom/cache\n"
        old.write_bytes(content)
        manager.install(self.package(text="v2"), self.prefix)
        self.assertEqual((self.prefix / "plugins/acoustic/conf/custom.yaml").read_bytes(), content)
        self.assertEqual(old.read_bytes(), content)
        self.assertEqual(manager.manifests(self.prefix)["acoustic"]["config_root"], "plugins/acoustic/conf")

    def test_uninstall_preserves_plugin_configuration_data_and_results(self):
        manager.install(self.package(), self.prefix)
        names = ("data/plugins/acoustic/instance/cache/user.bin", "logs/plugins/acoustic/instance.log",
                 "plugins/acoustic/conf/custom.yaml", "plugins/acoustic/models/custom/info.json", "result/kept.bin")
        for name in names:
            path = self.prefix / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text("保留")
        manager.uninstall("acoustic", self.prefix)
        for name in names:
            self.assertEqual((self.prefix / name).read_text(), "保留")

    def test_legacy_config_migration_conflict_preserves_both_files_and_manifest(self):
        manager.install(self.package(), self.prefix)
        manifest_path = self.prefix / "manifests/acoustic.json"
        manifest = json.loads(manifest_path.read_text())
        manifest["config_root"] = "conf/plugins/acoustic"
        manager.write_json(manifest_path, manifest)
        before = manifest_path.read_bytes()
        old = self.prefix / "conf/plugins/acoustic/custom.yaml"
        old.parent.mkdir(parents=True)
        old.write_text("旧配置")
        new = self.prefix / "plugins/acoustic/conf/custom.yaml"
        new.write_text("新位置已有配置")
        with self.assertRaisesRegex(ValueError, "同名冲突"):
            manager.install(self.package(text="v2"), self.prefix)
        self.assertEqual(old.read_text(), "旧配置")
        self.assertEqual(new.read_text(), "新位置已有配置")
        self.assertEqual(manifest_path.read_bytes(), before)

    def test_legacy_config_migration_failure_rolls_back_copied_config_and_template(self):
        manager.install(self.package(), self.prefix)
        manifest_path = self.prefix / "manifests/acoustic.json"
        manifest = json.loads(manifest_path.read_text())
        manifest["config_root"] = "conf/plugins/acoustic"
        manager.write_json(manifest_path, manifest)
        before = manifest_path.read_bytes()
        old = self.prefix / "conf/plugins/acoustic/custom.yaml"
        old.parent.mkdir(parents=True)
        old.write_text("原配置")
        new = self.prefix / "plugins/acoustic/conf/custom.yaml"
        original = Path.chmod
        def chmod(path, *args, **kwargs):
            if path == new:
                raise OSError("模拟迁移配置权限失败")
            return original(path, *args, **kwargs)
        with mock.patch.object(Path, "chmod", chmod):
            with self.assertRaisesRegex(OSError, "模拟迁移配置权限失败"):
                manager.install(self.package(text="v2"), self.prefix)
        self.assertFalse(new.exists())
        self.assertFalse((self.prefix / "plugins/acoustic/conf/example.yaml.new").exists())
        self.assertEqual(old.read_text(), "原配置")
        self.assertEqual(manifest_path.read_bytes(), before)

    def registration(self):
        return {"plugin_id": "test.acoustic", "display_name": "声场测试", "adapter": ""}

    def test_install_accepts_missing_or_control_character_display_name(self):
        registration = self.registration()
        registration.pop("display_name")
        manager.install(self.package(registration=registration), self.prefix)
        database = self.prefix / "data/db/plugin.db"
        with closing(sqlite3.connect(database)) as connection:
            self.assertEqual(connection.execute("SELECT display_name FROM plugin WHERE plugin_id='test.acoustic'").fetchone(), ("",))
        registration = {**self.registration(), "plugin_id": "test.control", "display_name": "\0换行\n\r\x1b"}
        manager.install(self.package(text="v2", registration=registration), self.prefix)
        with closing(sqlite3.connect(database)) as connection:
            self.assertEqual(connection.execute("SELECT display_name FROM plugin WHERE plugin_id='test.control'").fetchone(), (registration["display_name"],))

    def test_install_invalid_display_name_rolls_back_database_and_assets(self):
        manager.install(self.package(registration=self.registration()), self.prefix)
        database = self.prefix / "data/db/plugin.db"
        original_database = database.read_bytes()
        algorithm = self.prefix / "plugins/acoustic/bin/algorithm"
        original_algorithm = algorithm.read_bytes()
        for index, name in enumerate((None, 3, "中" * 171)):
            with self.subTest(name=name):
                registration = {**self.registration(), "plugin_id": "test.invalid", "display_name": name}
                with self.assertRaisesRegex(manager.RegistryError, "展示名"):
                    manager.install(self.package(text=f"invalid-{index}", registration=registration), self.prefix)
                self.assertEqual(database.read_bytes(), original_database)
                self.assertEqual(algorithm.read_bytes(), original_algorithm)

    def test_install_imports_all_catalog_identities_and_repeat_preserves_unrelated_rows(self):
        manager.install(self.package("model"), self.prefix)
        database = self.prefix / "data/db/plugin.db"
        with closing(sqlite3.connect(database)) as connection, connection:
            self.assertEqual(connection.execute("PRAGMA user_version").fetchone(), (12,))
            self.assertEqual(connection.execute("SELECT count(*) FROM plugin WHERE adapter='model'").fetchone(), (42,))
            self.assertEqual(connection.execute("SELECT count(*) FROM plugin WHERE plugin_id='model.propogation.1'").fetchone(), (1,))
            self.assertEqual(connection.execute(
                "SELECT function_type,count(*) FROM plugin WHERE adapter='model' GROUP BY function_type "
                "ORDER BY function_type").fetchall(), [("noise", 13), ("propogation", 14), ("reverberation", 15)])
            columns = {row[1] for row in connection.execute("PRAGMA table_info(plugin)")}
            self.assertNotIn("enabled", columns)
            connection.execute("INSERT INTO plugin VALUES('test.other','用户身份','',NULL,NULL,NULL)")
            before = connection.execute("SELECT * FROM plugin ORDER BY plugin_id").fetchall()
        manager.install(self.package("model", "v2"), self.prefix)
        with closing(sqlite3.connect(database)) as connection:
            self.assertEqual(connection.execute("SELECT count(*) FROM plugin WHERE adapter='model'").fetchone(), (42,))
            self.assertEqual(connection.execute("SELECT display_name FROM plugin WHERE plugin_id='test.other'").fetchone(), ("用户身份",))
            self.assertEqual(connection.execute("SELECT * FROM plugin ORDER BY plugin_id").fetchall(), before)

    def test_program_version_upgrade_does_not_create_static_version_records(self):
        manager.install(self.package(registration={**self.registration(), "version": "1.0"}), self.prefix)
        database = self.prefix / "data/db/plugin.db"
        with closing(sqlite3.connect(database)) as connection:
            before = connection.execute("SELECT * FROM plugin ORDER BY plugin_id").fetchall()
        manager.install(self.package(text="v2", registration={**self.registration(), "version": "2.0"}), self.prefix)
        with closing(sqlite3.connect(database)) as connection:
            self.assertEqual(connection.execute("SELECT * FROM plugin ORDER BY plugin_id").fetchall(), before)
            self.assertEqual(connection.execute("SELECT name FROM sqlite_master WHERE type='table'").fetchall(),
                             [("plugin",)])
        self.assertEqual((self.prefix / "plugins/acoustic/bin/algorithm").read_text(), "v2")

    def test_upgrade_retires_legacy_assets_and_preserves_user_state(self):
        old = self.package("acoustic_tl")
        manifest = json.loads((old / "package.json").read_text())
        for entry in manifest["files"]:
            target = self.prefix / entry["path"]
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(old / entry["path"], target)
        manager.write_json(self.prefix / "manifests/acoustic_tl.json", manifest)
        config = self.prefix / "plugins/acoustic_tl/conf/example.yaml"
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

    def test_watchdog_service_escapes_paths_and_pins_the_installing_python(self):
        package = self.package("platform")
        name = "systemd/dcp-watchdog.service"
        template = package / name
        template.parent.mkdir()
        shutil.copy2(ROOT / "scripts/deploy/systemd/dcp-watchdog.service", template)
        manifest = json.loads((package / "package.json").read_text())
        manifest["files"].append({"path": name, "sha256": manager.hash_file(template), "mode": 0o644})
        (package / "package.json").write_text(json.dumps(manifest))
        prefix = self.root / "custom installation%"
        with mock.patch.object(manager.sys, "executable", "relative/python3"):
            with self.assertRaisesRegex(ValueError, "Python 解释器路径"):
                manager.install(package, prefix)
        with mock.patch.object(manager.sys, "executable", "/python%3"):
            manager.install(package, prefix)
        rendered = (prefix / name).read_text()
        self.assertIn('WorkingDirectory=' + str(prefix).replace("%", "%%"), rendered)
        self.assertIn('Environment="DCP_PYTHON=/python%%3"', rendered)
        self.assertIn("Type=notify", rendered)
        self.assertNotIn("@PREFIX@", rendered)
        self.assertNotIn("@PYTHON@", rendered)

    def test_dcpctl_uses_pinned_python_when_path_contains_another_interpreter(self):
        control = self.prefix / "bin/dcpctl"
        control.parent.mkdir()
        shutil.copy2(ROOT / "scripts/deploy/dcpctl", control)
        main = self.prefix / "tools/process_control.py"
        main.parent.mkdir()
        main.write_text("import json, sys\nprint(json.dumps([sys.executable, sys.argv[1:]]))\n")
        tools = self.root / "old-python"
        tools.mkdir()
        old_python = tools / "python3"
        old_python.write_text("#!/bin/sh\nprintf '旧解释器被调用\\n' >&2\nexit 99\n")
        old_python.chmod(0o755)
        # 解释器路径含空格时也必须作为一个参数执行。
        pinned = self.root / "python installation/python3"
        pinned.parent.mkdir()
        pinned.symlink_to(sys.executable)
        environment = dict(os.environ, PATH=str(tools) + os.pathsep + os.environ["PATH"], DCP_PYTHON=str(pinned))
        result = subprocess.run([str(control), "watchdog", "run"], env=environment, capture_output=True, text=True)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(json.loads(result.stdout),
                         [str(pinned), ["--prefix", str(self.prefix), "watchdog", "run"]])
        environment.pop("DCP_PYTHON")
        result = subprocess.run([str(control), "watchdog", "run"], env=environment, capture_output=True, text=True)
        self.assertEqual(result.returncode, 99)
        self.assertIn("旧解释器被调用", result.stderr)

    def test_watchdog_service_ownership_accepts_only_same_prefix_new_or_legacy_entry(self):
        unit = self.root / "watchdog.service"
        for command in (f'ExecStart="{self.prefix}/bin/dcp-watchdog"',
                        f'ExecStart="{self.prefix}/bin/dcpctl" watchdog run'):
            unit.write_text("[Service]\n" + command + "\n")
            self.assertTrue(manager._owns_watchdog_unit(self.prefix, unit))
        for command in ('ExecStart="/another/root/bin/dcpctl" watchdog run',
                        f'# ExecStart="{self.prefix}/bin/dcpctl" watchdog run',
                        f'ExecStart="{self.prefix}/bin/dcpctl" watchdog start'):
            unit.write_text("[Service]\n" + command + "\n")
            self.assertFalse(manager._owns_watchdog_unit(self.prefix, unit))

    def test_upgrade_preserves_config_and_uninstall_retains_other_component_assets(self):
        first = self.package(registration=self.registration())
        manager.install(first, self.prefix)
        config = self.prefix / "plugins/acoustic/conf/example.yaml"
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
        self.assertTrue((self.prefix / "data/db/plugin.db").exists())

    def test_conflicting_identity_rolls_back_and_preserves_unrelated_registration(self):
        manager.install(self.package(registration=self.registration()), self.prefix)
        database = self.prefix / "data/db/plugin.db"
        with closing(sqlite3.connect(database)) as connection, connection:
            connection.execute("UPDATE plugin SET display_name='用户登记展示名' WHERE plugin_id='test.acoustic'")
            connection.execute("INSERT INTO plugin VALUES('test.other','其他','',NULL,NULL,NULL)")
        with self.assertRaises(manager.RegistryError):
            manager.install(self.package(text="v2", registration={**self.registration(), "adapter": "other"}), self.prefix)
        self.assertEqual((self.prefix / "plugins/acoustic/bin/algorithm").read_text(), "v1")
        self.assertFalse((self.prefix / "plugins/acoustic/conf/example.yaml.new").exists())
        with closing(sqlite3.connect(database)) as connection, connection:
            self.assertEqual(connection.execute("SELECT display_name FROM plugin WHERE plugin_id='test.acoustic'").fetchone(), ("用户登记展示名",))
            self.assertEqual(connection.execute("SELECT count(*) FROM plugin WHERE plugin_id='test.other'").fetchone(), (1,))
        manifest = manager.manifests(self.prefix)["acoustic"]
        self.assertEqual(set(manifest), {"component", "files", "plugin_executable", "config_root"})
        self.assertEqual(manifest["plugin_executable"], "plugins/acoustic/bin/algorithm")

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
        registration["plugin_id"] = "test.updated"
        package = self.package(text="v2", registration=registration)
        with mock.patch.object(manager, "write_json", side_effect=OSError("注入清单写入失败")):
            with self.assertRaises(OSError):
                manager.install(package, self.prefix)
        self.assertEqual((self.prefix / "plugins/acoustic/bin/algorithm").read_text(), "v1")
        self.assertEqual((self.prefix / "manifests/acoustic.json").read_bytes(), original)
        self.assertEqual(list(self.prefix.rglob("*.pending")), [])
        with closing(sqlite3.connect(self.prefix / "data/db/plugin.db")) as connection, connection:
            self.assertEqual(connection.execute("SELECT plugin_id FROM plugin WHERE plugin_id LIKE 'test.%' ORDER BY plugin_id").fetchall(), [("test.acoustic",)])

    def test_commit_failure_restores_manifest_assets_and_database(self):
        manager.install(self.package(registration=self.registration()), self.prefix)
        original = (self.prefix / "manifests/acoustic.json").read_bytes()
        registration = self.registration()
        registration["plugin_id"] = "test.updated"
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
        self.assertFalse((self.prefix / "plugins/acoustic/conf/example.yaml.new").exists())
        with closing(connect(self.prefix / "data/db/plugin.db")) as connection, connection:
            self.assertEqual(connection.execute("SELECT plugin_id FROM plugin WHERE plugin_id LIKE 'test.%' ORDER BY plugin_id").fetchall(), [("test.acoustic",)])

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
        registration["plugin_id"] = "test.updated"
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
        with closing(sqlite3.connect(self.prefix / "data/db/plugin.db")) as connection:
            self.assertEqual(connection.execute("SELECT plugin_id FROM plugin WHERE plugin_id LIKE 'test.%' ORDER BY plugin_id").fetchall(), [("test.acoustic",)])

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
        registration["plugin_id"] = "test.updated"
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
        with closing(sqlite3.connect(self.prefix / "data/db/plugin.db")) as connection:
            self.assertEqual(connection.execute("SELECT plugin_id FROM plugin WHERE plugin_id LIKE 'test.%' ORDER BY plugin_id").fetchall(), [("test.acoustic",)])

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
        with mock.patch.object(packaging.subprocess, "check_output", return_value="RUNPATH [/tmp/build]"):
            with self.assertRaisesRegex(ValueError, "RPATH"):
                packaging.inspect_elf(path, "x86_64")
        with mock.patch.object(packaging.subprocess, "check_output", return_value="RUNPATH [$ORIGIN/../lib]\nShared library: [libm.so.6]") as inspect:
            self.assertIsNone(packaging.inspect_elf(path, "x86_64"))
        inspect.assert_called_once_with(["readelf", "-d", str(path)], text=True)

    def test_real_elf_search_paths_require_complete_origin_tokens_and_nonempty_entries(self):
        path = self.root / "libsearch-path.so"
        architecture = platform.machine().lower()
        invalid_paths = ("", ":$ORIGIN/../lib", "$ORIGIN/../lib:", "$ORIGIN::${ORIGIN}/lib",
                         "$ORIGINevil/lib", "$ORIGIN_SUFFIX/lib", "relative/lib", "/tmp/build")
        valid_paths = ("$ORIGIN", "${ORIGIN}", "$ORIGIN/../lib:${ORIGIN}/plugins",
                       "${ORIGIN}suffix/lib", "$ORIGIN-suffix/lib")
        for search_path in (*invalid_paths, *valid_paths):
            with self.subTest(search_path=search_path):
                subprocess.run(["cc", "-shared", "-fPIC", "-x", "c", "-", "-o", str(path),
                                "-Wl,-rpath," + search_path], input="int fixture(void) { return 0; }\n",
                               text=True, check=True, capture_output=True)
                if search_path in invalid_paths:
                    with self.assertRaisesRegex(ValueError, "RPATH"):
                        packaging.inspect_elf(path, architecture)
                else:
                    self.assertIsNone(packaging.inspect_elf(path, architecture))

    def test_elf_inspection_requires_brpc_before_pthread_when_both_are_needed(self):
        header = bytearray(20)
        header[:4] = b"\x7fELF"
        header[5] = 1
        struct.pack_into("<H", header, 18, 183)
        path = self.root / "program"
        path.write_bytes(header)
        for libraries, accepted in ((("libbrpc.so", "libpthread.so.0"), True),
                                    (("libpthread.so.0", "libbrpc.so"), False),
                                    (("libbrpc.so", "libc.so.6"), True),
                                    (("libpthread.so.0",), True)):
            dynamic = "\n".join(f"0x0000000000000001 (NEEDED) Shared library: [{name}]" for name in libraries)
            with self.subTest(libraries=libraries), \
                 mock.patch.object(packaging.subprocess, "check_output", return_value=dynamic):
                if accepted:
                    self.assertIsNone(packaging.inspect_elf(path, "aarch64"))
                else:
                    with self.assertRaisesRegex(ValueError, "libbrpc.so 必须先于 libpthread.so.0"):
                        packaging.inspect_elf(path, "aarch64")

    def test_uninstall_preserves_locally_modified_asset(self):
        manager.install(self.package(), self.prefix)
        asset = self.prefix / "plugins/acoustic/bin/algorithm"
        asset.write_text("用户替换")
        manager.uninstall("acoustic", self.prefix)
        self.assertEqual(asset.read_text(), "用户替换")

    def test_package_path_escape_fails_before_writes(self):
        root = self.package()
        manifest = json.loads((root / "package.json").read_text())
        manifest["files"][0]["path"] = "../outside"
        (root / "package.json").write_text(json.dumps(manifest))
        with self.assertRaises(ValueError): manager.install(root, self.prefix)
        self.assertFalse((self.prefix / "data/db/plugin.db").exists())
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

    def test_state_directory_links_are_used_without_replacing_the_links(self):
        source = self.package()
        for index, name in enumerate(("data/db", "manifests")):
            with self.subTest(name=name):
                prefix = self.root / ("linked-installation-" + str(index))
                outside = self.root / ("outside-state-" + str(index))
                outside.mkdir()
                link = prefix / name
                link.parent.mkdir(parents=True, exist_ok=True)
                link.symlink_to(outside, target_is_directory=True)
                manager.install(source, prefix)
                self.assertTrue(link.is_symlink())
                self.assertTrue((prefix / "data/db/plugin.db").is_file())
                self.assertIn("acoustic", manager.manifests(prefix))
                manager.uninstall("acoustic", prefix)
                self.assertTrue(link.is_symlink())

    def test_manifest_file_link_is_preserved_when_updating_the_real_target(self):
        manager.install(self.package(), self.prefix)
        path = self.prefix / "manifests/acoustic.json"
        outside = self.root / "outside.json"
        path.rename(outside)
        path.symlink_to(outside)
        manager.install(self.package(text="v2"), self.prefix)
        self.assertTrue(path.is_symlink())
        manifest = json.loads(outside.read_text())
        self.assertEqual(manifest["component"], "acoustic")
        self.assertEqual((self.prefix / "plugins/acoustic/bin/algorithm").read_text(), "v2")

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
        manager.write_json(record, {"pid": os.getpid(), "start_ticks": process_stat(os.getpid()),
                                    "executable": str(executable)})
        with self.assertRaises(ValueError): manager.install(self.package(text="v2"), self.prefix)
        with self.assertRaises(ValueError): manager.uninstall("acoustic", self.prefix)
        manager.install(self.package("model"), self.prefix)
        manager.uninstall("model", self.prefix)
        self.assertIsNotNone(process_stat(os.getpid()))


class ModelImportContractTest(unittest.TestCase):
    package = ComponentContractTest.package

    def setUp(self):
        ComponentContractTest.setUp(self)
        manager.install(self.package("model"), self.prefix)
        self.source = self.root / "external-model"
        self.source.mkdir()
        (self.source / "lib").mkdir()
        (self.source / "lib/model.so").write_bytes("外部动态库".encode())
        self.metadata = {"name": "am_bellhop_kylin_lib_IOA", "version": "V1.5",
                         "function_type": "PROPOGATION"}
        (self.source / "model_info.json").write_text(json.dumps(self.metadata))
        self.description = {"plugin_id": "model.propogation.1", "adapter": "model", "version": "1.5",
                            "function_type": "propogation", "external_name": "am_bellhop_kylin_lib_IOA",
                            "model_id": "1"}
        self.execution_timeout = 1800
        self.database = self.prefix / "data/db/plugin.db"
        import process_groups
        self.verifier = mock.patch.object(process_groups, "verify_process").start()
        self.addCleanup(mock.patch.stopall)

    def configuration(self, name):
        return json.loads((self.prefix / "plugins/model/conf" / (name + ".yaml")).read_text())

    def test_import_crash_recovers_both_publications_without_auto_enabling(self):
        from maintenance import FileJournal, recover_files
        from deployment_state import load_state
        for point in ('model', 'config', 'committed'):
            with self.subTest(point=point):
                name = 'crash_' + point
                model = self.prefix / 'plugins/model/models' / name
                config = self.prefix / 'plugins/model/conf' / (name + '.yaml')
                with self.inspect():
                    process = os.fork()
                    if process == 0:
                        replace, commit = Path.replace, FileJournal.commit
                        def publish(path, target):
                            result = replace(path, target)
                            if (point == 'model' and target == model) or (point == 'config' and target == config):
                                os._exit(81)
                            return result
                        def complete(journal):
                            commit(journal)
                            if point == 'committed':
                                os._exit(81)
                        try:
                            with mock.patch.object(Path, 'replace', publish), \
                                 mock.patch.object(FileJournal, 'commit', complete):
                                manager.import_model(self.prefix, self.source, name)
                        finally:
                            os._exit(82)
                    _, status = os.waitpid(process, 0)
                self.assertEqual(os.waitstatus_to_exitcode(status), 81)
                self.assertEqual(recover_files(self.prefix), 'committed' if point == 'committed' else 'rolled_back')
                self.assertEqual(model.exists(), point == 'committed')
                self.assertEqual(config.exists(), point == 'committed')
                self.assertNotIn(name, load_state(self.prefix)['enabled_instances'])
                self.assertEqual(list(model.parent.glob('.import-*')), [])
                self.assertEqual((self.source / 'lib/model.so').read_bytes(), '外部动态库'.encode())
                with self.inspect():
                    result = manager.discover_models(self.prefix, lambda: False)
                self.assertEqual(result['instances'], [])
                if point != 'committed':
                    with self.inspect():
                        manager.import_model(self.prefix, self.source, name)
                    self.assertTrue(config.exists())
                    self.assertNotIn(name, load_state(self.prefix)['enabled_instances'])

    def test_import_preserves_internal_library_links_and_executable_permissions(self):
        library = self.source / "lib/model.so"
        library.rename(self.source / "lib/model.so.1")
        library.symlink_to("model.so.1")
        script = self.source / "prepare.py"
        script.write_text("#!/usr/bin/env python3\n")
        script.chmod(0o644)
        with self.inspect():
            manager.import_model(self.prefix, self.source, "linked_model")
        installed = self.prefix / "plugins/model/models/linked_model"
        self.assertEqual((installed / "lib/model.so").readlink(), Path("model.so.1"))
        self.assertEqual((installed / "lib/model.so.1").stat().st_mode & 0o777, 0o755)
        self.assertEqual((installed / "prepare.py").stat().st_mode & 0o777, 0o755)
        self.assertEqual(script.stat().st_mode & 0o777, 0o644)

    def test_import_rejects_external_broken_and_circular_links_before_publication(self):
        link = self.source / "lib/link.so"
        external = self.root / "external.so"
        external.write_bytes(b"external")
        for target in (str(external), "missing.so", "link.so"):
            with self.subTest(target=target):
                link.symlink_to(target)
                with self.inspect(), self.assertRaisesRegex(ValueError, "链接|断链"):
                    manager.import_model(self.prefix, self.source, "invalid_link")
                self.assertFalse((self.prefix / "plugins/model/models/invalid_link").exists())
                self.assertFalse((self.prefix / "plugins/model/conf/invalid_link.yaml").exists())
                link.unlink()

    def ports(self):
        return {path.stem: int(json.loads(path.read_text())["endpoint"].rsplit(":", 1)[1])
                for path in (self.prefix / "plugins/model/conf").glob("*.yaml")}

    def describe(self, command, **kwargs):
        if "--inspect" in command:
            return json.dumps(self.description)
        config = Path(next(value.removeprefix("--config=") for value in command if value.startswith("--config=")))
        return json.dumps({"execution_timeout": self.execution_timeout,
                           **self.description, **json.loads(config.read_text())})

    def inspect(self):
        return mock.patch.object(manager.subprocess, "check_output", side_effect=self.describe)

    def assert_no_import(self, name):
        models = self.prefix / "plugins/model/models"
        self.assertFalse((models / name).exists())
        self.assertEqual(list(models.glob(".import-*")), [])
        self.assertFalse((self.prefix / "plugins/model/conf" / (name + ".yaml")).exists())

    def test_import_uses_database_match_and_publishes_one_instance_configuration(self):
        before = self.database.read_bytes()
        original_connect = sqlite3.connect
        with self.inspect() as inspect, mock.patch.object(manager.sqlite3, "connect", wraps=original_connect) as connect:
            result = manager.import_model(self.prefix, self.source, "bellhop")
        self.assertEqual(result, self.description)
        command = inspect.call_args_list[0].args[0]
        self.assertEqual(command[:2], [str(self.prefix / "plugins/model/bin/dcp_plugin_model"), "--inspect"])
        self.assertFalse(any(argument.startswith(("--plugin_db", "--payload_directory", "--log_file")) for argument in command))
        self.assertTrue(any(argument.startswith("--config=") for argument in command))
        self.assertFalse(any(argument.startswith(("--model_dir", "--plugin_id")) for argument in command))
        self.assertEqual(connect.call_count, 1)
        self.assertIn("?mode=ro", connect.call_args.args[0])
        self.assertTrue(connect.call_args.kwargs["uri"])
        destination = self.prefix / "plugins/model/models/bellhop"
        self.assertEqual((destination / "model_info.json").read_bytes(), (self.source / "model_info.json").read_bytes())
        self.assertEqual((destination / "lib/model.so").read_bytes(), (self.source / "lib/model.so").read_bytes())
        self.assertEqual(self.database.read_bytes(), before)
        configuration = self.configuration("bellhop")
        self.assertEqual(configuration["model_dir"], "plugins/model/models/bellhop")
        self.assertEqual(configuration["instance_name"], "bellhop")
        self.assertEqual(configuration["execution_timeout"], 1800)
        self.assertEqual(set(configuration), {"model_dir", "instance_name", "endpoint", "platform_endpoint",
                                              "execution_timeout"})
        self.assertGreaterEqual(self.ports()["bellhop"], 8740)
        state = manager.load_state(self.prefix)
        self.assertNotIn("model_resources", state)
        self.assertNotIn("model_ports", state)
        self.assertEqual(state["enabled_instances"], [])

    def test_import_does_not_replace_an_existing_instance_configuration(self):
        config = self.prefix / "plugins/model/conf/custom.yaml"
        config.parent.mkdir(parents=True)
        config.write_bytes(b"existing configuration\n")
        with self.inspect() as inspect, self.assertRaisesRegex(ValueError, "实例配置已经存在"):
            manager.import_model(self.prefix, self.source, "custom")
        inspect.assert_not_called()
        self.assertEqual(config.read_bytes(), b"existing configuration\n")
        self.assertFalse((self.prefix / "plugins/model/models/custom").exists())

    def test_import_writes_native_execution_timeout_without_a_script_default(self):
        self.execution_timeout = 2400
        with self.inspect():
            manager.import_model(self.prefix, self.source, "native_timeout")
        self.assertEqual(self.configuration("native_timeout")["execution_timeout"], 2400)

    def test_native_profile_failure_does_not_publish_import(self):
        def describe(command, **kwargs):
            if "--describe_config" in command:
                raise subprocess.CalledProcessError(1, command, stderr="执行配置无效")
            return self.describe(command, **kwargs)
        with mock.patch.object(manager.subprocess, "check_output", side_effect=describe):
            with self.assertRaises(subprocess.CalledProcessError):
                manager.import_model(self.prefix, self.source, "bad_profile")
        self.assert_no_import("bad_profile")
        self.assertFalse((self.prefix / manager.STATE_FILE).exists())
        self.verifier.assert_not_called()

    def test_multiple_model_imports_allocate_unique_stable_ports(self):
        with self.inspect():
            manager.import_model(self.prefix, self.source, "first")
            first = self.ports()["first"]
            manager.import_model(self.prefix, self.source, "second")
        ports = self.ports()
        self.assertEqual(ports["first"], first)
        self.assertEqual(set(ports), {"first", "second"})
        self.assertEqual(len(set(ports.values())), 2)

    def test_stopped_platform_and_acoustic_configurations_reserve_actual_listener_ports(self):
        manager.install(self.package("acoustic"), self.prefix)
        platform_config = self.prefix / "conf/platform.yaml"
        platform_config.parent.mkdir()
        platform_config.write_text("由原生程序解析的平台配置")
        acoustic_config = self.prefix / "plugins/acoustic/conf/custom.yaml"
        acoustic_config.write_text("由原生程序解析的声学配置")
        def describe(command, **kwargs):
            if "--inspect" in command:
                return json.dumps(self.description)
            self.assertIn("--describe_config", command)
            if "--config=" + str(platform_config) in command:
                return json.dumps({"rpc_endpoint": "127.0.0.1:8740", "http_port": 8741})
            if "--config=" + str(acoustic_config) in command:
                return json.dumps({"endpoint": "127.0.0.1:8742"})
            return self.describe(command, **kwargs)
        with mock.patch.object(manager.subprocess, "check_output", side_effect=describe):
            manager.import_model(self.prefix, self.source, "first")
            first = self.ports()["first"]
            manager.import_model(self.prefix, self.source, "second")
        ports = self.ports()
        self.assertEqual(ports["first"], first)
        self.assertEqual(len(set(ports.values())), 2)
        self.assertTrue(all(port >= 8743 for port in ports.values()))

    def test_execution_node_with_http_disabled_still_allocates_model_port(self):
        config = self.prefix / "conf/platform.yaml"
        config.parent.mkdir()
        config.write_text("execution 节点不启用 HTTP")
        def describe(command, **kwargs):
            if "--inspect" in command:
                return json.dumps(self.description)
            if "--config=" + str(config) not in command:
                return self.describe(command, **kwargs)
            return json.dumps({"rpc_endpoint": "127.0.0.1:8740", "http_port": 0})
        with mock.patch.object(manager.subprocess, "check_output", side_effect=describe):
            manager.import_model(self.prefix, self.source, "execution_model")
        self.assertNotEqual(self.ports()["execution_model"], 8740)

    def test_listener_description_failure_does_not_publish_model_or_port_state(self):
        platform_config = self.prefix / "conf/platform.yaml"
        platform_config.parent.mkdir()
        platform_config.write_text("现行配置")
        database_before = self.database.read_bytes()
        def describe(command, **kwargs):
            if "--inspect" in command:
                return json.dumps(self.description)
            if "--config=" + str(platform_config) not in command:
                return self.describe(command, **kwargs)
            raise subprocess.CalledProcessError(1, command)
        with mock.patch.object(manager.subprocess, "check_output", side_effect=describe):
            with self.assertRaisesRegex(ValueError, "无法读取部署配置的监听端口"):
                manager.import_model(self.prefix, self.source, "failed")
        self.assert_no_import("failed")
        self.assertFalse((self.prefix / manager.STATE_FILE).exists())
        self.assertEqual(self.database.read_bytes(), database_before)

    def test_uninstall_and_reinstall_keep_existing_ports_without_reallocating(self):
        with self.inspect():
            manager.import_model(self.prefix, self.source, "kept")
        config = self.prefix / "plugins/model/conf/kept.yaml"
        explicit = self.configuration("kept")
        explicit["execution_timeout"] = 3600
        manager.write_json(config, explicit)
        before = (self.prefix / "plugins/model/conf/kept.yaml").read_bytes()
        manager.uninstall("model", self.prefix)
        manager.install(self.package("model", "v2"), self.prefix)
        self.assertEqual((self.prefix / "plugins/model/conf/kept.yaml").read_bytes(), before)

    def test_duplicate_and_acoustic_instance_names_do_not_replace_existing_data(self):
        with self.inspect():
            manager.import_model(self.prefix, self.source, "existing")
        state_before = manager.load_state(self.prefix)
        metadata = self.prefix / "plugins/model/models/existing/model_info.json"
        before = metadata.read_bytes()
        with self.inspect() as inspect, self.assertRaisesRegex(ValueError, "目录已经存在"):
            manager.import_model(self.prefix, self.source, "existing")
        inspect.assert_not_called()
        self.assertEqual(metadata.read_bytes(), before)
        manager.install(self.package("acoustic"), self.prefix)
        acoustic = self.prefix / "plugins/acoustic/conf/acoustic.yaml"
        acoustic.write_text("instance_name: acoustic\n")
        with self.inspect(), self.assertRaisesRegex(ValueError, "已有插件实例重名"):
            manager.import_model(self.prefix, self.source, "acoustic")
        self.assert_no_import("acoustic")
        self.assertEqual(manager.load_state(self.prefix), state_before)
        self.assertEqual(acoustic.read_text(), "instance_name: acoustic\n")

    def test_configuration_publish_failure_rolls_back_package_and_preserves_database(self):
        database_before = self.database.read_bytes()
        original_replace = Path.replace

        def replace(path, target):
            if Path(target) == self.prefix / "plugins/model/conf/failed.yaml":
                raise OSError("注入配置发布失败")
            return original_replace(path, target)

        with self.inspect(), mock.patch.object(Path, "replace", new=replace):
            with self.assertRaisesRegex(OSError, "配置发布失败"):
                manager.import_model(self.prefix, self.source, "failed")
        self.assert_no_import("failed")
        self.assertEqual(self.database.read_bytes(), database_before)

    def test_native_inspection_failure_leaves_no_model_or_installation_state(self):
        before = self.database.read_bytes()
        with mock.patch.object(manager.subprocess, "check_output", side_effect=subprocess.CalledProcessError(1, "inspect")):
            with self.assertRaises(subprocess.CalledProcessError):
                manager.import_model(self.prefix, self.source, "invalid")
        self.assert_no_import("invalid")
        self.assertFalse((self.prefix / manager.STATE_FILE).exists())
        self.assertEqual(self.database.read_bytes(), before)

    def test_database_match_is_rechecked_before_publishing_import(self):
        def changed(command, **kwargs):
            if "--inspect" not in command:
                return self.describe(command, **kwargs)
            with sqlite3.connect(self.database) as connection:
                connection.execute("UPDATE plugin SET external_name='升级后的包' "
                                   "WHERE plugin_id='model.propogation.1'")
            return json.dumps(self.description)
        with mock.patch.object(manager.subprocess, "check_output", side_effect=changed):
            with self.assertRaisesRegex(ValueError, "静态目录.*变化"):
                manager.import_model(self.prefix, self.source, "raced")
        self.assert_no_import("raced")
        self.assertFalse((self.prefix / manager.STATE_FILE).exists())
        with sqlite3.connect(self.database) as connection:
            self.assertEqual(connection.execute("SELECT external_name FROM plugin "
                                                "WHERE plugin_id='model.propogation.1'").fetchone(), ("升级后的包",))

    def test_new_model_version_import_does_not_require_static_registration(self):
        before = self.database.read_bytes()
        self.metadata["model_version"] = "V9.0"
        (self.source / "model_info.json").write_text(json.dumps(self.metadata))
        self.description["version"] = "9.0"
        with self.inspect():
            result = manager.import_model(self.prefix, self.source, "new_version")
        self.assertEqual(result["version"], "9.0")
        self.assertEqual(self.database.read_bytes(), before)
        self.assertEqual(json.loads((self.prefix / "plugins/model/models/new_version/model_info.json").read_text()),
                         self.metadata)

    def test_new_duplicate_identity_is_rejected_before_publishing_import(self):
        def changed(command, **kwargs):
            if "--inspect" not in command:
                return self.describe(command, **kwargs)
            with sqlite3.connect(self.database) as connection:
                connection.execute(
                    "INSERT INTO plugin VALUES(?,?,'model','propogation',?,?)",
                    ("model.propogation.99", "另一个身份", "99", self.description["external_name"]))
            return json.dumps(self.description)
        with mock.patch.object(manager.subprocess, "check_output", side_effect=changed):
            with self.assertRaisesRegex(ValueError, "静态目录.*匹配不唯一"):
                manager.import_model(self.prefix, self.source, "raced")
        self.assert_no_import("raced")
        self.assertFalse((self.prefix / manager.STATE_FILE).exists())


class ModelDiscoveryContractTest(unittest.TestCase):
    package = ComponentContractTest.package

    def setUp(self):
        ModelImportContractTest.setUp(self)
        self.models = self.prefix / "plugins/model/models"
        self.models.mkdir(parents=True, exist_ok=True)

    configuration = ModelImportContractTest.configuration
    describe = ModelImportContractTest.describe
    inspect = ModelImportContractTest.inspect

    def add_model(self, name):
        destination = self.models / name
        shutil.copytree(self.source, destination)
        return destination

    def scan(self):
        return manager.discover_models(self.prefix, lambda: False)

    def test_discovers_original_package_once_and_preserves_disabled_configuration(self):
        package = self.add_model("ocean")
        metadata = (package / "model_info.json").read_bytes()
        database = self.database.read_bytes()
        with self.inspect():
            self.assertEqual(self.scan(), {"instances": ["ocean"], "errors": {}})
        self.assertEqual(self.configuration("ocean")["model_dir"], "plugins/model/models/ocean")
        self.assertEqual(self.configuration("ocean")["execution_timeout"], 1800)
        self.assertEqual(manager.load_state(self.prefix)["enabled_instances"], ["ocean"])
        self.verifier.assert_called_once()
        configuration = self.prefix / "plugins/model/conf/ocean.yaml"
        explicit = self.configuration("ocean")
        explicit["execution_timeout"] = 3600
        manager.write_json(configuration, explicit)
        original = configuration.read_bytes()
        state = manager.load_state(self.prefix)
        state["enabled_instances"] = []
        manager.save_state(self.prefix, state)
        with self.inspect() as native:
            self.assertEqual(self.scan(), {"instances": [], "errors": {}})
        native.assert_not_called()
        self.assertEqual(configuration.read_bytes(), original)
        self.assertEqual(manager.load_state(self.prefix)["enabled_instances"], [])
        self.assertEqual((package / "model_info.json").read_bytes(), metadata)
        self.assertEqual(self.database.read_bytes(), database)

    def test_discovery_writes_native_execution_timeout_without_a_script_default(self):
        self.execution_timeout = 2400
        self.add_model("native_timeout")
        with self.inspect():
            self.assertEqual(self.scan(), {"instances": ["native_timeout"], "errors": {}})
        self.assertEqual(self.configuration("native_timeout")["execution_timeout"], 2400)

    def test_bad_package_does_not_prevent_other_packages_and_can_be_repaired(self):
        self.add_model("bad")
        self.add_model("good")
        def describe(command, **kwargs):
            config = Path(next(value.split("=", 1)[1] for value in command if value.startswith("--config=")))
            if json.loads(config.read_text())["instance_name"] == "bad":
                raise subprocess.CalledProcessError(1, command, stderr="模型身份缺失")
            return self.describe(command, **kwargs)
        with mock.patch.object(manager.subprocess, "check_output", side_effect=describe):
            result = self.scan()
        self.assertEqual(result["instances"], ["good"])
        self.assertIn("模型身份缺失", result["errors"]["bad"])
        self.assertFalse((self.prefix / "plugins/model/conf/bad.yaml").exists())
        with self.inspect():
            self.assertEqual(self.scan(), {"instances": ["bad"], "errors": {}})
        self.assertNotEqual(self.configuration("bad")["endpoint"], self.configuration("good")["endpoint"])

    def test_failed_abi_verification_does_not_publish_or_enable(self):
        self.add_model("broken")
        self.verifier.side_effect = ValueError("算法导出符号缺失")
        with self.inspect():
            result = self.scan()
        self.assertIn("导出符号缺失", result["errors"]["broken"])
        self.assertFalse((self.prefix / "plugins/model/conf/broken.yaml").exists())
        self.assertNotIn("broken", manager.load_state(self.prefix)["enabled_instances"])
        self.assertEqual(list((self.prefix / "plugins/model/conf").glob(".discover-*")), [])

    def test_hidden_staging_directories_and_nested_packages_are_not_loaded(self):
        self.add_model(".pending")
        parent = self.models / "container"
        parent.mkdir()
        shutil.copytree(self.source, parent / "nested")
        with mock.patch.object(manager.subprocess, "check_output", side_effect=
                               subprocess.CalledProcessError(1, "inspect", stderr="包不完整")) as native:
            result = self.scan()
        self.assertEqual(result["instances"], [])
        self.assertEqual(set(result["errors"]), {"container"})
        self.assertEqual(native.call_count, 1)
        self.assertEqual(manager.load_state(self.prefix)["enabled_instances"], [])

    def test_component_removal_and_stop_request_do_not_create_configuration(self):
        self.add_model("ocean")
        with self.inspect() as native:
            self.assertEqual(manager.discover_models(self.prefix, lambda: True)["instances"], [])
            (self.prefix / "manifests/model.json").unlink()
            self.assertEqual(self.scan(), {"instances": [], "errors": {}})
        native.assert_not_called()

    def test_name_collision_and_links_are_rejected_without_overwriting(self):
        self.add_model("acoustic")
        existing = self.prefix / "plugins/acoustic/conf/acoustic.yaml"
        existing.parent.mkdir(parents=True)
        existing.write_text("现有配置")
        self.add_model("example")
        (self.models / "linked").symlink_to(self.source, target_is_directory=True)
        with self.inspect():
            result = self.scan()
        self.assertEqual(result["instances"], [])
        self.assertEqual(set(result["errors"]), {"acoustic", "example", "linked"})
        self.assertEqual(existing.read_text(), "现有配置")

    def test_configuration_publish_failure_restores_intent_and_keeps_package(self):
        self.add_model("failed")
        state = manager.load_state(self.prefix)
        state["enabled_instances"] = ["kept"]
        manager.save_state(self.prefix, state)
        original = Path.replace
        def replace(path, target):
            if Path(target) == self.prefix / "plugins/model/conf/failed.yaml":
                raise OSError("注入配置发布失败")
            return original(path, target)
        with self.inspect(), mock.patch.object(Path, "replace", new=replace):
            result = self.scan()
        self.assertIn("配置发布失败", result["errors"]["failed"])
        self.assertEqual(manager.load_state(self.prefix), state)
        self.assertTrue((self.models / "failed/model_info.json").is_file())
        self.assertFalse((self.prefix / "plugins/model/conf/failed.yaml").exists())

    def test_failed_state_write_does_not_publish_configuration(self):
        self.add_model("failed")
        original = manager.load_state(self.prefix)
        with self.inspect(), mock.patch.object(manager, "save_state", side_effect=OSError("状态写入失败")):
            result = self.scan()
        self.assertIn("状态写入失败", result["errors"]["failed"])
        self.assertEqual(manager.load_state(self.prefix), original)
        self.assertFalse((self.prefix / "plugins/model/conf/failed.yaml").exists())

    def test_identity_is_rechecked_after_verification(self):
        self.add_model("raced")
        def verify(*args, **kwargs):
            with sqlite3.connect(self.database) as connection:
                connection.execute("UPDATE plugin SET external_name='changed' WHERE plugin_id='model.propogation.1'")
        self.verifier.side_effect = verify
        with self.inspect():
            result = self.scan()
        self.assertIn("静态目录", result["errors"]["raced"])
        self.assertEqual(result["instances"], [])
        self.assertFalse((self.prefix / "plugins/model/conf/raced.yaml").exists())

    def test_concurrently_created_configuration_is_preserved(self):
        self.add_model("raced")
        path = self.prefix / "plugins/model/conf/raced.yaml"
        def verify(*args, **kwargs):
            path.write_text("用户在检查期间创建的配置")
        self.verifier.side_effect = verify
        with self.inspect():
            self.assertEqual(self.scan(), {"instances": [], "errors": {}})
        self.assertEqual(path.read_text(), "用户在检查期间创建的配置")
        self.assertNotIn("raced", manager.load_state(self.prefix)["enabled_instances"])


class FullBundleContractTest(unittest.TestCase):
    package = ComponentContractTest.package

    def setUp(self):
        ComponentContractTest.setUp(self)
        import process_groups
        self.addCleanup(mock.patch.stopall)

    def bundle(self, tag="v1", format_version=4, template_name="example.yaml"):
        root = self.root / ("bundle-" + tag)
        root.mkdir()
        build = {"version": "1.6.1", "system": platform.system(), "arch": platform.machine().lower(),
                 "build_mode": "release"}
        index = {"format_version": format_version, "build": build, "components": [], "files": []}
        shared = {}
        for component in ("platform", "acoustic", "model"):
            source = self.package(component, tag)
            manifest = json.loads((source / "package.json").read_text())
            if component != "model":
                if component == "platform":
                    config_name, config = "conf/platform.yaml", ROOT / "config/platform/example.platform.yaml"
                else:
                    config_name = f"plugins/{component}/conf/{template_name}"
                    config = ROOT / f"config/plugins/{component}/example.yaml"
                    if template_name != "example.yaml":
                        (source / f"plugins/{component}/conf/example.yaml").unlink()
                path = source / config_name
                path.parent.mkdir(parents=True, exist_ok=True)
                if component == "platform":
                    combined = config.read_text().split("\n---\n", 1)[0]
                    path.write_text("platform:\n" + combined.split("\nplatform:\n", 1)[1] + "\n")
                else:
                    shutil.copy2(config, path)
                manifest["files"] = [entry for entry in manifest["files"]
                                     if entry["path"] not in {config_name, f"plugins/{component}/conf/example.yaml"}]
                manifest["files"].append({"path": config_name, "sha256": manager.hash_file(path), "mode": 0o644})
            library = source / "lib/libshared.so.1"
            library.parent.mkdir()
            library.write_text("相同运行库")
            (library.parent / "libshared.so").symlink_to(library.name)
            manifest["files"].extend([
                {"path": "lib/libshared.so.1", "sha256": manager.hash_file(library), "mode": 0o644},
                {"path": "lib/libshared.so", "link": library.name}])
            manifest["build"] = build
            (source / "package.json").write_text(json.dumps(manifest))
            if format_version == 2:
                folder = root / "components" / component
                folder.parent.mkdir(exist_ok=True)
                source.rename(folder)
                manifest_path = folder / "package.json"
                component_path = f"components/{component}"
            else:
                for entry in manifest["files"]:
                    name = entry["path"]
                    destination = root / name
                    if name not in shared:
                        destination.parent.mkdir(parents=True, exist_ok=True)
                        shutil.copy2(source / name, destination, follow_symlinks=False)
                        shared[name] = entry
                    else:
                        self.assertEqual(shared[name], entry)
                component_path = f"manifests/{component}.json"
                manifest_path = root / component_path
                manifest_path.parent.mkdir(exist_ok=True)
                if format_version == 4:
                    manifest = {**manifest, "format_version": 2,
                                "files": [entry["path"] for entry in manifest["files"]]}
                    manifest.pop("build")
                manifest_path.write_text(json.dumps(manifest))
            index["components"].append({"component": component, "path": component_path,
                                        "manifest_sha256": manager.hash_file(manifest_path)})
        index["files"] = list(shared.values())
        (root / "install.sh").write_text("#!/bin/sh\n")
        index["files"].append({"path": "install.sh", "sha256": manager.hash_file(root / "install.sh"), "mode": 0o755})
        (root / "package.json").write_text(json.dumps(index))
        return root

    def install_bundle(self, source):
        with mock.patch.object(manager, "install_watchdog_service"):
            manager.install_bundle(source, self.prefix, "manual", self.command_dir)

    def test_entry_creation_failure_precedes_stopping_existing_processes(self):
        source = self.bundle()
        with mock.patch.object(Path, "symlink_to", side_effect=PermissionError("入口目录不可写")), \
             mock.patch.object(manager, "_stop_existing_installation") as stop:
            with self.assertRaisesRegex(PermissionError, "不可写"):
                manager.install_bundle(source, self.prefix, command_dir=self.command_dir)
        stop.assert_not_called()
        self.assertFalse((self.prefix / "manifests").exists())

    def test_data_log_config_and_management_links_survive_install_upgrade_and_purge(self):
        source = self.bundle()
        targets = {}
        for name in ("data", "logs", "conf", "manifests"):
            outside = self.root / ("outside-" + name)
            outside.mkdir()
            (self.prefix / name).symlink_to(outside, target_is_directory=True)
            targets[name] = outside
        state_target = self.root / "state.json"
        (self.prefix / manager.STATE_FILE).symlink_to(state_target)
        self.install_bundle(source)
        self.install_bundle(self.bundle("v2"))
        self.assertTrue((self.prefix / manager.STATE_FILE).is_symlink())
        self.assertTrue(json.loads(state_target.read_text())["bundle_installed"])
        self.assertTrue((targets["data"] / "db/plugin.db").is_file())
        self.assertTrue((targets["conf"] / "platform.yaml").is_file())
        before = (targets["data"] / "db/plugin.db").read_bytes()
        with mock.patch.object(manager, "_stop_existing_installation"):
            manager.uninstall_bundle(self.prefix, purge=True)
        self.assertEqual((targets["data"] / "db/plugin.db").read_bytes(), before)
        self.assertTrue(state_target.is_file())
        self.assertTrue((targets["manifests"] / "platform.json").is_file())

    def test_index_and_components_share_build_information_and_asset_ownership(self):
        source = self.bundle()
        index, paths = manager.load_bundle(source)
        self.assertEqual(set(paths), manager.COMPONENTS)
        self.assertEqual(index["build"]["build_mode"], "release")
        self.assertEqual(index["format_version"], 4)
        self.assertFalse((source / "components").exists())
        self.assertEqual({manager.package_root(path) for path in paths.values()}, {source})
        self.assertEqual(len(list(source.rglob("libshared.so.1"))), 1)
        for component, path in paths.items():
            compact = json.loads(path.read_text())
            self.assertEqual(compact["format_version"], 2)
            self.assertNotIn("build", compact)
            self.assertTrue(all(isinstance(name, str) for name in compact["files"]))
            expanded = manager.load_package(path)
            self.assertEqual(expanded["build"], index["build"])
            self.assertEqual(expanded["component"], component)
            self.assertTrue(all(isinstance(entry, dict) for entry in expanded["files"]))
        with self.assertRaisesRegex(ValueError, "全量"):
            manager.load_bundle(paths["acoustic"])

    def test_old_bundle_layout_remains_installable(self):
        source = self.bundle(format_version=2)
        index, paths = manager.load_bundle(source)
        self.assertEqual(index["format_version"], 2)
        self.assertEqual(paths["acoustic"], source / "components/acoustic")
        self.install_bundle(source)
        self.assertEqual(set(manager.manifests(self.prefix)), manager.COMPONENTS)
        self.assertEqual((self.prefix / "lib/libshared.so").readlink(), Path("libshared.so.1"))

    def test_version_3_upgrade_uses_compact_installed_ownership_and_retains_removal_intent(self):
        legacy = self.bundle("legacy", format_version=3)
        index, _ = manager.load_bundle(legacy)
        self.assertEqual(index["format_version"], 3)
        self.install_bundle(legacy)
        manager.uninstall("model", self.prefix)
        current = self.bundle("v2")
        self.install_bundle(current)
        self.assertEqual(set(manager.manifests(self.prefix)), {"platform", "acoustic"})
        manager.install_component(current, self.prefix, "model")
        for component, manifest in manager.manifests(self.prefix).items():
            expected = {"component", "files"}
            if component != "platform":
                expected.add("plugin_executable")
            if component == "acoustic":
                expected.add("config_root")
            self.assertEqual(set(manifest), expected)
        manager.uninstall("acoustic", self.prefix)
        self.assertTrue((self.prefix / "lib/libshared.so").exists())
        self.assertFalse((self.prefix / "plugins/acoustic/bin/algorithm").exists())

    def test_compact_component_rejects_missing_duplicate_or_repeated_metadata(self):
        source = self.bundle()
        index_path = source / "package.json"
        original_index = json.loads(index_path.read_text())
        manifest_path = source / "manifests/acoustic.json"
        original = json.loads(manifest_path.read_text())
        invalid = []
        duplicate = copy.deepcopy(original)
        duplicate["files"].append(duplicate["files"][0])
        invalid.append(duplicate)
        unknown = copy.deepcopy(original)
        unknown["files"].append("lib/unknown.so")
        invalid.append(unknown)
        build = copy.deepcopy(original)
        build["build"] = original_index["build"]
        invalid.append(build)
        for manifest in invalid:
            with self.subTest(manifest=manifest):
                manifest_path.write_text(json.dumps(manifest))
                index = copy.deepcopy(original_index)
                index["components"][1]["manifest_sha256"] = manager.hash_file(manifest_path)
                index_path.write_text(json.dumps(index))
                with mock.patch.object(manager, "_stop_existing_installation") as stop:
                    with self.assertRaises(ValueError):
                        manager.install_bundle(source, self.prefix, "manual", self.command_dir)
                    stop.assert_not_called()
        manifest_path.write_text(json.dumps(original))
        index = copy.deepcopy(original_index)
        index["components"][1]["manifest_sha256"] = manager.hash_file(manifest_path)
        index["build"]["arch"] = "wrong-architecture"
        index_path.write_text(json.dumps(index))
        with self.assertRaisesRegex(ValueError, "架构"):
            manager.load_bundle(source)

    def test_shared_runtime_library_survives_component_uninstall_and_reinstall(self):
        source = self.bundle()
        self.install_bundle(source)
        manager.uninstall("model", self.prefix)
        library = self.prefix / "lib/libshared.so"
        self.assertEqual(library.read_text(), "相同运行库")
        manager.install_component(source, self.prefix, "model")
        self.assertEqual(library.readlink(), Path("libshared.so.1"))
        self.assertEqual(len(list(self.prefix.rglob("libshared.so.1"))), 1)

    def test_local_script_edits_and_extra_files_are_installable_without_updating_checksums(self):
        source = self.bundle()
        index_path = source / "package.json"
        index = json.loads(index_path.read_text())
        manifest_path = source / "manifests/platform.json"
        manifest = json.loads(manifest_path.read_text())
        scripts = ("bin/dcpctl", "tools/site_adapter.py")
        for name in scripts:
            path = source / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text("原始脚本\n")
            index["files"].append({"path": name, "sha256": manager.hash_file(path), "mode": 0o755})
            manifest["files"].append(name)
            path.write_text("现场适配脚本\n")
        # 文件和组件清单均不更新发布摘要，安装入口本身也允许现场适配。
        manifest_path.write_text(json.dumps(manifest, indent=2))
        index_path.write_text(json.dumps(index))
        (source / "install.sh").write_text("#!/bin/sh\n# 现场适配\n")
        (source / "install.sh.bak").write_text("安装入口备份")
        (source / "现场说明.txt").write_text("部署说明")
        before = index_path.read_bytes()
        self.install_bundle(source)
        self.assertEqual(index_path.read_bytes(), before)
        self.assertFalse((self.prefix / "install.sh.bak").exists())
        self.assertFalse((self.prefix / "现场说明.txt").exists())
        installed = {entry["path"]: entry for entry in manager.manifests(self.prefix)["platform"]["files"]}
        for name in scripts:
            self.assertEqual((self.prefix / name).read_text(), "现场适配脚本\n")
            self.assertTrue(manager.matches(self.prefix / name, installed[name]))
        (self.prefix / "tools/site_adapter.py").write_text("安装后再次修改\n")
        manager.uninstall("platform", self.prefix)
        self.assertFalse((self.prefix / "bin/dcpctl").exists())
        self.assertEqual((self.prefix / "tools/site_adapter.py").read_text(), "安装后再次修改\n")

    def test_source_checksums_are_optional_for_all_supported_bundle_formats(self):
        for version in (2, 3, 4):
            with self.subTest(format_version=version):
                source = self.bundle(f"format-{version}", format_version=version)
                index_path = source / "package.json"
                index = json.loads(index_path.read_text())
                for component in index["components"]:
                    component.pop("manifest_sha256")
                    if version == 4:
                        continue
                    path = source / component["path"]
                    if path.is_dir():
                        path /= "package.json"
                    manifest = json.loads(path.read_text())
                    for entry in manifest["files"]:
                        entry.pop("sha256", None)
                    path.write_text(json.dumps(manifest))
                for entry in index["files"]:
                    if "sha256" in entry:
                        entry["sha256"] = "不再校验的旧摘要"
                index_path.write_text(json.dumps(index))
                self.install_bundle(source)
                self.assertEqual(set(manager.manifests(self.prefix)), manager.COMPONENTS)

    def test_legacy_installation_state_upgrades_without_source_digest_binding(self):
        source = self.bundle()
        self.install_bundle(source)
        path = self.prefix / manager.STATE_FILE
        state = manager.load_state(self.prefix)
        state.pop("bundle_installed")
        state.update(bundle_id="旧包摘要不再作为约束", bundle_components={})
        manager.write_json(path, state)
        before = path.read_bytes()
        loaded = manager.load_state(self.prefix)
        self.assertTrue(loaded["bundle_installed"])
        self.assertNotIn("bundle_id", loaded)
        self.assertEqual(path.read_bytes(), before)
        with mock.patch.object(manager, "install_watchdog_service"), \
             mock.patch.object(manager, "_validate_service_manager") as validate:
            manager.install_bundle(source, self.prefix)
        validate.assert_not_called()
        saved = json.loads(path.read_text())
        self.assertTrue(saved["bundle_installed"])
        self.assertNotIn("bundle_id", saved)
        self.assertNotIn("bundle_components", saved)

    def test_shared_payload_requires_complete_asset_index_and_ownership(self):
        source = self.bundle()
        original = json.loads((source / "package.json").read_text())
        missing = copy.deepcopy(original)
        missing["files"] = [entry for entry in missing["files"] if entry["path"] != "lib/libshared.so.1"]
        duplicate = copy.deepcopy(original)
        duplicate["files"].append(copy.deepcopy(duplicate["files"][0]))
        extra = copy.deepcopy(original)
        unowned = source / "unused.txt"
        unowned.write_text("未使用内容")
        extra["files"].append({"path": unowned.name, "sha256": manager.hash_file(unowned), "mode": 0o644})
        for value in (missing, duplicate, extra):
            with self.subTest(index=value):
                (source / "package.json").write_text(json.dumps(value))
                with mock.patch.object(manager, "_stop_existing_installation") as stop:
                    with self.assertRaises(ValueError):
                        manager.install_bundle(source, self.prefix, "manual", self.command_dir)
                    stop.assert_not_called()
        (source / "package.json").write_text(json.dumps(original))
        manager.load_bundle(source)
        self.install_bundle(source)
        self.assertFalse((self.prefix / unowned.name).exists())

    def test_component_manifest_cannot_escape_or_use_symlink(self):
        source = self.bundle()
        index = json.loads((source / "package.json").read_text())
        path = source / "manifests/acoustic.json"
        original = path.read_bytes()
        outside = self.root / "acoustic.json"
        outside.write_bytes(original)
        path.unlink()
        path.symlink_to(outside)
        with self.assertRaisesRegex(ValueError, "组件清单"):
            manager.load_bundle(source)
        path.unlink()
        path.write_bytes(original)
        index["components"][1]["path"] = "manifests/platform.json"
        (source / "package.json").write_text(json.dumps(index))
        with self.assertRaisesRegex(ValueError, "组件清单路径"):
            manager.load_bundle(source)

    def test_invalid_or_incomplete_index_fails_before_stop_or_write(self):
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
        value["build"]["build_mode"] = "other"
        malformed.append(value)
        value = copy.deepcopy(original)
        value["files"][0]["path"] = ""
        malformed.append(value)
        for value in malformed:
            (source / "package.json").write_text(json.dumps(value))
            with mock.patch.object(manager, "_stop_existing_installation") as stop:
                with self.assertRaises(ValueError): manager.install_bundle(source, self.prefix, "manual", self.command_dir)
                stop.assert_not_called()
            self.assertFalse((self.prefix / "db").exists())
        (source / "package.json").write_text(json.dumps(original))
        (source / "install.sh").unlink()
        with self.assertRaisesRegex(ValueError, "包文件缺失"):
            manager.load_bundle(source)

    def test_first_install_enables_acoustic_and_keeps_model_unconfigured(self):
        source = self.bundle()
        self.install_bundle(source)
        self.assertEqual(set(manager.manifests(self.prefix)), manager.COMPONENTS)
        state = manager.load_state(self.prefix)
        self.assertEqual(state["enabled_instances"], ["acoustic"])
        self.assertEqual(state["service_manager"], "manual")
        self.assertTrue(state["bundle_installed"])
        self.assertNotIn("bundle_id", state)
        self.assertNotIn("bundle_components", state)
        self.assertEqual((self.prefix / "plugins/acoustic/conf/acoustic.yaml").read_bytes(),
                         (ROOT / "config/plugins/acoustic/example.yaml").read_bytes())
        self.assertIn("role: combined", (self.prefix / "conf/platform.yaml").read_text())
        self.assertFalse((self.prefix / "plugins/model/conf").exists())
        self.assertNotIn("model_ports", state)

    def test_first_install_accepts_legacy_plugin_template(self):
        self.install_bundle(self.bundle(template_name="plugin.yaml"))
        self.assertEqual((self.prefix / "plugins/acoustic/conf/acoustic.yaml").read_bytes(),
                         (ROOT / "config/plugins/acoustic/example.yaml").read_bytes())
        self.assertEqual(manager.load_state(self.prefix)["enabled_instances"], ["acoustic"])

    def test_public_installer_uses_parent_directory_and_preserves_internal_root_semantics(self):
        source = self.root / "source"
        for arguments, expected in (([], Path("/opt/dcp")),
                                    (["--prefix", str(self.root / "custom")], self.root / "custom/dcp")):
            with self.subTest(arguments=arguments), \
                 mock.patch.object(sys, "argv", ["component_manager.py", "install-bundle", "--source", str(source),
                                                "--command-dir", str(self.command_dir), *arguments]), \
                 mock.patch.object(manager, "install_bundle") as install:
                self.assertEqual(manager.main(), 0)
                install.assert_called_once_with(source, expected, None, self.command_dir)
        self.assertEqual(manager.bundle_install_root(self.root / "custom"), self.root / "custom/dcp")

    def test_existing_installation_root_is_rejected_as_parent_before_stop(self):
        self.install_bundle(self.bundle())
        with mock.patch.object(manager, "_stop_existing_installation") as stop:
            with self.assertRaisesRegex(ValueError, f"请使用 --prefix {self.root}"):
                manager.bundle_install_root(self.prefix)
            stop.assert_not_called()
        self.assertFalse((self.prefix / "dcp").exists())

    def test_command_entry_is_created_and_upgrade_reuses_saved_directory(self):
        self.install_bundle(self.bundle())
        entry = self.command_dir / "dcpctl"
        self.assertTrue(entry.is_symlink())
        self.assertEqual(entry.readlink(), self.prefix / "bin/dcpctl")
        self.assertEqual(manager.load_state(self.prefix)["command_entry"], str(entry))
        inode = entry.lstat().st_ino
        with mock.patch.object(manager, "install_watchdog_service"):
            manager.install_bundle(self.bundle("v2"), self.prefix, "manual")
        self.assertEqual(entry.lstat().st_ino, inode)
        self.assertEqual(manager.load_state(self.prefix)["command_entry"], str(entry))

    def test_command_entry_defaults_match_privilege_without_writing_system_directories(self):
        state = manager.load_state(self.prefix)
        with mock.patch.object(manager, "validate_command_entry"), \
             mock.patch.object(manager.os, "geteuid", return_value=0):
            self.assertEqual(manager.command_entry_path(self.prefix, state, None), Path("/usr/local/bin/dcpctl"))
        with mock.patch.object(manager.os, "geteuid", return_value=1000), \
             mock.patch.object(manager.Path, "home", return_value=self.root):
            self.assertEqual(manager.command_entry_path(self.prefix, state, None), self.root / ".local/bin/dcpctl")

    def test_conflicting_command_entry_fails_before_stopping_old_project(self):
        source = self.bundle()
        self.command_dir.mkdir()
        entry = self.command_dir / "dcpctl"
        for kind in ("file", "other-installation"):
            with self.subTest(kind=kind):
                if kind == "file":
                    entry.write_text("管理员命令")
                else:
                    entry.symlink_to(self.root / "other/bin/dcpctl")
                with mock.patch.object(manager, "_stop_existing_installation") as stop:
                    with self.assertRaisesRegex(ValueError, "拒绝覆盖"):
                        manager.install_bundle(source, self.prefix, "manual", self.command_dir)
                    stop.assert_not_called()
                self.assertFalse((self.prefix / "db").exists())
                if kind == "file":
                    self.assertEqual(entry.read_text(), "管理员命令")
                else:
                    self.assertEqual(entry.readlink(), self.root / "other/bin/dcpctl")
                entry.unlink()

    def test_changing_command_directory_retires_only_owned_old_link_and_rolls_back(self):
        self.install_bundle(self.bundle())
        old = self.command_dir / "dcpctl"
        new_directory = self.root / "new-commands"
        updated = self.bundle("v2")
        with mock.patch.object(manager, "save_state", side_effect=OSError("注入入口状态失败")), \
             mock.patch.object(manager, "install_watchdog_service"):
            with self.assertRaises(OSError):
                manager.install_bundle(updated, self.prefix, "manual", new_directory)
        self.assertEqual(old.readlink(), self.prefix / "bin/dcpctl")
        self.assertFalse((new_directory / "dcpctl").is_symlink())
        self.assertEqual(manager.load_state(self.prefix)["command_entry"], str(old))
        self.assertEqual((self.prefix / "plugins/acoustic/bin/algorithm").read_text(), "v1")
        with mock.patch.object(manager, "install_watchdog_service"):
            manager.install_bundle(updated, self.prefix, "manual", new_directory)
        self.assertFalse(old.is_symlink())
        self.assertEqual((new_directory / "dcpctl").readlink(), self.prefix / "bin/dcpctl")

    def test_modified_saved_entry_is_preserved_and_blocks_upgrade_before_stop(self):
        self.install_bundle(self.bundle())
        entry = self.command_dir / "dcpctl"
        entry.unlink()
        entry.symlink_to(self.root / "other-installation/bin/dcpctl")
        with mock.patch.object(manager, "_stop_existing_installation") as stop:
            with self.assertRaisesRegex(ValueError, "拒绝覆盖"):
                manager.install_bundle(self.bundle("v2"), self.prefix, "manual", self.root / "new-commands")
            stop.assert_not_called()
        self.assertEqual(entry.readlink(), self.root / "other-installation/bin/dcpctl")
        self.assertEqual((self.prefix / "plugins/acoustic/bin/algorithm").read_text(), "v1")

    def test_command_entry_failure_rolls_back_files_database_and_state(self):
        source = self.bundle()
        original = Path.symlink_to
        def reject_command(path, target, *arguments, **keywords):
            if path.name == "dcpctl":
                raise OSError("注入命令入口创建失败")
            return original(path, target, *arguments, **keywords)
        with mock.patch.object(Path, "symlink_to", reject_command):
            with self.assertRaisesRegex(OSError, "命令入口"):
                self.install_bundle(source)
        self.assertFalse((self.prefix / manager.STATE_FILE).exists())
        self.assertFalse((self.prefix / "data/db/plugin.db").exists())
        self.assertFalse((self.command_dir / "dcpctl").is_symlink())
        self.assertEqual(manager.manifests(self.prefix), {})

    def test_database_commit_failure_restores_command_entry_and_previous_installation(self):
        self.install_bundle(self.bundle())
        old = self.command_dir / "dcpctl"
        new_directory = self.root / "new-commands"
        updated = self.bundle("v2")
        connect = sqlite3.connect
        class FailingCommit(sqlite3.Connection):
            def commit(self):
                raise sqlite3.OperationalError("注入入口事务提交失败")
        with mock.patch.object(manager.sqlite3, "connect", side_effect=lambda *a, **kw: connect(*a, factory=FailingCommit, **kw)):
            with self.assertRaises(sqlite3.OperationalError):
                manager.install_bundle(updated, self.prefix, "manual", new_directory)
        self.assertEqual(old.readlink(), self.prefix / "bin/dcpctl")
        self.assertFalse((new_directory / "dcpctl").is_symlink())
        self.assertEqual(manager.load_state(self.prefix)["command_entry"], str(old))
        self.assertEqual((self.prefix / "plugins/acoustic/bin/algorithm").read_text(), "v1")

    def test_legacy_intent_migration_ignores_both_configuration_template_names(self):
        self.install_bundle(self.bundle(format_version=3))
        (self.prefix / manager.STATE_FILE).unlink()
        legacy_model_conf = self.prefix / "plugins/model/conf/plugin.yaml"
        legacy_model_conf.parent.mkdir(parents=True)
        legacy_model_conf.write_text("模板")
        self.install_bundle(self.bundle("v2"))
        self.assertEqual(manager.load_state(self.prefix)["enabled_instances"], ["acoustic"])

    def test_invalid_command_entry_state_is_rejected_without_external_changes(self):
        state = manager.load_state(self.prefix)
        for entry in ("relative/dcpctl", str(self.root / "other-command"), str(self.root / "../dcpctl"), "\n/dcpctl"):
            with self.subTest(entry=entry):
                state["command_entry"] = entry
                with self.assertRaisesRegex(ValueError, "命令入口"):
                    manager.save_state(self.prefix, state)
        self.assertFalse((self.prefix / manager.STATE_FILE).exists())

    def test_global_command_link_resolves_real_installation_root(self):
        binary = self.prefix / "bin/dcpctl"
        binary.parent.mkdir()
        shutil.copy2(ROOT / "scripts/deploy/dcpctl", binary)
        binary.chmod(0o755)
        tool = self.prefix / "tools/process_control.py"
        tool.parent.mkdir()
        tool.write_text("import json, sys\nprint(json.dumps(sys.argv[1:]))\n")
        self.command_dir.mkdir()
        entry = self.command_dir / "dcpctl"
        entry.symlink_to(binary)
        environment = {**os.environ, "PATH": str(self.command_dir) + os.pathsep + os.environ.get("PATH", "")}
        result = subprocess.run(["dcpctl", "status"], env=environment, capture_output=True, text=True, check=True)
        self.assertEqual(json.loads(result.stdout), ["--prefix", str(self.prefix), "status"])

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

    def test_component_reinstall_accepts_different_bundle(self):
        source = self.bundle()
        self.install_bundle(source)
        manager.uninstall("model", self.prefix)
        manager.install_component(self.bundle("v2"), self.prefix, "model")
        self.assertIn("model", manager.manifests(self.prefix))
        self.assertEqual((self.prefix / "plugins/model/bin/algorithm").read_text(), "v2")
        self.assertEqual(manager.load_state(self.prefix)["removed_components"], [])
        self.assertEqual(manager.load_state(self.prefix)["enabled_instances"], ["acoustic"])

    def test_state_failure_rolls_back_files_default_instance_and_database(self):
        with mock.patch.object(manager, "save_state", side_effect=OSError("注入状态提交失败")):
            with self.assertRaises(OSError): self.install_bundle(self.bundle())
        self.assertFalse((self.prefix / ".dcp-installation.json").exists())
        self.assertFalse((self.prefix / "data/db/plugin.db").exists())
        self.assertFalse((self.prefix / "plugins/acoustic/conf/acoustic.yaml").exists())
        self.assertEqual(manager.manifests(self.prefix), {})
        self.assertFalse((self.prefix / "plugins/acoustic/bin/algorithm").exists())
        self.assertFalse((self.command_dir / "dcpctl").is_symlink())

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
             mock.patch.object(manager, "install_watchdog_service", side_effect=assert_unlocked):
            manager.install_bundle(source, self.prefix, "manual", self.command_dir)

    def test_default_install_does_not_require_systemd_or_start_any_process(self):
        with mock.patch.object(manager.os, "geteuid", return_value=1000), \
             mock.patch.object(manager.subprocess, "run") as run, \
             mock.patch.object(manager, "install_watchdog_service") as service:
            manager.install_bundle(self.bundle(), self.prefix, command_dir=self.command_dir)
        run.assert_not_called()
        service.assert_not_called()
        self.assertEqual(manager.load_state(self.prefix)["service_manager"], "manual")
        self.assertTrue((self.command_dir / "dcpctl").is_symlink())

    def test_install_does_not_call_startup_even_if_systemd_would_fail(self):
        with mock.patch.object(manager, "install_watchdog_service", side_effect=OSError("systemd 不可用")) as service:
            self.install_bundle(self.bundle())
        service.assert_not_called()
        self.assertTrue(manager.load_state(self.prefix)["bundle_installed"])

    def test_public_package_entry_rejects_old_split_commands(self):
        for arguments in (("platform", "release"), ("plugin", "acoustic", "release")):
            result = subprocess.run([sys.executable, str(ROOT / "scripts/build/package.py"), *arguments],
                                    capture_output=True, text=True)
            self.assertEqual(result.returncode, 2)
            self.assertIn("只允许一个构建模式", result.stderr)

    def test_package_creates_one_full_archive_and_indexed_components(self):
        workspace = self.root / "workspace"
        build = workspace / "build/release"
        build.mkdir(parents=True)
        metadata = {"version": "1.6.1", "system": platform.system(), "arch": platform.machine().lower()}
        (build / "dcp-build-metadata.json").write_text(json.dumps(metadata))
        installer = workspace / "scripts/deploy/install.sh"
        installer.parent.mkdir(parents=True)
        shutil.copy2(ROOT / "scripts/deploy/install.sh", installer)
        calls = []
        def prepare(component, configured, stage, values):
            self.assertEqual(configured, build)
            stage.mkdir(parents=True)
            calls.append(component)
            files = {"lib/libshared.so.1": "运行时共用库"}
            if component == "platform":
                files["tools/component_manager.py"] = "print('工具')"
            manifest = {"format_version": 1, "component": component, "build": values, "files": []}
            for name, content in files.items():
                path = stage / name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text(content)
                manifest["files"].append({"path": name, "sha256": manager.hash_file(path), "mode": 0o644})
            return manifest
        with mock.patch.object(packaging, "ROOT", workspace), \
             mock.patch.object(packaging, "check_package_tools"), \
             mock.patch.object(packaging, "prepare_component", side_effect=prepare):
            archive = packaging.package("release")
        self.assertEqual(calls, ["platform", "acoustic", "model"])
        self.assertEqual(archive.name, "dcp-1.6.1-linux-" + platform.machine().lower() + "-release.tar.gz")
        self.assertEqual(set(path.name for path in archive.parent.iterdir()), {archive.name, archive.name + ".sha256"})
        extracted = self.root / "extracted"
        with tarfile.open(archive) as stream:
            stream.extractall(extracted, filter="data")
        bundle = extracted / archive.name.removesuffix(".tar.gz")
        index, sources = manager.load_bundle(bundle)
        self.assertEqual(index["build"]["build_mode"], "release")
        self.assertEqual(index["format_version"], 4)
        self.assertEqual(set(sources), manager.COMPONENTS)
        self.assertEqual(len(list(bundle.rglob("libshared.so.1"))), 1)
        self.assertEqual(len(list(bundle.rglob("component_manager.py"))), 1)
        self.assertFalse((bundle / "components").exists())
        self.assertFalse((bundle / "uninstall.sh").exists())
        for path in sources.values():
            manifest = json.loads(path.read_text())
            self.assertEqual(set(manifest), {"format_version", "component", "files"})
            self.assertTrue(all(isinstance(name, str) for name in manifest["files"]))
        self.assertEqual((archive.parent / (archive.name + ".sha256")).read_text().split()[0], manager.hash_file(archive))

    def test_package_shared_asset_conflict_preserves_previous_archive_and_cleans_staging(self):
        for conflict in ("content", "mode"):
            with self.subTest(conflict=conflict):
                workspace = self.root / conflict
                build = workspace / "build/release"
                build.mkdir(parents=True)
                metadata = {"version": "1.6.1", "system": platform.system(), "arch": platform.machine().lower()}
                (build / "dcp-build-metadata.json").write_text(json.dumps(metadata))
                output = workspace / "build/dist"
                output.mkdir()
                archive = output / f"dcp-1.6.1-linux-{platform.machine().lower()}-release.tar.gz"
                checksum = output / (archive.name + ".sha256")
                archive.write_bytes(b"previous-archive")
                checksum.write_bytes(b"previous-checksum")
                calls = []

                def prepare(component, configured, stage, values):
                    self.assertEqual(configured, build)
                    calls.append(component)
                    library = stage / "lib/libshared.so.1"
                    library.parent.mkdir(parents=True)
                    content = "不一致的运行库" if conflict == "content" and component == "acoustic" else "共用运行库"
                    library.write_text(content)
                    mode = 0o755 if conflict == "mode" and component == "acoustic" else 0o644
                    library.chmod(mode)
                    return {"format_version": 1, "component": component, "build": values,
                            "files": [{"path": "lib/libshared.so.1", "sha256": manager.hash_file(library),
                                       "mode": mode}]}

                with mock.patch.object(packaging, "ROOT", workspace), \
                     mock.patch.object(packaging, "check_package_tools"), \
                     mock.patch.object(packaging, "prepare_component", side_effect=prepare):
                    with self.assertRaisesRegex(ValueError, "共享资产内容不一致"):
                        packaging.package("release")
                self.assertEqual(calls, ["platform", "acoustic"])
                self.assertEqual(archive.read_bytes(), b"previous-archive")
                self.assertEqual(checksum.read_bytes(), b"previous-checksum")
                self.assertEqual({path.name for path in output.iterdir()}, {archive.name, checksum.name})


class LegacyServiceRetirementTest(unittest.TestCase):
    setUp = ComponentContractTest.setUp

    def prepare_services(self, commands):
        directory = self.root / "systemd"
        directory.mkdir()
        self.units = {}
        self.calls = []
        for name, command in commands.items():
            path = directory / name
            path.write_text("[Unit]\n[Service]\nExecStart=" + command + "\n")
            self.units[name] = path
        is_dir = Path.is_dir
        self.addCleanup(mock.patch.stopall)
        mock.patch.object(manager.os, "geteuid", return_value=0).start()
        mock.patch.object(Path, "is_dir", lambda path: True if path == Path("/run/systemd/system") else is_dir(path)).start()
        return mock.patch.object(manager.subprocess, "run", side_effect=self.systemctl)

    def systemctl(self, command, **_options):
        self.calls.append(command)
        output = ""
        if command[1] in {"list-units", "list-unit-files"}:
            output = "\n".join(name + " enabled" for name in self.units)
        elif command[1] == "show":
            output = str(self.units[command[2]])
        return subprocess.CompletedProcess(command, 0, output, "")

    def test_cleanup_removes_owned_old_services_but_preserves_other_services(self):
        commands = {"dcp.service": f"{self.prefix}/bin/start.sh standalone",
                    "dcp-platform.service": f'"{self.prefix}/bin/dcpctl" platform run',
                    "dcp-plugin@.service": f'"{self.prefix}/bin/dcpctl" plugin run %i',
                    "dcp-plugin@acoustic.service": f'"{self.prefix}/bin/dcpctl" plugin run acoustic',
                    "dcp-watchdog.service": f'"{self.prefix}/bin/dcpctl" watchdog run',
                    "another.service": f'"{self.prefix}/bin/dcpctl" start all'}
        with self.prepare_services(commands):
            manager._retire_legacy_services(self.prefix)
        for name, path in self.units.items():
            if name in {"dcp-watchdog.service", "another.service"}:
                self.assertTrue(path.exists())
                continue
            self.assertFalse(path.exists())
            disable = ["systemctl", "disable"]
            if name != "dcp-plugin@.service":
                disable.append("--now")
                self.assertIn(["systemctl", "reset-failed", name], self.calls)
            self.assertIn(disable + [name], self.calls)
        self.assertEqual(self.calls.count(["systemctl", "daemon-reload"]), 4)

    def test_legacy_unit_identity_accepts_quoted_unquoted_and_aliased_paths(self):
        unit = self.root / "dcp.service"
        alias = self.root / "installation alias"
        alias.symlink_to(self.prefix, target_is_directory=True)
        for command in (f"{self.prefix}/bin/dcpctl start standalone -d",
                        f'"{alias}/bin/start.sh" standalone'):
            unit.write_text("[Service]\nExecStart=" + command + "\n")
            self.assertTrue(manager._owns_legacy_unit(self.prefix, unit))

    def test_cleanup_preserves_foreign_ambiguous_or_linked_old_units(self):
        with self.prepare_services({"dcp.service": '"/another/installation/bin/dcpctl" start all',
                                    "dcp-platform.service": f'"{self.prefix}/bin/dcpctl" start all\nExecStart=/bin/true',
                                    "dcp-plugin@acoustic.service": f'"{self.prefix}/bin/dcpctl" plugin run acoustic'}):
            link = self.units["dcp-plugin@acoustic.service"]
            content = link.read_bytes()
            target = self.root / "external.service"
            link.rename(target)
            link.symlink_to(target)
            manager._retire_legacy_services(self.prefix)
        self.assertTrue(all(path.exists() for path in self.units.values()))
        self.assertEqual(target.read_bytes(), content)
        self.assertFalse(any(command[1] in {"disable", "reset-failed", "daemon-reload"} for command in self.calls))

    def test_stop_failure_keeps_the_definition_and_does_not_reset_or_delete(self):
        with self.prepare_services({"dcp.service": f"{self.prefix}/bin/start.sh standalone"}) as run:
            def fail_stop(command, **options):
                if command[1] == "disable":
                    raise subprocess.CalledProcessError(1, command)
                return self.systemctl(command, **options)
            run.side_effect = fail_stop
            with self.assertRaises(subprocess.CalledProcessError):
                manager._retire_legacy_services(self.prefix)
        self.assertTrue(self.units["dcp.service"].exists())
        self.assertNotIn(["systemctl", "reset-failed", "dcp.service"], self.calls)

    def test_unit_replacement_during_stop_is_preserved(self):
        with self.prepare_services({"dcp.service": f"{self.prefix}/bin/start.sh standalone"}) as run:
            def replace_unit(command, **options):
                if command[1] == "disable":
                    self.units["dcp.service"].write_text("[Service]\nExecStart=/another/bin/dcpctl start all\n")
                return self.systemctl(command, **options)
            run.side_effect = replace_unit
            with self.assertRaisesRegex(ValueError, "旧服务定义已变化"):
                manager._retire_legacy_services(self.prefix)
        self.assertIn("/another/bin/dcpctl", self.units["dcp.service"].read_text())
        self.assertNotIn(["systemctl", "reset-failed", "dcp.service"], self.calls)


class BundleUninstallContractTest(unittest.TestCase):
    package = ComponentContractTest.package
    bundle = FullBundleContractTest.bundle
    install_bundle = FullBundleContractTest.install_bundle

    def setUp(self):
        FullBundleContractTest.setUp(self)
        self.unit = self.root / "systemd/dcp-watchdog.service"
        unit_patch = mock.patch.object(manager, "WATCHDOG_UNIT", self.unit)
        unit_patch.start()
        self.addCleanup(unit_patch.stop)
        stop_patch = mock.patch.object(manager, "_stop_existing_installation")
        self.stop = stop_patch.start()
        self.addCleanup(stop_patch.stop)
        self.source = self.bundle()
        self.install_bundle(self.source)
        self.stop.reset_mock()

    def create_service(self, owner=None):
        self.unit.parent.mkdir()
        self.unit.write_text(f'[Service]\nExecStart="{owner or self.prefix}/bin/dcpctl" watchdog run\n')
        return mock.patch.object(manager.os, "geteuid", return_value=0)

    def test_metadata_changed_during_stop_is_revalidated_before_asset_deletion(self):
        manifest_path = self.prefix / "manifests/platform.json"
        original_asset = self.prefix / "tools/shared.txt"
        original_content = original_asset.read_bytes()
        def replace_manifest(_prefix):
            manifest = json.loads(manifest_path.read_text())
            manifest["files"].append({"path": "../outside", "sha256": "a" * 64, "mode": 0o644})
            manager.write_json(manifest_path, manifest)
        self.stop.side_effect = replace_manifest
        with self.assertRaisesRegex(ValueError, "路径非法"):
            manager.uninstall_bundle(self.prefix)
        self.assertEqual(original_asset.read_bytes(), original_content)
        self.assertTrue((self.prefix / manager.STATE_FILE).exists())
        self.assertTrue((self.command_dir / "dcpctl").is_symlink())

    def test_default_uninstall_deduplicates_assets_preserves_data_and_reinstalls(self):
        instance = self.prefix / "plugins/acoustic/conf/acoustic.yaml"
        instance.write_text(instance.read_text() + "\n# 用户配置\n")
        database = (self.prefix / "data/db/plugin.db").read_bytes()
        for name in ("data/environment.nc", "models/custom/model_info.json", "logs/kept.log", "run/old.pid"):
            path = self.prefix / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text("用户内容")
        removed = []
        original = Path.unlink
        def record(path, *args, **kwargs):
            if path.is_relative_to(self.prefix):
                removed.append(path.relative_to(self.prefix).as_posix())
            return original(path, *args, **kwargs)
        with mock.patch.object(Path, "unlink", record):
            result = manager.uninstall_bundle(self.prefix)
        self.stop.assert_called_once_with(self.prefix)
        self.assertEqual(removed.count("lib/libshared.so.1"), 1)
        self.assertEqual(result["purged"], False)
        self.assertIn("conf", result["preserved"])
        self.assertFalse((self.command_dir / "dcpctl").is_symlink())
        self.assertFalse((self.prefix / manager.STATE_FILE).exists())
        self.assertFalse((self.prefix / "manifests").exists())
        self.assertTrue((self.prefix / ".dcp-lifecycle.lock").is_file())
        self.assertTrue((self.prefix / ".dcp-watchdog.lock").is_file())
        self.assertFalse((self.prefix / "lib").exists())
        self.assertFalse((self.prefix / "tools").exists())
        self.assertEqual((self.prefix / "data/db/plugin.db").read_bytes(), database)
        self.assertIn("用户配置", instance.read_text())
        self.install_bundle(self.source)
        self.assertIn("用户配置", instance.read_text())
        self.assertEqual(manager.load_state(self.prefix)["enabled_instances"], ["acoustic"])
        self.assertEqual(set(manager.manifests(self.prefix)), manager.COMPONENTS)

    def test_default_preserves_modified_unregistered_files_and_directory_links(self):
        modified = self.prefix / "tools/shared.txt"
        modified.write_text("管理员改动")
        extra = self.prefix / "tools/custom.py"
        extra.write_text("自有工具")
        empty = self.prefix / "tools/admin-empty"
        empty.mkdir()
        extra_empty = self.prefix / "admin-empty"
        extra_empty.mkdir()
        outside = self.root / "outside"
        outside.mkdir()
        (outside / "kept").write_text("外部数据")
        (self.prefix / "external").symlink_to(outside, target_is_directory=True)
        result = manager.uninstall_bundle(self.prefix)
        self.assertEqual(modified.read_text(), "管理员改动")
        self.assertEqual(extra.read_text(), "自有工具")
        self.assertTrue(empty.is_dir())
        self.assertTrue(extra_empty.is_dir())
        self.assertTrue((self.prefix / "external").is_symlink())
        self.assertEqual((outside / "kept").read_text(), "外部数据")
        self.assertIn("external", result["preserved"])

    def test_default_uninstall_preserves_permission_only_changes(self):
        modified = self.prefix / "tools/shared.txt"
        modified.chmod(0o755)
        manager.uninstall_bundle(self.prefix)
        self.assertEqual(modified.read_text(), "相同公共资产")
        self.assertEqual(modified.stat().st_mode & 0o777, 0o755)

    def test_purge_removes_root_and_data_without_following_directory_links(self):
        outside = self.root / "outside"
        outside.mkdir()
        (outside / "kept").write_text("外部数据")
        (self.prefix / "external").symlink_to(outside, target_is_directory=True)
        (self.prefix / "custom.txt").write_text("显式清理")
        result = manager.uninstall_bundle(self.prefix, purge=True)
        self.assertEqual(result, {"uninstalled": True, "purged": True, "prefix": str(self.prefix), "preserved": []})
        self.assertFalse(self.prefix.exists())
        self.assertEqual((outside / "kept").read_text(), "外部数据")
        self.assertFalse((self.command_dir / "dcpctl").is_symlink())
        self.assertEqual(list(self.root.glob(".dcp-purge-*")), [])

    def test_purge_does_not_touch_concurrently_recreated_installation_root(self):
        original = manager.shutil.rmtree
        def remove_quarantine(path, *args, **kwargs):
            if Path(path).name.startswith(".dcp-purge-"):
                self.prefix.mkdir()
                (self.prefix / "new-installation.txt").write_text("新安装")
            return original(path, *args, **kwargs)
        with mock.patch.object(manager.shutil, "rmtree", remove_quarantine):
            manager.uninstall_bundle(self.prefix, purge=True)
        self.assertEqual((self.prefix / "new-installation.txt").read_text(), "新安装")

    def test_purge_cleanup_failure_reports_quarantine_and_keeps_external_data(self):
        original = manager.shutil.rmtree
        def reject_quarantine(path, *args, **kwargs):
            if Path(path).name.startswith(".dcp-purge-"):
                raise OSError("注入最终清理失败")
            return original(path, *args, **kwargs)
        with mock.patch.object(manager.shutil, "rmtree", reject_quarantine):
            with self.assertRaisesRegex(OSError, "安装已卸载并停止.*残留目录"):
                manager.uninstall_bundle(self.prefix, purge=True)
        self.assertFalse(self.prefix.exists())
        leftovers = list(self.root.glob(".dcp-purge-*/installation"))
        self.assertEqual(len(leftovers), 1)
        self.assertTrue((leftovers[0] / manager.STATE_FILE).exists())

    def test_stop_failure_and_still_alive_record_leave_assets_untouched(self):
        self.stop.side_effect = ValueError("仍在排空")
        with self.assertRaisesRegex(ValueError, "仍在排空"):
            manager.uninstall_bundle(self.prefix)
        self.stop.side_effect = None
        with mock.patch.object(manager, "alive_record", return_value=self.prefix / "run/live.pid"):
            with self.assertRaisesRegex(ValueError, "尚未实际退出"):
                manager.uninstall_bundle(self.prefix)
        self.assertTrue((self.prefix / manager.STATE_FILE).exists())
        self.assertEqual((self.prefix / "tools/shared.txt").read_text(), "相同公共资产")
        self.assertTrue((self.command_dir / "dcpctl").is_symlink())

    def test_lifecycle_lock_conflict_fails_before_stop(self):
        with manager.lifecycle_lock(self.prefix):
            with self.assertRaises(BlockingIOError):
                manager.uninstall_bundle(self.prefix)
        self.stop.assert_not_called()
        self.assertTrue((self.prefix / manager.STATE_FILE).exists())

    def test_watchdog_singleton_conflict_after_stop_prevents_file_deletion(self):
        with manager.singleton(self.prefix):
            with self.assertRaisesRegex(ValueError, "已有看门狗"):
                manager.uninstall_bundle(self.prefix)
        self.stop.assert_called_once_with(self.prefix)
        self.assertTrue((self.prefix / manager.STATE_FILE).exists())

    def test_stop_is_outside_file_lock_and_purge_holds_both_lock_inodes_until_commit(self):
        def stop(prefix):
            with manager.lifecycle_lock(prefix):
                pass
        self.stop.side_effect = stop
        original = Path.rename
        def rename(path, target):
            if path == self.prefix:
                with self.assertRaises(BlockingIOError):
                    with manager.lifecycle_lock(path):
                        pass
                with self.assertRaisesRegex(ValueError, "已有看门狗"):
                    with manager.singleton(path):
                        pass
            return original(path, target)
        with mock.patch.object(Path, "rename", rename):
            manager.uninstall_bundle(self.prefix, purge=True)

    def test_wrong_roots_aliases_and_malicious_manifest_paths_are_rejected_before_stop(self):
        alias = self.root / "alias"
        alias.symlink_to(self.prefix, target_is_directory=True)
        for path in (Path("/"), Path("/usr/local"), Path("/usr/bin"), Path("/usr/lib"),
                     Path("/etc/systemd"), Path("/etc/systemd/system"), Path("/var/cache"),
                     Path("/var/log"), Path("/opt"), self.root, self.source, alias):
            with self.subTest(path=path), self.assertRaises(ValueError):
                manager.uninstall_bundle(path, purge=True)
        manifest_path = self.prefix / "manifests/platform.json"
        manifest = json.loads(manifest_path.read_text())
        original = copy.deepcopy(manifest)
        for name in ("../outside", "/etc/passwd", ".dcp-lifecycle.lock", ".dcp-watchdog.lock"):
            manifest["files"][0]["path"] = name
            manifest_path.write_text(json.dumps(manifest))
            with self.subTest(name=name), self.assertRaises(ValueError):
                manager.uninstall_bundle(self.prefix, purge=True)
        manifest_path.write_text(json.dumps(original))
        self.stop.assert_not_called()

    def test_mountpoint_roots_and_nested_purge_mounts_are_rejected(self):
        with mock.patch.object(Path, "is_mount", return_value=True):
            with self.assertRaisesRegex(ValueError, "挂载点"):
                manager.uninstall_bundle(self.prefix, purge=True)
        mounted = self.prefix / "mounted"
        (mounted / "empty-directory").mkdir(parents=True)
        original = Path.read_text
        def read(path, *args, **kwargs):
            if path == Path("/proc/self/mountinfo"):
                return f"1 0 0:1 / {mounted} rw - tmpfs tmpfs rw\n"
            return original(path, *args, **kwargs)
        with mock.patch.object(Path, "read_text", read):
            with self.assertRaisesRegex(ValueError, "安装根内包含挂载点"):
                manager.uninstall_bundle(self.prefix, purge=True)
            self.stop.assert_not_called()
            manager.uninstall_bundle(self.prefix)
        self.assertTrue((mounted / "empty-directory").is_dir())

    def test_default_uninstall_blocks_only_assets_it_would_delete_through_mounts(self):
        mounted = self.prefix / "tools"
        original = Path.read_text
        def read(path, *args, **kwargs):
            if path == Path("/proc/self/mountinfo"):
                return f"1 0 0:1 / {mounted} rw - tmpfs tmpfs rw\n"
            return original(path, *args, **kwargs)
        with mock.patch.object(Path, "read_text", read):
            with self.assertRaisesRegex(ValueError, "待删除的运行资产不能经过挂载点"):
                manager.uninstall_bundle(self.prefix)
            self.stop.assert_not_called()
            (mounted / "shared.txt").write_text("外部挂载中的改动")
            manager.uninstall_bundle(self.prefix)
        self.assertEqual((mounted / "shared.txt").read_text(), "外部挂载中的改动")

    def test_directory_link_in_asset_parent_is_rejected_without_touching_external_file(self):
        tools = self.prefix / "tools"
        outside = self.root / "external-tools"
        tools.rename(outside)
        tools.symlink_to(outside, target_is_directory=True)
        with self.assertRaisesRegex(ValueError, "超出安装前缀"):
            manager.uninstall_bundle(self.prefix, purge=True)
        self.stop.assert_not_called()
        self.assertTrue((outside / "shared.txt").exists())

    def test_foreign_or_plain_command_entry_is_preserved(self):
        entry = self.command_dir / "dcpctl"
        entry.unlink()
        entry.write_text("其他程序")
        manager.uninstall_bundle(self.prefix)
        self.assertEqual(entry.read_text(), "其他程序")

    def test_old_state_only_removes_default_link_owned_by_this_root(self):
        state = manager.load_state(self.prefix)
        state.pop("command_entry")
        manager.save_state(self.prefix, state)
        default_directory = self.root / ".local/bin"
        default_directory.mkdir(parents=True)
        default = default_directory / "dcpctl"
        default.symlink_to(self.prefix / "bin/dcpctl")
        with mock.patch.object(manager.os, "geteuid", return_value=1000), \
             mock.patch.object(manager.Path, "home", return_value=self.root):
            manager.uninstall_bundle(self.prefix)
        self.assertFalse(default.is_symlink())
        self.assertTrue((self.command_dir / "dcpctl").is_symlink())

    def test_own_systemd_service_is_disabled_and_removed_for_manual_installation(self):
        with self.create_service(), mock.patch.object(manager.subprocess, "run") as run:
            run.return_value = subprocess.CompletedProcess([], 0, "enabled\n", "")
            manager.uninstall_bundle(self.prefix)
        self.assertFalse(self.unit.exists())
        self.assertEqual([call.args[0] for call in run.call_args_list], [
            ["systemctl", "is-enabled", "dcp-watchdog.service"],
            ["systemctl", "disable", "dcp-watchdog.service"], ["systemctl", "daemon-reload"]])

    def test_purge_retires_owned_dcp_service_and_removes_current_service(self):
        with self.create_service(), mock.patch.object(manager.subprocess, "run") as run:
            legacy = self.unit.with_name("dcp.service")
            legacy.write_text(f"[Service]\nExecStart={self.prefix}/bin/start.sh standalone\n")

            def systemctl(command, **_options):
                output = ""
                if command[1] in {"list-units", "list-unit-files"}:
                    output = "dcp.service enabled\n"
                elif command[1] == "show":
                    output = str(legacy)
                return subprocess.CompletedProcess(command, 0, output, "")

            run.side_effect = systemctl
            self.stop.side_effect = manager._retire_legacy_services
            is_dir = Path.is_dir
            with mock.patch.object(Path, "is_dir", lambda path: True if path == Path("/run/systemd/system") else is_dir(path)):
                result = manager.uninstall_bundle(self.prefix, purge=True)
        self.assertTrue(result["purged"])
        self.assertFalse(self.prefix.exists())
        self.assertFalse(legacy.exists())
        self.assertFalse(self.unit.exists())
        self.assertIn(mock.call(["systemctl", "reset-failed", "dcp.service"],
                                check=True, timeout=20, stdout=sys.stderr), run.call_args_list)

    def test_foreign_unit_blocks_systemd_before_stop_but_manual_preserves_it(self):
        with self.create_service(self.root / "other"):
            state = manager.load_state(self.prefix)
            state["service_manager"] = "systemd"
            manager.save_state(self.prefix, state)
            with self.assertRaisesRegex(ValueError, "属于其他安装"):
                manager.uninstall_bundle(self.prefix)
            self.stop.assert_not_called()
            state["service_manager"] = "manual"
            manager.save_state(self.prefix, state)
            with mock.patch.object(manager.subprocess, "run") as run:
                manager.uninstall_bundle(self.prefix)
                run.assert_not_called()
        self.assertTrue(self.unit.exists())

    def test_ambiguous_or_missing_systemd_unit_does_not_stop_or_delete_installation(self):
        state = manager.load_state(self.prefix)
        state["service_manager"] = "systemd"
        manager.save_state(self.prefix, state)
        with self.assertRaisesRegex(ValueError, "服务定义缺失"):
            manager.uninstall_bundle(self.prefix)
        with self.create_service():
            self.unit.write_text(self.unit.read_text() + 'ExecStart="/other/bin/dcpctl" watchdog run\n')
            with self.assertRaisesRegex(ValueError, "属于其他安装"):
                manager.uninstall_bundle(self.prefix)
        self.stop.assert_not_called()
        self.assertTrue((self.prefix / manager.STATE_FILE).exists())

    def test_systemd_disable_failure_does_not_remove_programs_or_global_entry(self):
        with self.create_service(), mock.patch.object(manager.subprocess, "run") as run:
            def systemctl(command, **kwargs):
                if command[1] == "disable":
                    raise subprocess.CalledProcessError(1, command)
                return subprocess.CompletedProcess(command, 0, "enabled\n", "")
            run.side_effect = systemctl
            with self.assertRaises(subprocess.CalledProcessError):
                manager.uninstall_bundle(self.prefix)
        self.assertTrue(self.unit.exists())
        self.assertTrue((self.prefix / manager.STATE_FILE).exists())
        self.assertTrue((self.command_dir / "dcpctl").is_symlink())

    def test_unit_replaced_during_enabled_query_is_never_disabled_or_deleted(self):
        foreign = 'ExecStart="/other/bin/dcpctl" watchdog run\n'
        with self.create_service(), mock.patch.object(manager.subprocess, "run") as run:
            def systemctl(command, **kwargs):
                self.unit.write_text(foreign)
                return subprocess.CompletedProcess(command, 0, "enabled\n", "")
            run.side_effect = systemctl
            with self.assertRaisesRegex(ValueError, "读取启用状态期间服务定义已变化"):
                manager.uninstall_bundle(self.prefix)
            self.assertEqual([call.args[0] for call in run.call_args_list], [
                ["systemctl", "is-enabled", "dcp-watchdog.service"]])
        self.assertEqual(self.unit.read_text(), foreign)
        self.assertTrue((self.prefix / manager.STATE_FILE).exists())
        self.assertTrue((self.command_dir / "dcpctl").is_symlink())

    def test_file_removal_failure_restores_assets_state_link_and_service_without_restarting(self):
        original = Path.unlink
        blocked = self.prefix / "tools/shared.txt"
        failed = False
        def unlink(path, *args, **kwargs):
            nonlocal failed
            if path == blocked and not failed:
                failed = True
                raise OSError("注入文件删除失败")
            return original(path, *args, **kwargs)
        with self.create_service(), mock.patch.object(manager.subprocess, "run") as run, \
             mock.patch.object(Path, "unlink", unlink):
            run.return_value = subprocess.CompletedProcess([], 0, "enabled\n", "")
            with self.assertRaisesRegex(OSError, "注入文件删除失败"):
                manager.uninstall_bundle(self.prefix)
            self.assertNotIn(["systemctl", "start", "dcp-watchdog.service"], [call.args[0] for call in run.call_args_list])
        self.assertTrue(self.unit.exists())
        self.assertEqual((self.prefix / "tools/shared.txt").read_text(), "相同公共资产")
        self.assertTrue((self.prefix / manager.STATE_FILE).exists())
        self.assertTrue((self.command_dir / "dcpctl").is_symlink())
        self.assertEqual(set(manager.manifests(self.prefix)), manager.COMPONENTS)

    def test_purge_rename_failure_restores_link_and_service_and_keeps_root(self):
        original = Path.rename
        def rename(path, target):
            if path == self.prefix:
                raise OSError("注入原子改名失败")
            return original(path, target)
        with self.create_service(), mock.patch.object(manager.subprocess, "run") as run, \
             mock.patch.object(Path, "rename", rename):
            run.return_value = subprocess.CompletedProcess([], 0, "enabled\n", "")
            with self.assertRaisesRegex(OSError, "注入原子改名失败"):
                manager.uninstall_bundle(self.prefix, purge=True)
        self.assertTrue(self.unit.exists())
        self.assertTrue((self.command_dir / "dcpctl").is_symlink())
        self.assertTrue((self.prefix / manager.STATE_FILE).exists())
        self.assertEqual(list(self.root.glob(".dcp-purge-*")), [])

    def test_rollback_preserves_foreign_entry_created_after_owned_link_was_removed(self):
        entry = self.command_dir / "dcpctl"
        foreign = self.root / "other/bin/dcpctl"
        blocked = self.prefix / "tools/shared.txt"
        original = Path.unlink
        failed = False
        def unlink(path, *args, **kwargs):
            nonlocal failed
            if path == blocked and not failed:
                failed = True
                entry.symlink_to(foreign)
                raise OSError("注入文件删除失败与入口竞争")
            return original(path, *args, **kwargs)
        with mock.patch.object(Path, "unlink", unlink):
            with self.assertRaisesRegex(OSError, "卸载回滚未完成.*命令入口已被其他程序占用"):
                manager.uninstall_bundle(self.prefix)
        self.assertEqual(entry.readlink(), foreign)
        self.assertTrue((self.prefix / manager.STATE_FILE).exists())
        self.assertEqual((self.prefix / "tools/shared.txt").read_text(), "相同公共资产")
        self.assertEqual(set(manager.manifests(self.prefix)), manager.COMPONENTS)


class ComponentRuntimeInstallContractTest(unittest.TestCase):
    setUp = ComponentContractTest.setUp

    def prepare_installer(self):
        source = self.root / "runtime.cpp"
        source.write_text(r"""
#include <filesystem>
#include <iostream>
#include <stdexcept>
int main()
{
    try {
        throw std::runtime_error(std::filesystem::path("/tmp/runtime-ready").filename().string());
    } catch (const std::exception& error) {
        std::cout << error.what() << '\n';
    }
}
""")
        program = self.prefix / "bin/program"
        program.parent.mkdir()
        compiler = shutil.which("c++")
        self.assertIsNotNone(compiler, "测试环境需要 C++17 编译器")
        subprocess.run([compiler, "-std=c++17", str(source), "-o", str(program),
                        "-Wl,--disable-new-dtags,-rpath,$ORIGIN/../lib"],
                       check=True, capture_output=True, text=True)
        template = (ROOT / "cmake/InstallComponentRuntime.cmake.in").read_text()
        template = template.replace("@CMAKE_STRIP@", shutil.which("strip") or "strip")
        runtime_paths = [subprocess.check_output([compiler, "-print-file-name=" + name], text=True).strip()
                         for name in ("libstdc++.so.6", "libgcc_s.so.1")]
        template = template.replace("@DCP_COMPILER_RUNTIME_LIBRARIES@", ";".join(runtime_paths))
        runner = self.root / "install-runtime.cmake"
        runner.write_text(f'set(DCP_RUNTIME_INPUT "{program}")\n'
                          f'set(CMAKE_INSTALL_PREFIX "{self.prefix}")\n' + template)
        return ["cmake", "-P", str(runner)], program

    def test_runtime_closure_contains_compiler_libraries_but_keeps_system_glibc(self):
        command, program = self.prepare_installer()
        original = program.read_bytes()
        subprocess.run(command, check=True, capture_output=True, text=True)
        libraries = self.prefix / "lib"
        for name in ("libstdc++.so.6", "libgcc_s.so.1"):
            library = libraries / name
            self.assertTrue(library.is_file(), name)
            self.assertEqual(library.stat().st_mode & 0o777, 0o755)
            self.assertEqual(library.resolve().parent, libraries)
            if library.is_symlink():
                self.assertFalse(Path(os.readlink(library)).is_absolute())
        self.assertFalse((libraries / "libc.so.6").exists())
        self.assertFalse((libraries / "libm.so.6").exists())
        self.assertFalse(list(libraries.glob("ld-linux*")))
        self.assertEqual(program.read_bytes(), original)

    def test_declared_compiler_runtime_is_selected_instead_of_the_system_copy(self):
        command, program = self.prepare_installer()
        runner = Path(command[-1])
        script = runner.read_text()
        declaration = next(line for line in script.splitlines() if line.startswith('set(compilerRuntimeLibraries "'))
        paths = declaration.split('"')[1].split(';')
        toolchain = self.root / "compiler-runtime"
        toolchain.mkdir()
        marker = b"DCP_COMPILER_RUNTIME_FIXTURE\n"
        for path in paths:
            selected = toolchain / Path(path).name
            shutil.copy2(path, selected)
            with selected.open("ab") as stream:
                stream.write(marker)
            script = script.replace(path, str(selected))
        runner.write_text(script)
        subprocess.run(command, check=True, capture_output=True, text=True)
        for name in ("libstdc++.so.6", "libgcc_s.so.1"):
            self.assertTrue((self.prefix / "lib" / name).read_bytes().endswith(marker))
        result = subprocess.run([str(program)], check=True, capture_output=True, text=True)
        self.assertEqual(result.stdout, "runtime-ready\n")

    def test_missing_compiler_runtime_fails_before_installing_libraries(self):
        command, program = self.prepare_installer()
        runner = Path(command[-1])
        script = runner.read_text()
        declaration = next(line for line in script.splitlines() if line.startswith('set(compilerRuntimeLibraries "'))
        missing = self.root / "missing/libstdc++.so.6"
        runner.write_text(script.replace(declaration, f'set(compilerRuntimeLibraries "{missing}")'))
        original = program.read_bytes()
        result = subprocess.run(command, capture_output=True, text=True)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("构建编译器运行库不可用", result.stderr)
        self.assertFalse((self.prefix / "lib").exists())
        self.assertEqual(program.read_bytes(), original)

    def test_packaged_runtime_overrides_an_incompatible_external_cpp_library(self):
        command, program = self.prepare_installer()
        subprocess.run(command, check=True, capture_output=True, text=True)
        legacy = self.root / "legacy-lib"
        legacy.mkdir()
        source = self.root / "legacy.cpp"
        source.write_text("void old_runtime() {}\n")
        versions = self.root / "legacy.map"
        versions.write_text("GLIBCXX_3.4 { global: old_runtime; };\n")
        subprocess.run(["cc", "-shared", "-fPIC", "-x", "c", str(source),
                        "-Wl,-soname,libstdc++.so.6", "-Wl,--version-script=" + str(versions),
                        "-o", str(legacy / "libstdc++.so.6")],
                       check=True, capture_output=True, text=True)
        unbundled = self.root / "unbundled/bin/program"
        unbundled.parent.mkdir(parents=True)
        shutil.copy2(program, unbundled)
        environment = {**os.environ, "LD_LIBRARY_PATH": str(legacy)}
        failed = subprocess.run([str(unbundled)], env=environment, capture_output=True, text=True)
        self.assertNotEqual(failed.returncode, 0)
        self.assertIn("GLIBCXX_", failed.stderr)
        self.assertIn("not found", failed.stderr)
        completed = subprocess.run([str(program)], env=environment, check=True, capture_output=True, text=True)
        self.assertEqual(completed.stdout, "runtime-ready\n")
        loaded = subprocess.check_output(["ldd", str(program)], env=environment, text=True)
        resolved = {line.split("=>", 1)[0].strip(): Path(line.split("=>", 1)[1].split()[0]).resolve()
                    for line in loaded.splitlines() if "=>" in line}
        for name in ("libstdc++.so.6", "libgcc_s.so.1"):
            self.assertEqual(resolved[name], (self.prefix / "lib" / name).resolve())
        self.assertNotIn(str(legacy), loaded)
        packaging.check_cpp_runtime(self.prefix)
        runtime = (self.prefix / "lib/libstdc++.so.6").resolve()
        original = runtime.read_bytes()
        try:
            runtime.write_bytes((legacy / "libstdc++.so.6").read_bytes())
            with self.assertRaises(ValueError) as failed:
                packaging.check_cpp_runtime(self.prefix)
            self.assertIn("GLIBCXX_", str(failed.exception))
            self.assertIn("CXXABI_", str(failed.exception))
        finally:
            runtime.write_bytes(original)


class SqliteCliInstallContractTest(unittest.TestCase):
    setUp = ComponentContractTest.setUp

    def prepare_installer(self):
        cmake = shutil.which("cmake")
        strip = shutil.which("strip")
        self.assertIsNotNone(cmake, "测试环境需要 CMake")
        self.assertIsNotNone(strip, "测试环境需要 strip")
        source = self.root / "empty-source"
        source.mkdir()
        tool_path = self.root / "isolated-tools"
        tool_path.mkdir()
        cli = self.prefix / "tools/sqlite3"
        cli.parent.mkdir()
        cli.write_bytes(b"sqlite-cli-fixture\x00\xff")
        template = (ROOT / "cmake/InstallSqliteCli.cmake.in").read_text()
        template = template.replace("@PROJECT_SOURCE_DIR@", source.as_posix())
        template = template.replace("@CMAKE_STRIP@", Path(strip).resolve().as_posix())
        runner = self.root / "install-sqlite.cmake"
        runner.write_text(
            f'set(CMAKE_INSTALL_PREFIX "{self.prefix.as_posix()}")\n'
            'set(CMAKE_INSTALL_DO_STRIP FALSE)\n'
            'set(CMAKE_FIND_USE_CMAKE_SYSTEM_PATH FALSE)\n'
            'set(CMAKE_FIND_USE_CMAKE_PATH FALSE)\n'
            'set(CMAKE_FIND_USE_CMAKE_ENVIRONMENT_PATH FALSE)\n' + template)
        environment = {**os.environ, "PATH": str(tool_path), "DESTDIR": ""}
        return [str(Path(cmake).resolve()), "-P", str(runner)], environment, cli, tool_path

    def test_missing_patchelf_fails_before_modifying_cli(self):
        command, environment, cli, _ = self.prepare_installer()
        original = cli.read_bytes()
        result = subprocess.run(command, env=environment, capture_output=True, text=True)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("安装 sqlite3 CLI 需要打包工具 patchelf", result.stderr)
        self.assertEqual(cli.read_bytes(), original)

    def test_patchelf_failure_propagates_and_preserves_cli(self):
        command, environment, cli, tool_path = self.prepare_installer()
        original = cli.read_bytes()
        marker = self.root / "patchelf-arguments.json"
        patcher = tool_path / "patchelf"
        patcher.write_text(
            f"#!{Path(sys.executable).resolve()}\n"
            "import json\nimport sys\nfrom pathlib import Path\n"
            f"Path({str(marker)!r}).write_text(json.dumps(sys.argv[1:]))\n"
            "raise SystemExit(9)\n")
        patcher.chmod(0o755)
        result = subprocess.run(command, env=environment, capture_output=True, text=True)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("无法设置 sqlite3 CLI 的相对 RPATH", result.stderr)
        self.assertEqual(json.loads(marker.read_text()),
                         ["--force-rpath", "--set-rpath", "$ORIGIN/../lib", str(cli)])
        self.assertEqual(cli.read_bytes(), original)


class PackageToolsContractTest(unittest.TestCase):
    setUp = ComponentContractTest.setUp

    def test_inspection_failure_reports_loader_error_and_keeps_log_after_staging_cleanup(self):
        build = self.root / "build/release"
        build.mkdir(parents=True)
        run = subprocess.run
        for diagnostic, destination in (("error while loading shared libraries: libfixture.so: cannot open shared object file", "2"),
                                        ("symbol lookup error: undefined symbol: fixture", "1")):
            with self.subTest(diagnostic=diagnostic), tempfile.TemporaryDirectory(dir=self.root) as temporary:
                stage = Path(temporary)
                executable = stage / "plugins/acoustic/bin/dcp_plugin_acoustic"
                executable.parent.mkdir(parents=True)
                executable.write_text(f"#!/bin/sh\nprintf '%s\\n' '{diagnostic}' >&{destination}\nexit 127\n")
                executable.chmod(0o755)

                def install_or_inspect(command, **options):
                    if command[0] == "cmake":
                        return subprocess.CompletedProcess(command, 0)
                    return run(command, **options)

                with mock.patch.object(packaging.subprocess, "run", side_effect=install_or_inspect):
                    with self.assertRaises(ValueError) as failure:
                        packaging.prepare_component("acoustic", build, stage, {"build_mode": "release", "arch": "x86_64"})
                self.assertIn("退出码 127", str(failure.exception))
                self.assertIn(diagnostic, str(failure.exception))
                log = build / "package-inspect-acoustic.log"
                self.assertIn(str(log), str(failure.exception))
            self.assertFalse(stage.exists())
            self.assertIn(diagnostic, log.read_text())
            self.assertIn("退出码：127", log.read_text())

    def test_inspection_success_keeps_stderr_separate_from_registration_json(self):
        build = self.root / "build/release"
        build.mkdir(parents=True)
        stage = self.root / "stage"
        stage.mkdir()
        description = {"plugin_id": "dcp.acoustic", "display_name": "声学", "adapter": "builtin"}
        result = subprocess.CompletedProcess([], 0, stdout=json.dumps(description), stderr="诊断信息")
        with mock.patch.object(packaging.subprocess, "run", return_value=result):
            manifest = packaging.prepare_component("acoustic", build, stage, {"build_mode": "release", "arch": "x86_64"})
        self.assertEqual(manifest["registration"], description)
        self.assertIn("诊断信息", (build / "package-inspect-acoustic.log").read_text())

    def test_cpp_runtime_gate_checks_both_glibcxx_and_cxxabi_before_packaging(self):
        program = self.prefix / "bin/program"
        runtime = self.prefix / "lib/libstdc++.so.6"
        for path in (program, runtime):
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(b"\x7fELF")
        required = "Name: GLIBCXX_3.4.32\nName: CXXABI_1.3.15\n"
        outdated = "Name: GLIBCXX_3.4.30\nName: CXXABI_1.3.13\n"
        with mock.patch.object(packaging.subprocess, "check_output", side_effect=[required, outdated]):
            with self.assertRaises(ValueError) as failed:
                packaging.check_cpp_runtime(self.prefix)
            self.assertIn("GLIBCXX_3.4.32", str(failed.exception))
            self.assertIn("CXXABI_1.3.15", str(failed.exception))
        with mock.patch.object(packaging.subprocess, "check_output", return_value=required):
            packaging.check_cpp_runtime(self.prefix)
        runtime.unlink()
        with mock.patch.object(packaging.subprocess, "check_output", return_value=required):
            with self.assertRaisesRegex(ValueError, "组件缺少 C\\+\\+ 运行库"):
                packaging.check_cpp_runtime(self.prefix)

    def test_missing_patchelf_fails_before_component_install_and_staging(self):
        workspace = self.root / "workspace"
        build = workspace / "build/release"
        build.mkdir(parents=True)
        (build / "dcp-build-metadata.json").write_text(json.dumps(
            {"version": "1.6.1", "system": "Linux", "arch": "x86_64"}))
        tools = self.root / "isolated-tools"
        tools.mkdir()
        for name in ("cmake", "readelf"):
            tool = tools / name
            tool.write_text("#!/bin/sh\nexit 0\n")
            tool.chmod(0o755)
        with mock.patch.object(packaging, "ROOT", workspace), \
             mock.patch.dict(os.environ, {"PATH": str(tools)}), \
             mock.patch.object(packaging, "prepare_component") as prepare:
            with self.assertRaisesRegex(ValueError, "缺少打包工具：patchelf.*apt-get install"):
                packaging.package("release")
            prepare.assert_not_called()
        self.assertFalse((workspace / "build/dist").exists())

    def test_tools_accept_path_and_local_patchelf_but_reject_non_executable(self):
        tools = self.root / "isolated-tools"
        tools.mkdir()
        for name in ("cmake", "readelf", "patchelf"):
            tool = tools / name
            tool.write_text("#!/bin/sh\nexit 0\n")
            tool.chmod(0o755)
        local = self.root / "build/package-tools/usr/bin/patchelf"
        local.parent.mkdir(parents=True)
        with mock.patch.object(packaging, "ROOT", self.root), \
             mock.patch.dict(os.environ, {"PATH": str(tools)}):
            packaging.check_package_tools()
            (tools / "patchelf").rename(local)
            packaging.check_package_tools()
            local.chmod(0o644)
            with self.assertRaisesRegex(ValueError, "缺少打包工具：patchelf"):
                packaging.check_package_tools()
            (tools / "readelf").unlink()
            with self.assertRaisesRegex(ValueError, "缺少打包工具：readelf, patchelf"):
                packaging.check_package_tools()


class RuntimeLayoutMigrationTest(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        self.prefix = Path(self.temporary.name)

    def legacy_file(self, name, content=b"preserved"):
        path = self.prefix / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(content)
        return path

    def test_moves_sqlite_sidecars_results_and_logs_and_is_idempotent(self):
        locations = {"db/plugin.db": "data/db/plugin.db", "db/plugin.db-wal": "data/db/plugin.db-wal",
                     "result/results.sqlite3": "data/results/results.sqlite3",
                     "plugins/acoustic/data/acoustic/input_snapshots/request.json":
                         "data/plugins/acoustic/input_snapshots/request.json",
                     "plugins/model/logs/ocean.log": "logs/plugins/model/ocean.log",
                     "log/watchdog.console.log": "logs/console/watchdog.console.log"}
        for old in locations:
            self.legacy_file(old, old.encode())
        with manager.migrate_runtime_layout(self.prefix):
            for old, new in locations.items():
                self.assertFalse((self.prefix / old).exists())
                self.assertEqual((self.prefix / new).read_bytes(), old.encode())
        with manager.migrate_runtime_layout(self.prefix):
            pass

    def test_default_acoustic_data_is_flattened_for_both_previous_layouts(self):
        for index, old_root in enumerate(("plugins/acoustic/data", "data/plugins/acoustic")):
            with self.subTest(old_root=old_root):
                prefix = self.prefix / str(index)
                for name in ("cache/body", "input_snapshots/request.json"):
                    self.legacy_file(f"{index}/{old_root}/acoustic/{name}", name.encode())
                with manager.migrate_runtime_layout(prefix):
                    for name in ("cache/body", "input_snapshots/request.json"):
                        self.assertEqual((prefix / "data/plugins/acoustic" / name).read_bytes(), name.encode())
                    self.assertFalse((prefix / "data/plugins/acoustic/acoustic").exists())
                with manager.migrate_runtime_layout(prefix):
                    pass

    def test_flattening_preserves_unknown_content_and_other_instances(self):
        for index, old_root in enumerate(("plugins/acoustic/data", "data/plugins/acoustic")):
            with self.subTest(old_root=old_root):
                prefix = self.prefix / str(index)
                self.legacy_file(f"{index}/{old_root}/acoustic/cache/body")
                for name in ("acoustic/user.bin", "custom/cache/body"):
                    self.legacy_file(f"{index}/{old_root}/{name}", name.encode())
                model = self.legacy_file(f"{index}/data/plugins/model/ocean/cache/body", b"model")
                with manager.migrate_runtime_layout(prefix):
                    self.assertEqual((prefix / "data/plugins/acoustic/cache/body").read_bytes(), b"preserved")
                    for name in ("acoustic/user.bin", "custom/cache/body"):
                        self.assertEqual((prefix / "data/plugins/acoustic" / name).read_bytes(), name.encode())
                    self.assertEqual(model.read_bytes(), b"model")

    def test_acoustic_flattening_conflicts_are_rejected_before_any_move(self):
        for index, (old_root, name) in enumerate(
                (root, name) for root in ("plugins/acoustic/data", "data/plugins/acoustic")
                for name in ("cache", "input_snapshots")):
            with self.subTest(old_root=old_root, name=name):
                prefix = self.prefix / str(index)
                database = self.legacy_file(f"{index}/db/plugin.db")
                old = self.legacy_file(f"{index}/{old_root}/acoustic/{name}/body", b"old")
                new = self.legacy_file(f"{index}/{old_root}/{name}/other", b"new")
                with self.assertRaisesRegex(ValueError, "冲突"):
                    with manager.migrate_runtime_layout(prefix):
                        self.fail("不能合并已存在的运行目录")
                self.assertEqual(database.read_bytes(), b"preserved")
                self.assertEqual(old.read_bytes(), b"old")
                self.assertEqual(new.read_bytes(), b"new")
                self.assertFalse((prefix / "data/db").exists())

    def test_acoustic_flattening_preserves_symlinks_at_every_path_level(self):
        links = ("data", "data/plugins", "data/plugins/acoustic", "data/plugins/acoustic/acoustic",
                 "data/plugins/acoustic/acoustic/cache", "data/plugins/acoustic/acoustic/input_snapshots",
                 "data/plugins/acoustic/cache", "data/plugins/acoustic/input_snapshots",
                 "plugins/acoustic", "plugins/acoustic/data/acoustic", "plugins/acoustic/data/acoustic/cache")
        for index, name in enumerate(links):
            with self.subTest(name=name):
                prefix = self.prefix / str(index)
                database = self.legacy_file(f"{index}/db/plugin.db")
                target = self.legacy_file(f"{index}/untouched/body", b"untouched")
                link = prefix / name
                link.parent.mkdir(parents=True, exist_ok=True)
                link.symlink_to(target.parent, target_is_directory=True)
                with manager.migrate_runtime_layout(prefix):
                    self.assertTrue(link.is_symlink())
                self.assertEqual((database if database.exists() else prefix / "data/db/plugin.db").read_bytes(), b"preserved")
                self.assertEqual(target.read_bytes(), b"untouched")
                self.assertEqual(link.readlink(), target.parent)

    def test_acoustic_flattening_partial_move_failure_restores_both_previous_layouts(self):
        original_replace = Path.replace
        for index, old_root in enumerate(("plugins/acoustic/data", "data/plugins/acoustic")):
            with self.subTest(old_root=old_root):
                prefix = self.prefix / str(index)
                database = self.legacy_file(f"{index}/db/plugin.db")
                for name in ("cache/body", "input_snapshots/request.json"):
                    self.legacy_file(f"{index}/{old_root}/acoustic/{name}", name.encode())
                def fail_snapshot(path, target):
                    if path == prefix / "data/plugins/acoustic/acoustic/input_snapshots":
                        raise OSError("模拟声学目录迁移失败")
                    return original_replace(path, target)
                with mock.patch.object(Path, "replace", fail_snapshot):
                    with self.assertRaisesRegex(OSError, "模拟声学目录迁移失败"):
                        with manager.migrate_runtime_layout(prefix):
                            self.fail("部分失败不能交付维护权")
                for name in ("cache/body", "input_snapshots/request.json"):
                    self.assertEqual((prefix / old_root / "acoustic" / name).read_bytes(), name.encode())
                    self.assertFalse((prefix / old_root / name).exists())
                self.assertEqual(database.read_bytes(), b"preserved")
                self.assertFalse((prefix / "data/db").exists())
                if old_root == "plugins/acoustic/data":
                    self.assertFalse((prefix / "data/plugins/acoustic").exists())

    def test_install_failure_recreates_removed_default_instance_directory_for_rollback(self):
        for index, old_root in enumerate(("plugins/acoustic/data", "data/plugins/acoustic")):
            with self.subTest(old_root=old_root):
                prefix = self.prefix / str(index)
                source = self.legacy_file(f"{index}/{old_root}/acoustic/cache/body")
                with self.assertRaisesRegex(RuntimeError, "模拟安装失败"):
                    with manager.migrate_runtime_layout(prefix):
                        self.assertFalse((prefix / "data/plugins/acoustic/acoustic").exists())
                        raise RuntimeError("模拟安装失败")
                self.assertEqual(source.read_bytes(), b"preserved")
                self.assertFalse((prefix / old_root / "cache").exists())
                if old_root == "plugins/acoustic/data":
                    self.assertFalse((prefix / "data/plugins/acoustic").exists())

    def test_conflicts_and_symlinks_leave_all_sources_untouched(self):
        source = self.legacy_file("db/plugin.db")
        destination = self.legacy_file("data/db/plugin.db", b"other")
        with self.assertRaisesRegex(ValueError, "冲突"):
            with manager.migrate_runtime_layout(self.prefix):
                self.fail("不能在冲突后交付维护权")
        self.assertEqual(source.read_bytes(), b"preserved")
        self.assertEqual(destination.read_bytes(), b"other")
        destination.unlink()
        destination.parent.rmdir()
        destination.parent.symlink_to(source.parent, target_is_directory=True)
        with manager.migrate_runtime_layout(self.prefix):
            self.assertTrue(destination.parent.is_symlink())
        self.assertEqual(source.read_bytes(), b"preserved")

    def test_running_process_or_partial_move_failure_leaves_original_layout(self):
        source = self.legacy_file("db/plugin.db")
        self.legacy_file("result/body", b"result")
        acoustic = self.legacy_file("data/plugins/acoustic/acoustic/cache/body", b"acoustic")
        with mock.patch.object(manager, "alive_record", return_value="platform"):
            with self.assertRaisesRegex(ValueError, "实际退出"):
                with manager.migrate_runtime_layout(self.prefix):
                    self.fail("运行时不能迁移")
        self.assertEqual(acoustic.read_bytes(), b"acoustic")
        original_replace = Path.replace
        def fail_result(path, target):
            if path == self.prefix / "result":
                raise OSError("模拟目录迁移失败")
            return original_replace(path, target)
        with mock.patch.object(Path, "replace", fail_result):
            with self.assertRaisesRegex(OSError, "模拟目录迁移失败"):
                with manager.migrate_runtime_layout(self.prefix):
                    self.fail("部分失败不能交付维护权")
        self.assertEqual(source.read_bytes(), b"preserved")
        self.assertEqual((self.prefix / "result/body").read_bytes(), b"result")
        self.assertFalse((self.prefix / "data/db").exists())

    def test_install_failure_returns_moved_directories(self):
        source = self.legacy_file("db/plugin.db")
        self.legacy_file("result/body", b"result")
        with self.assertRaisesRegex(RuntimeError, "模拟安装失败"):
            with manager.migrate_runtime_layout(self.prefix):
                raise RuntimeError("模拟安装失败")
        self.assertEqual(source.read_bytes(), b"preserved")
        self.assertEqual((self.prefix / "result/body").read_bytes(), b"result")
        self.assertFalse((self.prefix / "data/db").exists())


class AcousticComparisonTest(unittest.TestCase):
    def test_btl_comparison_rejects_corruption_and_real_numerical_change(self):
        sys.path.insert(0, str(ROOT / "test/support"))
        from acoustic_field import assert_same_field
        header = struct.pack("<4sII", b"BTL1", 1, 2)
        reference = header + struct.pack("<2d", 80.0, 90.0)
        # 已观测到的并行累加波动为 7.63e-6 dB；仍采用已有原核 1e-3 dB 合同。
        assert_same_field(header + struct.pack("<2d", 80.00000763, 90.0), reference)
        for bad in (reference[:-1], reference + b"x", b"BAD!" + reference[4:],
                    struct.pack("<4sII2d", b"BTL1", 2, 1, 80, 90),
                    header + struct.pack("<2d", float("nan"), 90),
                    header + struct.pack("<2d", 80.002, 90)):
            with self.subTest(bad=bad):
                with self.assertRaises(AssertionError):
                    assert_same_field(bad, reference)



class AutostartContractTest(unittest.TestCase):
    def setUp(self):
        ComponentContractTest.setUp(self)
        self.addCleanup(mock.patch.stopall)
        self.unit = self.root / "systemd/dcp-watchdog.service"
        self.unit.parent.mkdir()
        self.template = self.prefix / "systemd/dcp-watchdog.service"
        self.template.parent.mkdir()
        self.template.write_text('ExecStart="' + str(self.prefix) + '/bin/dcpctl" watchdog run\n')
        state = manager.load_state(self.prefix)
        state["bundle_installed"] = True
        manager.save_state(self.prefix, state)
        self.enabled = False
        self.commands = []
        self.fail_enable = False
        mock.patch.object(manager, "WATCHDOG_UNIT", self.unit).start()
        mock.patch.object(manager.os, "geteuid", return_value=0).start()
        mock.patch.object(manager.shutil, "which", return_value="/usr/bin/systemctl").start()
        is_dir = Path.is_dir
        mock.patch.object(Path, "is_dir", lambda path: True if path == Path("/run/systemd/system") else is_dir(path)).start()
        mock.patch.object(manager.subprocess, "run", side_effect=self.systemctl).start()

    def systemctl(self, command, **kwargs):
        self.commands.append(command)
        action = command[1]
        if action == "is-enabled":
            return subprocess.CompletedProcess(command, 0 if self.enabled else 1, "enabled" if self.enabled else "disabled", "")
        if action == "enable" and self.fail_enable:
            raise subprocess.CalledProcessError(1, command)
        if action in {"enable", "disable"}:
            self.enabled = action == "enable"
        return subprocess.CompletedProcess(command, 0, "", "")

    def test_enable_disable_and_status_do_not_start_or_stop_current_processes(self):
        self.assertEqual(manager.autostart(self.prefix, "status"), {"enabled": False})
        self.assertEqual(manager.autostart(self.prefix, "enable"), {"enabled": True})
        self.assertEqual(manager.load_state(self.prefix)["service_manager"], "systemd")
        self.assertTrue(self.unit.is_file())
        self.assertEqual(manager.autostart(self.prefix, "status"), {"enabled": True})
        self.assertEqual(manager.autostart(self.prefix, "disable"), {"enabled": False})
        self.assertEqual(manager.load_state(self.prefix)["service_manager"], "manual")
        self.assertFalse(any(command[1] in {"start", "stop", "restart"} or "--now" in command for command in self.commands))

    def test_failed_enable_restores_unit_autostart_and_installation_state(self):
        before = (self.prefix / manager.STATE_FILE).read_bytes()
        self.fail_enable = True
        with self.assertRaises(subprocess.CalledProcessError):
            manager.autostart(self.prefix, "enable")
        self.assertFalse(self.unit.exists())
        self.assertFalse(self.enabled)
        self.assertEqual((self.prefix / manager.STATE_FILE).read_bytes(), before)

    def test_foreign_service_is_rejected_before_any_systemctl_operation(self):
        self.unit.write_text('ExecStart="/other/installation/bin/dcpctl" watchdog run\n')
        self.assertEqual(manager.autostart(self.prefix, "status"), {"enabled": False})
        with self.assertRaisesRegex(ValueError, "其他安装"):
            manager.autostart(self.prefix, "enable")
        self.assertEqual(self.commands, [])

if __name__ == "__main__":
    unittest.main()
