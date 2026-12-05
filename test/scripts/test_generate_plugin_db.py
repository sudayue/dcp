#!/usr/bin/env python3
"""Schema 12 静态身份建库、权威目录导入与登记回归。"""
import json
import re
from pathlib import Path
import shutil
import sqlite3
import subprocess
import tempfile
import sys
import unittest

ROOT = Path(__file__).resolve().parents[2]
SCHEMA = ROOT / "resources/db/plugin_schema.sql"
MANIFEST = ROOT / "config/plugin_catalogs.json"
CATALOG = ROOT / "resources/db/plugin_catalog.sql"
CATALOG_GENERATOR = ROOT / "scripts/generate_plugin_catalog.py"
REGISTRY = ROOT / "scripts/deploy/plugin_registry.py"
sys.path.insert(0, str(ROOT / "scripts/deploy"))
from plugin_registry import import_catalog, validate_registry

def run_tool(path, *args):
    return subprocess.run(["python3", str(path), *map(str, args)], capture_output=True, text=True)

class PluginRegistryTest(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.directory = Path(self.temporary.name)
        self.database = self.directory / "plugin.db"

    def tearDown(self):
        self.temporary.cleanup()

    def test_generate_preserves_database_link_and_updates_the_real_target(self):
        self.assertEqual(self.generate().returncode, 0)
        before = self.registry_rows()
        target = self.directory / "actual-plugin.db"
        self.database.rename(target)
        self.database.symlink_to(target)
        result = self.generate()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertTrue(self.database.is_symlink())
        self.assertEqual(self.registry_rows(), before)

    def generate(self, catalog=CATALOG):
        if Path(catalog).suffix == ".json":
            generated = self.directory / "catalog.sql"
            result = run_tool(CATALOG_GENERATOR, "--manifest", catalog, "--output", generated)
            if result.returncode:
                return result
            catalog = generated
        return run_tool(REGISTRY, "generate", "--schema", SCHEMA, "--catalog", catalog, "--output", self.database)

    def identity(self, **changes):
        descriptor = {"plugin_id": "model.propogation.1", "display_name": "目录模型", "adapter": "model",
                      "external_name": "am_bellhop_kylin_lib_IOA"}
        descriptor.update(changes)
        path = self.directory / "identity.json"
        path.write_text(json.dumps(descriptor))
        return run_tool(REGISTRY, "register", "--database", self.database, "--descriptor", path)

    def custom_catalog(self, records):
        path = self.directory / "catalog.json"
        path.write_text(json.dumps({"models": records}))
        manifest = self.directory / "manifest.json"
        manifest.write_text(json.dumps({"catalogs": [path.name]}))
        return manifest

    def registry_rows(self):
        with sqlite3.connect(self.database) as connection:
            return connection.execute("SELECT * FROM plugin ORDER BY plugin_id").fetchall()

    def test_registration_display_name_is_optional_and_preserves_exact_text(self):
        self.assertEqual(self.generate().returncode, 0)
        names = (None, "", "中文名称", " 前后空格 ", "含\0控制\n\r\x1b字符", "中" * 170 + "ab")
        for index, name in enumerate(names):
            with self.subTest(name=name):
                identity = f"test.display.{index}"
                descriptor = {"plugin_id": identity, "adapter": "", "version": "1.0"}
                if name is not None:
                    descriptor["display_name"] = name
                manifest = self.directory / "display.json"
                manifest.write_text(json.dumps(descriptor))
                result = run_tool(REGISTRY, "register", "--database", self.database, "--descriptor", manifest)
                self.assertEqual(result.returncode, 0, result.stderr)
                with sqlite3.connect(self.database) as connection:
                    self.assertEqual(connection.execute("SELECT display_name FROM plugin WHERE plugin_id=?", (identity,)).fetchone(),
                                     ("" if name is None else name,))
        # 再生成会完整验库，已有展示值和稳定身份仍须逐字节保留。
        before = self.registry_rows()
        result = self.generate()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(self.registry_rows(), before)

    def test_registration_rejects_nonstring_or_oversized_display_and_preserves_database(self):
        self.assertEqual(self.generate().returncode, 0)
        for value in (None, 3, False, [], {}, "a" * 513, "中" * 170 + "abc", "x\0" + "a" * 511):
            with self.subTest(value=value):
                before = self.database.read_bytes()
                result = self.identity(display_name=value)
                self.assertNotEqual(result.returncode, 0)
                self.assertEqual(self.database.read_bytes(), before)

    def test_schema_display_limit_counts_utf8_bytes_after_nul(self):
        with sqlite3.connect(self.database) as connection:
            connection.executescript(SCHEMA.read_text())
            connection.execute("INSERT INTO plugin(plugin_id,adapter) VALUES('test.missing','')")
            self.assertEqual(connection.execute("SELECT display_name FROM plugin WHERE plugin_id='test.missing'").fetchone(), ("",))
            for index, name in enumerate(("", "\0\n\r\x1b", "中" * 170 + "ab")):
                connection.execute("INSERT INTO plugin VALUES(?,?,?,?,?,?)", (f"test.display.{index}", name, "", None, None, None))
                self.assertEqual(connection.execute("SELECT display_name FROM plugin WHERE plugin_id=?", (f"test.display.{index}",)).fetchone()[0], name)
            for name in ("中" * 171, "x\0" + "a" * 511, sqlite3.Binary(b"display")):
                with self.subTest(name=name), self.assertRaises(sqlite3.IntegrityError):
                    connection.execute("INSERT INTO plugin VALUES(?,?,?,?,?,?)", ("test.invalid", name, "", None, None, None))

    def test_catalog_external_name_rules_are_unchanged(self):
        row = {"id": "1", "function_type": "TYPE", "model_version": "1.0"}
        for name in (None, "", "外部\0包", "外部\n包"):
            with self.subTest(name=name):
                value = dict(row)
                if name is not None:
                    value["name"] = name
                result = self.generate(self.custom_catalog([value]))
                self.assertNotEqual(result.returncode, 0)
                self.assertFalse(self.database.exists())

    def test_all_catalog_records_come_from_authoritative_combinations(self):
        result = self.generate()
        self.assertEqual(result.returncode, 0, result.stderr)
        with sqlite3.connect(self.database) as connection:
            self.assertEqual(connection.execute("PRAGMA user_version").fetchone()[0], 12)
            self.assertEqual(connection.execute("SELECT count(*) FROM plugin").fetchone()[0], 42)
            expected = {f"model.{function_type}.{number}"
                        for function_type, count in (("propogation", 14), ("noise", 13), ("reverberation", 15))
                        for number in range(1, count + 1)}
            self.assertEqual({r[0] for r in connection.execute("SELECT plugin_id FROM plugin")}, expected)
            self.assertEqual(connection.execute("SELECT name FROM sqlite_master WHERE type='table'").fetchall(), [("plugin",)])
            self.assertFalse({"enabled", "version", "external_version", "package_digest"}
                             & {row[1] for row in connection.execute("PRAGMA table_info(plugin)")})

    def test_noise_and_reverberation_names_resolve_to_unique_identities(self):
        result = self.generate()
        self.assertEqual(result.returncode, 0, result.stderr)
        names = (
            ("noise", "3", "TotalNoise_kylin_lib_ZHC"),
            ("noise", "6", "TotalNoiseKraken_kylin_lib_SYSU"),
            ("noise", "7", "am_nlempw_kylin_lib_IOA"),
            ("noise", "8", "am_nlempu_kylin_lib_IOA"),
            ("noise", "9", "TotalNoise_kylin_lib_SYSU"),
            ("noise", "10", "TotalNoiseBellhop_kylin_lib_SYSU"),
            ("noise", "11", "TotalNoiseRam_kylin_lib_SYSU"),
            ("noise", "12", "TotalNoise_kylin_lib_ZAZN"),
            ("reverberation", "6", "TotalReverb_kylin_lib_ZAZN"),
            ("reverberation", "7", "am_reverb_p_linux_lib"),
            ("reverberation", "8", "BottomReverbRay_kylin_lib_SYSU"),
            ("reverberation", "9", "am_reverb_p_sm_kylin_lib_IOA"),
            ("reverberation", "10", "am_reverb_e_kylin_lib_IOA"),
            ("reverberation", "13", "BottomReverbExp_kylin_lib_SYSU"),
            ("reverberation", "15", "BottomReverbNormal_kylin_lib_SYSU"),
        )
        for function_type, model_id, name in names:
            with self.subTest(function_type=function_type, model_id=model_id, name=name):
                identity = f"model.{function_type}.{model_id}"
                with sqlite3.connect(self.database) as connection:
                    self.assertEqual(connection.execute(
                        "SELECT plugin_id,model_id FROM plugin "
                        "WHERE adapter='model' AND function_type=? AND external_name=?",
                        (function_type, name)).fetchall(), [(identity, model_id)])
                result = self.identity(plugin_id=identity, external_name=name)
                self.assertEqual(result.returncode, 0, result.stderr)
        before = self.database.read_bytes()
        result = self.identity(plugin_id="model.reverberation.7", external_name="am_reverb_p_kylin_lib_IOA")
        self.assertNotEqual(result.returncode, 0)
        self.assertEqual(self.database.read_bytes(), before)

    def test_catalog_expansion_preserves_propagation_and_unrelated_identities(self):
        propagation = json.loads((ROOT / "config/PROPOGATION.json").read_text())["models"]
        result = self.generate(self.custom_catalog(propagation))
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(len(self.registry_rows()), 14)
        self.assertEqual(self.identity(plugin_id="site.builtin", adapter="", external_name=None).returncode, 0)
        before = {row[0]: row for row in self.registry_rows()}
        result = self.generate()
        self.assertEqual(result.returncode, 0, result.stderr)
        after = {row[0]: row for row in self.registry_rows()}
        self.assertEqual(len(after), 43)
        for identity, row in before.items():
            self.assertEqual(after[identity], row)

    def test_duplicate_import_preserves_unrelated_registered_identity(self):
        self.assertEqual(self.generate().returncode, 0)
        self.assertEqual(self.identity().returncode, 0)
        self.assertEqual(self.identity(plugin_id="site.builtin", adapter="", external_name=None).returncode, 0)
        before = self.registry_rows()
        self.assertEqual(self.generate().returncode, 0)
        self.assertEqual(self.registry_rows(), before)

    def test_binding_is_explicit_idempotent_and_conflicting_metadata_is_rejected(self):
        self.assertEqual(self.generate().returncode, 0)
        self.assertEqual(self.identity().returncode, 0)
        self.assertEqual(self.identity().returncode, 0)
        before = self.database.read_bytes()
        self.assertNotEqual(self.identity(external_name="另一个包").returncode, 0)
        self.assertEqual(before, self.database.read_bytes())

    def test_plugin_owns_stable_package_name_without_release_catalog(self):
        self.assertEqual(self.generate().returncode, 0)
        with sqlite3.connect(self.database) as connection:
            self.assertEqual([row[1] for row in connection.execute("PRAGMA table_info(plugin)")],
                             ["plugin_id", "display_name", "adapter", "function_type", "model_id", "external_name"])
            self.assertEqual(connection.execute("SELECT name FROM sqlite_master WHERE type='table'").fetchall(), [("plugin",)])
            connection.execute("UPDATE plugin SET display_name='仅用于展示' WHERE plugin_id='model.propogation.1'")
        before = self.database.read_bytes()
        self.assertEqual(self.identity(version="2.0").returncode, 0)
        self.assertEqual(self.database.read_bytes(), before)
        with sqlite3.connect(self.database) as connection:
            self.assertEqual(connection.execute("SELECT display_name,external_name FROM plugin "
                                                "WHERE plugin_id='model.propogation.1'").fetchone(),
                             ("仅用于展示", "am_bellhop_kylin_lib_IOA"))

    def test_registration_rejects_obsolete_fields_and_stable_name_rebinding(self):
        self.assertEqual(self.generate().returncode, 0)
        for change in ({"external_version": None}, {"external_version": "1.5"},
                       {"version": "2.0", "external_name": "另一个模型包"}):
            with self.subTest(change=change):
                before = self.database.read_bytes()
                result = self.identity(**change)
                self.assertNotEqual(result.returncode, 0)
                self.assertEqual(self.database.read_bytes(), before)

    def test_model_identity_does_not_require_or_validate_package_version(self):
        self.assertEqual(self.generate().returncode, 0)
        before = self.database.read_bytes()
        self.assertEqual(self.identity().returncode, 0)
        for version in ("2.0", "未登记的新版本", None, {"包摘要": "仅运行时使用"}):
            with self.subTest(version=version):
                result = self.identity(version=version)
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertEqual(self.database.read_bytes(), before)

    def test_generate_and_register_reject_unsupported_schema_without_changing_database(self):
        self.assertEqual(self.generate().returncode, 0)
        current = self.database.read_bytes()
        for version in (11, 13):
            with self.subTest(version=version):
                self.database.write_bytes(current)
                with sqlite3.connect(self.database) as connection:
                    connection.execute(f"PRAGMA user_version={version}")
                before = self.database.read_bytes()
                for result in (self.generate(), self.identity()):
                    self.assertNotEqual(result.returncode, 0)
                    self.assertIn(f"user_version={version}", result.stderr)
                    self.assertEqual(self.database.read_bytes(), before)
                self.assertEqual(list(self.directory.glob(".plugin_db_v12_*")), [])

    def test_registry_rejects_residual_static_release_table(self):
        self.assertEqual(self.generate().returncode, 0)
        with sqlite3.connect(self.database) as connection:
            connection.execute("CREATE TABLE plugin_release(plugin_id TEXT, version TEXT)")
        before = self.database.read_bytes()
        for result in (self.generate(), self.identity()):
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("表集合不匹配", result.stderr)
            self.assertEqual(self.database.read_bytes(), before)

    def test_matching_name_ambiguity_is_not_resolved_by_release_version(self):
        self.assertEqual(self.generate().returncode, 0)
        with sqlite3.connect(self.database) as connection:
            connection.execute("INSERT INTO plugin VALUES('model.propogation.99','同名身份','model','propogation','99',?)",
                               ("am_bellhop_kylin_lib_IOA",))
        before = self.database.read_bytes()
        result = self.identity(version="1.5")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("不能确认身份", result.stderr)
        self.assertEqual(self.database.read_bytes(), before)

    def test_schema_enforces_model_name_and_builtin_null_name(self):
        with sqlite3.connect(self.database) as connection:
            connection.executescript(SCHEMA.read_text())
            sql = "INSERT INTO plugin VALUES('model.test.1','展示名','model','test','1',?)"
            for name in (None, "", " 空格", "空格 ", "含\0字符", "含\n字符", "含\x7f字符", "中" * 171,
                         sqlite3.Binary(b"binary")):
                with self.subTest(name=name), self.assertRaises(sqlite3.IntegrityError):
                    connection.execute(sql, (name,))
            with self.assertRaises(sqlite3.IntegrityError):
                connection.execute("INSERT INTO plugin VALUES('test.builtin','','',NULL,NULL,'不允许的包名')")
            connection.execute(sql, ("中" * 170 + "ab",))
            validate_registry(connection)

    def test_builtin_identity_does_not_require_or_validate_package_version(self):
        self.assertEqual(self.generate().returncode, 0)
        result = self.identity(plugin_id="dcp.acoustic", adapter="", external_name=None)
        self.assertEqual(result.returncode, 0, result.stderr)
        before = self.database.read_bytes()
        for version in ("1.6.1", "新包版本", None, {"不用于身份": True}):
            result = self.identity(plugin_id="dcp.acoustic", adapter="", version=version, external_name=None)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(self.database.read_bytes(), before)
        with sqlite3.connect(self.database) as connection:
            self.assertEqual(connection.execute("SELECT count(*) FROM plugin WHERE plugin_id='dcp.acoustic'").fetchone(), (1,))

    def test_unknown_model_cannot_be_registered_by_name(self):
        self.assertEqual(self.generate().returncode, 0)
        self.assertNotEqual(self.identity(plugin_id="model.unknown.1").returncode, 0)

    def test_register_requires_existing_database_and_bounded_descriptor(self):
        self.assertNotEqual(self.identity().returncode, 0)
        self.assertFalse(self.database.exists())
        self.assertEqual(self.generate().returncode, 0)
        original = self.database.read_bytes()
        descriptor = self.directory / "oversized.json"
        descriptor.write_bytes(b" " * (1024 * 1024 + 1))
        result = run_tool(REGISTRY, "register", "--database", self.database, "--descriptor", descriptor)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("1 MiB", result.stderr)
        self.assertEqual(self.database.read_bytes(), original)

    def test_registry_cli_rejects_missing_or_unknown_operation_without_creating_database(self):
        for arguments in ((), ("unknown",), ("generate", "--output", self.database),
                          ("register", "--database", self.database)):
            with self.subTest(arguments=arguments):
                result = run_tool(REGISTRY, *arguments)
                self.assertEqual(result.returncode, 2)
                self.assertFalse(self.database.exists())

    def test_generate_cli_binds_each_explicit_component_manifest(self):
        arguments = ["generate", "--schema", SCHEMA, "--catalog", CATALOG,
                     "--output", self.database]
        for index in (1, 2):
            descriptor = {"plugin_id": f"test.builtin.{index}", "adapter": ""}
            if index == 2:
                descriptor["display_name"] = "\0组件\n\r\x1b"
            manifest = self.directory / f"component-{index}.json"
            manifest.write_text(json.dumps({"registration": descriptor}))
            arguments.extend(("--manifest", manifest))
        result = run_tool(REGISTRY, *arguments)
        self.assertEqual(result.returncode, 0, result.stderr)
        with sqlite3.connect(self.database) as connection:
            self.assertEqual(connection.execute(
                "SELECT plugin_id FROM plugin WHERE plugin_id LIKE 'test.builtin.%' "
                "ORDER BY plugin_id").fetchall(),
                [("test.builtin.1",), ("test.builtin.2",)])
            self.assertEqual(connection.execute(
                "SELECT display_name FROM plugin WHERE plugin_id LIKE 'test.builtin.%' ORDER BY plugin_id").fetchall(),
                [("",), ("\0组件\n\r\x1b",)])

    def test_duplicate_normalized_combination_rejects_entire_import(self):
        row = {"id": "1", "function_type": "TYPE", "name": "名称", "model_version": "V1.5"}
        manifest = self.custom_catalog([row, {**row, "id": "001", "function_type": "type"}])
        self.assertNotEqual(self.generate(manifest).returncode, 0)
        self.assertFalse(self.database.exists())

    def test_multiple_catalog_sources_import_all_identities(self):
        first = {"id": "001", "function_type": "TYPE_A", "name": "第一源模型", "model_version": "V1.5"}
        second = {"id": "1", "function_type": "TYPE_B", "name": "第二源模型", "model_version": "2.0"}
        manifest = self.custom_catalog([first])
        (self.directory / "second.json").write_text(json.dumps({"models": [second]}))
        manifest.write_text(json.dumps({"catalogs": ["catalog.json", "second.json"]}))
        result = self.generate(manifest)
        self.assertEqual(result.returncode, 0, result.stderr)
        with sqlite3.connect(self.database) as connection:
            self.assertEqual(connection.execute(
                "SELECT plugin_id,function_type,model_id FROM plugin ORDER BY plugin_id").fetchall(),
                [("model.type_a.1", "type_a", "1"), ("model.type_b.1", "type_b", "1")])
            self.assertEqual(connection.execute(
                "SELECT plugin_id,external_name FROM plugin ORDER BY plugin_id").fetchall(),
                [("model.type_a.1", "第一源模型"), ("model.type_b.1", "第二源模型")])

    def test_catalog_generation_ignores_missing_or_invalid_model_version(self):
        row = {"id": "1", "function_type": "TYPE", "name": "无静态版本的模型"}
        self.assertEqual(self.generate(self.custom_catalog([row])).returncode, 0)
        generated = self.directory / "catalog.sql"
        before_sql = generated.read_bytes()
        before_rows = self.registry_rows()
        self.assertNotIn("plugin_release", generated.read_text())
        for version in ("任意版本", None, {"不用于身份": True}):
            with self.subTest(version=version):
                result = self.generate(self.custom_catalog([{**row, "model_version": version}]))
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertEqual(generated.read_bytes(), before_sql)
                self.assertEqual(self.registry_rows(), before_rows)

    def test_duplicate_combination_across_sources_preserves_existing_database(self):
        self.assertEqual(self.generate().returncode, 0)
        before = self.database.read_bytes()
        first = {"id": "1", "function_type": "NEW_TYPE", "name": "第一源模型", "model_version": "1.0"}
        manifest = self.custom_catalog([first])
        second = {**first, "id": "001", "function_type": "new_type", "name": "冲突模型", "model_version": "2.0"}
        (self.directory / "second.json").write_text(json.dumps({"models": [second]}))
        manifest.write_text(json.dumps({"catalogs": ["catalog.json", "second.json"]}))
        result = self.generate(manifest)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("归一化后组合键冲突", result.stderr)
        self.assertEqual(before, self.database.read_bytes())

    def test_repeated_and_outside_catalog_sources_preserve_existing_database(self):
        self.assertEqual(self.generate().returncode, 0)
        before = self.database.read_bytes()
        row = {"id": "1", "function_type": "NEW_TYPE", "name": "新模型", "model_version": "1.0"}
        manifest = self.custom_catalog([row])
        for names, error in ((["catalog.json", "catalog.json"], "没有重复文件"),
                             (["catalog.json", "../outside.json"], "同目录的显式文件名"),
                             (["catalog.json", str(self.directory / "outside.json")], "同目录的显式文件名")):
            with self.subTest(names=names):
                manifest.write_text(json.dumps({"catalogs": names}))
                result = self.generate(manifest)
                self.assertNotEqual(result.returncode, 0)
                self.assertIn(error, result.stderr)
                self.assertEqual(before, self.database.read_bytes())

    def test_cmake_component_install_includes_sql_without_model_instance_or_json(self):
        source = self.directory / "source"
        build = self.directory / "build"
        installed = self.directory / "installed"
        for relative in ("cmake/DcpBuildMetadata.json.in", "cmake/InstallComponentRuntime.cmake.in",
                         "cmake/InstallSqliteCli.cmake.in", "scripts/deploy/plugin_registry.py",
                         "scripts/deploy/process_groups.py",
                         "resources/db/plugin_catalog.sql", "resources/db/plugin_schema.sql",
                         "cmake/DcpRpcVersion.cmake", "config/platform/example.platform.yaml"):
            destination = source / relative
            destination.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(ROOT / relative, destination)
        (source / "main.cpp").write_text("int main() { return 0; }\n")
        (source / "brpc.cpp").write_text("void DcpBrpcFixture() {}\n")
        # 只安装 model，不执行 platform 的 CLI 安装；保留其声明所需的源路径。
        (source / "sqlite3").write_text("#!/bin/sh\nexit 0\n")
        (source / "CMakeLists.txt").write_text(
            "cmake_minimum_required(VERSION 3.16)\n"
            "project(CatalogInstallFixture VERSION 1.0 LANGUAGES CXX)\n"
            "set(CMAKE_CXX_STANDARD 20)\n"
            "set(DCP_TARGET_ARCH fixture)\n"
            # 安装目标的正式链接规则需要 brpc；夹具提供本地静态占位库，不依赖宿主安装。
            "add_library(brpc STATIC brpc.cpp)\n"
            'set(DCP_SQLITE3_CLI "${CMAKE_CURRENT_SOURCE_DIR}/sqlite3")\n'
            "foreach(target dcp_platform dcp_process_signal dcp_plugin_host)\n"
            "  add_executable(${target} main.cpp)\n"
            "  target_link_directories(${target} PRIVATE ${CMAKE_CURRENT_BINARY_DIR})\n"
            "  add_dependencies(${target} brpc)\n"
            "endforeach()\n"
            "add_library(dcp_model_abi INTERFACE)\n"
            f'include("{(ROOT / "cmake/DcpInstall.cmake").as_posix()}")\n')
        catalogs = source / "config"
        catalogs.mkdir(exist_ok=True)
        (catalogs / "plugin_catalogs.json").write_text('{"catalogs": ["missing.json"]}\n')
        commands = (["cmake", "-S", str(source), "-B", str(build), "-DCMAKE_BUILD_TYPE=Release"],
                    ["cmake", "--build", str(build), "--target", "dcp_plugin_host", "--parallel", "2"],
                    ["cmake", "--install", str(build), "--prefix", str(installed), "--component", "model"])
        for command in commands:
            result = subprocess.run(command, capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, f"{command}\n{result.stdout}\n{result.stderr}")
        catalog_directory = installed / "share/dcp"
        expected = {"plugin_schema.sql", "plugin_catalog.sql"}
        self.assertEqual({path.name for path in catalog_directory.iterdir()}, expected)
        self.assertEqual((installed / "tools/process_groups.py").stat().st_mode & 0o777, 0o755)
        for name in expected:
            self.assertEqual((catalog_directory / name).read_bytes(), (ROOT / "resources/db" / name).read_bytes())
        self.assertFalse((installed / "plugins/model/conf").exists())
        self.assertEqual(list(installed.rglob("*.json")), [])
        metadata = build / "dcp-build-metadata.json"
        version_file = source / "cmake/DcpRpcVersion.cmake"
        version_text = version_file.read_text()
        version = int(re.search(r"set\(DCP_RPC_VERSION ([0-9]+)\)", version_text).group(1))
        self.assertEqual(json.loads(metadata.read_text())["rpc_version"], version)
        version_file.write_text(version_text.replace(f"set(DCP_RPC_VERSION {version})",
                                                     f"set(DCP_RPC_VERSION {version + 1})"))
        result = subprocess.run(commands[0], capture_output=True, text=True)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertEqual(json.loads(metadata.read_text())["rpc_version"], version + 1)
        for invalid in ("invalid", "0", "-1", "4294967296"):
            version_file.write_text(version_text.replace(f"set(DCP_RPC_VERSION {version})",
                                                         f"set(DCP_RPC_VERSION {invalid})"))
            result = subprocess.run(commands[0], capture_output=True, text=True)
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("RPC 版本必须为正整数", result.stdout + result.stderr)
        version_file.write_text(version_text)
        example = source / "config/platform/example.platform.yaml"
        original_example = example.read_text()
        invalid_examples = (
            (original_example.split("\n---\n", 1)[0], "Platform 示例必须以 --- 分隔"),
            (original_example.replace("role: combined", "role: control", 1), "Platform 示例第一段必须为 combined"),
        )
        for content, message in invalid_examples:
            example.write_text(content)
            result = subprocess.run(commands[0], capture_output=True, text=True)
            self.assertNotEqual(result.returncode, 0)
            self.assertIn(message, result.stdout + result.stderr)

    def test_one_rpc_version_updates_constant_without_changing_protocol_sources(self):
        source = self.directory / "rpc-source"
        build = self.directory / "rpc-build"
        for name in ("DcpProto.cmake", "DcpRpcVersion.cmake", "ProtocolVersion.h.in"):
            destination = source / "cmake" / name
            destination.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(ROOT / "cmake" / name, destination)
        protocols = sorted((ROOT / "src/contracts/protocol").glob("*.proto"))
        protocols += sorted((ROOT / "src/platform").glob("*/protocol/*.proto"))
        # HTTP 空注册消息不属于执行 RPC。
        protocols = [path for path in protocols if path.name != "http_gateway.proto"]
        self.assertEqual(len(protocols), 9)
        commands = []
        for protocol in protocols:
            relative = protocol.relative_to(ROOT)
            destination = source / relative
            destination.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(protocol, destination)
            name = protocol.stem
            commands.append(f'dcp_compile_proto({name} "${{CMAKE_CURRENT_SOURCE_DIR}}/{relative.as_posix()}")')
        (source / "CMakeLists.txt").write_text(
            "cmake_minimum_required(VERSION 3.16)\nproject(RpcVersionFixture NONE)\n"
            'include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/DcpProto.cmake")\n' + "\n".join(commands) + "\n")
        version_file = source / "cmake/DcpRpcVersion.cmake"
        original = version_file.read_text()
        current = int(re.search(r"set\(DCP_RPC_VERSION ([0-9]+)\)", original).group(1))
        for version in (current, current + 1):
            version_file.write_text(original.replace(f"set(DCP_RPC_VERSION {current})",
                                                      f"set(DCP_RPC_VERSION {version})"))
            result = subprocess.run(["cmake", "-S", str(source), "-B", str(build)], capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertFalse((build / "generated/protocol").exists())
            for protocol in protocols:
                copied = source / protocol.relative_to(ROOT)
                self.assertEqual(copied.read_bytes(), protocol.read_bytes())
                self.assertRegex(copied.read_text(), r"package dcp\.[a-z_]+;")
                self.assertNotRegex(copied.read_text(), r"\.v[0-9]+|@DCP_RPC_VERSION@")
            header = (build / "generated/include/dcp/ProtocolVersion.h").read_text()
            self.assertIn(f"inline constexpr std::uint32_t kRpcVersion = {version};", header)

    def test_checked_in_catalog_sql_is_current_and_developer_check_detects_drift(self):
        result = run_tool(CATALOG_GENERATOR, "--check")
        self.assertEqual(result.returncode, 0, result.stderr)
        generated = self.directory / "catalog.sql"
        generated.write_text(CATALOG.read_text() + "-- 已漂移\n")
        before = generated.read_bytes()
        result = run_tool(CATALOG_GENERATOR, "--check", "--output", generated)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("不一致", result.stderr)
        self.assertEqual(generated.read_bytes(), before)

    def test_sql_catalog_is_self_contained_and_preserves_unrelated_identities(self):
        copied = self.directory / "catalog.sql"
        copied.write_bytes(CATALOG.read_bytes())
        self.assertEqual(self.generate(copied).returncode, 0)
        with sqlite3.connect(self.database) as connection:
            connection.execute("UPDATE plugin SET display_name='现场展示名' WHERE plugin_id='model.propogation.1'")
            connection.execute("INSERT INTO plugin VALUES('site.builtin','现场身份','',NULL,NULL,NULL)")
        self.assertEqual(self.generate(copied).returncode, 0)
        with sqlite3.connect(self.database) as connection:
            self.assertEqual(connection.execute("SELECT external_name,display_name FROM plugin "
                                                "WHERE plugin_id='model.propogation.1'").fetchone(),
                             ("am_bellhop_kylin_lib_IOA", "am_bellhop_kylin_lib_IOA"))
            self.assertEqual(connection.execute("SELECT display_name FROM plugin WHERE plugin_id='site.builtin'").fetchone(),
                             ("现场身份",))

    def test_catalog_rebinding_stable_package_name_is_rejected_atomically(self):
        self.assertEqual(self.generate().returncode, 0)
        with sqlite3.connect(self.database) as connection:
            connection.execute("UPDATE plugin SET external_name='现场绑定包' WHERE plugin_id='model.propogation.1'")
        before = self.database.read_bytes()
        result = self.generate()
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("逻辑身份组合冲突", result.stderr)
        self.assertEqual(self.database.read_bytes(), before)

    def test_sql_identity_conflict_and_partial_failure_preserve_existing_database(self):
        with sqlite3.connect(self.database) as connection:
            connection.executescript(SCHEMA.read_text())
            connection.execute("INSERT INTO plugin VALUES('model.propogation.2','本地实现','',NULL,NULL,NULL)")
        before = self.database.read_bytes()
        result = self.generate()
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("逻辑身份组合冲突", result.stderr)
        self.assertEqual(self.database.read_bytes(), before)
        self.database.unlink()
        self.assertEqual(self.generate().returncode, 0)
        before = self.database.read_bytes()
        broken = self.directory / "broken.sql"
        for tail in ("SELECT * FROM missing_catalog_table;\n", "SELECT '未结束'"):
            with self.subTest(tail=tail):
                broken.write_text(CATALOG.read_text() + tail)
                self.assertNotEqual(self.generate(broken).returncode, 0)
                self.assertEqual(self.database.read_bytes(), before)
        self.assertEqual(list(self.directory.glob(".plugin_db_v12_*")), [])

    def test_catalog_import_keeps_caller_transaction_and_rolls_back_partial_sql(self):
        with sqlite3.connect(self.database) as connection:
            connection.executescript(SCHEMA.read_text())
            connection.execute("BEGIN IMMEDIATE")
            connection.execute("INSERT INTO plugin VALUES('test.local','本地实现','',NULL,NULL,NULL)")
            import_catalog(connection, CATALOG)
            self.assertTrue(connection.in_transaction)
            connection.rollback()
            self.assertEqual(connection.execute("SELECT count(*) FROM plugin").fetchone(), (0,))
            broken = self.directory / "broken.sql"
            broken.write_text(CATALOG.read_text() + "SELECT * FROM missing_catalog_table;\n")
            connection.execute("BEGIN IMMEDIATE")
            connection.execute("INSERT INTO plugin VALUES('test.local','本地实现','',NULL,NULL,NULL)")
            with self.assertRaises(sqlite3.OperationalError):
                import_catalog(connection, broken)
            self.assertTrue(connection.in_transaction)
            self.assertEqual(connection.execute("SELECT plugin_id FROM plugin").fetchall(), [("test.local",)])
            self.assertEqual(connection.execute("SELECT name FROM sqlite_temp_master").fetchall(), [])
            import_catalog(connection, CATALOG)
            validate_registry(connection)
            self.assertEqual(connection.execute("SELECT count(*) FROM plugin").fetchone(), (43,))

    def test_catalog_sql_escapes_apostrophes_in_external_names(self):
        row = {"id": "1", "function_type": "TYPE", "name": "模型 O'Brien", "model_version": "V1.5"}
        result = self.generate(self.custom_catalog([row]))
        self.assertEqual(result.returncode, 0, result.stderr)
        with sqlite3.connect(self.database) as connection:
            self.assertEqual(connection.execute("SELECT external_name FROM plugin").fetchone(), (row["name"],))

    def test_same_name_and_id_across_types_and_new_types_are_allowed(self):
        rows = [{"id": "1", "function_type": kind, "name": "重复名称", "model_version": "V1.5"}
                for kind in ("TYPE_A", "TYPE_B")]
        self.assertEqual(self.generate(self.custom_catalog(rows)).returncode, 0)
        with sqlite3.connect(self.database) as connection:
            self.assertEqual({r[0] for r in connection.execute("SELECT plugin_id FROM plugin")}, {"model.type_a.1", "model.type_b.1"})

    def test_invalid_catalog_preserves_existing_database(self):
        self.assertEqual(self.generate().returncode, 0)
        before = self.database.read_bytes()
        row = {"id": 0, "function_type": "TYPE", "name": "名称", "model_version": "1.5"}
        self.assertNotEqual(self.generate(self.custom_catalog([row])).returncode, 0)
        self.assertEqual(before, self.database.read_bytes())

    def test_invalid_registration_preserves_database(self):
        self.assertEqual(self.generate().returncode, 0)
        for change in ({"plugin_id": "../x"}, {"display_name": None}, {"display_name": "中" * 171}, {"source": "external"}):
            before = self.database.read_bytes()
            self.assertNotEqual(self.identity(**change).returncode, 0)
            self.assertEqual(before, self.database.read_bytes())

    def test_schema_rejects_inconsistent_model_fields(self):
        self.assertEqual(self.generate().returncode, 0)
        self.assertEqual(self.identity().returncode, 0)
        with sqlite3.connect(self.database) as connection:
            connection.execute("PRAGMA foreign_keys=ON")
            for sql in ("INSERT INTO plugin VALUES('model.type.1','错误','model','other','1','模型包')",
                        "INSERT INTO plugin VALUES('dcp.native','错误','', 'type','1',NULL)"):
                with self.assertRaises(sqlite3.IntegrityError):
                    connection.execute(sql)


if __name__ == "__main__":
    unittest.main()
