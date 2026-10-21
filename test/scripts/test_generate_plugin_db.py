#!/usr/bin/env python3
"""权威身份导入、登记及历史目录到 Schema 12 的迁移回归。"""
import json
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
MIGRATOR = ROOT / "scripts/deploy/migrate-plugin-db.py"
MIGRATIONS = ROOT / "resources/db/migrations"
sys.path.insert(0, str(ROOT / "scripts/deploy"))
from plugin_registry import import_catalog, validate_registry
SCHEMA_V9 = MIGRATIONS / "schema_009.sql"

def run_tool(path, *args):
    return subprocess.run(["python3", str(path), *map(str, args)], capture_output=True, text=True)

def create_v3_database(path, rows=None):
    rows = rows or [
        (1, "model", "baseline_model", "1.5", 1),
        (1001, "host", "demo_model", "1.0", 1),
    ]
    with sqlite3.connect(path) as database:
        database.executescript(
            """
            PRAGMA foreign_keys=ON;
            CREATE TABLE plugin_info (
                plugin_id INTEGER PRIMARY KEY AUTOINCREMENT CHECK(plugin_id>0),
                type TEXT NOT NULL CHECK(type IN ('model','host')),
                name TEXT NOT NULL CHECK(length(trim(name))>0),
                version TEXT NOT NULL CHECK(length(trim(version))>0),
                enabled INTEGER NOT NULL DEFAULT 1 CHECK(enabled IN (0,1)),
                created_at TEXT NOT NULL DEFAULT '',
                updated_at TEXT NOT NULL DEFAULT '',
                UNIQUE(type,name,version)
            );
            CREATE TABLE model_info (
                plugin_id INTEGER PRIMARY KEY,
                function_type TEXT NOT NULL,
                theory TEXT NOT NULL DEFAULT '',
                institution TEXT NOT NULL DEFAULT '',
                operating_system TEXT NOT NULL DEFAULT '',
                FOREIGN KEY(plugin_id) REFERENCES plugin_info(plugin_id)
                    ON DELETE CASCADE
            );
            PRAGMA user_version=3;
            """
        )
        for row in rows:
            database.execute(
                "INSERT INTO plugin_info"
                "(plugin_id,type,name,version,enabled) VALUES(?,?,?,?,?)",
                row,
            )
            if row[1] == "model":
                database.execute(
                    "INSERT INTO model_info(plugin_id,function_type) "
                    "VALUES(?, 'CUSTOM')",
                    (row[0],),
                )

def create_v2_database(path, conflict_id=False):
    with sqlite3.connect(path) as database:
        database.executescript(
            """
            PRAGMA foreign_keys=ON;
            CREATE TABLE plugin_info (
                plugin_id INTEGER PRIMARY KEY AUTOINCREMENT CHECK(plugin_id>0),
                type TEXT NOT NULL,
                name TEXT NOT NULL,
                version TEXT NOT NULL,
                enabled INTEGER NOT NULL DEFAULT 1,
                created_at TEXT NOT NULL DEFAULT '',
                updated_at TEXT NOT NULL DEFAULT '',
                UNIQUE(type,name,version)
            );
            CREATE TABLE model_info (
                plugin_id INTEGER PRIMARY KEY,
                function_type TEXT NOT NULL,
                theory TEXT NOT NULL DEFAULT '',
                institution TEXT NOT NULL DEFAULT '',
                operating_system TEXT NOT NULL DEFAULT '',
                FOREIGN KEY(plugin_id) REFERENCES plugin_info(plugin_id)
                    ON DELETE CASCADE
            );
            PRAGMA user_version=2;
            """
        )
        for plugin_id in range(1, 14):
            database.execute(
                "INSERT INTO plugin_info"
                "(plugin_id,type,name,version,enabled) "
                "VALUES(?, 'model', ?, '1.5', 1)",
                (plugin_id, f"model-{plugin_id}"),
            )
            database.execute(
                "INSERT INTO model_info(plugin_id,function_type) "
                "VALUES(?, 'CUSTOM')",
                (plugin_id,),
            )
        database.execute(
            "INSERT INTO plugin_info"
            "(plugin_id,type,name,version,enabled) "
            "VALUES(100, 'model', 'site-model', '9.0', 0)"
        )
        database.execute(
            "INSERT INTO model_info(plugin_id,function_type) "
            "VALUES(100, 'SITE')"
        )
        if conflict_id:
            database.execute(
                "INSERT INTO plugin_info"
                "(plugin_id,type,name,version,enabled) "
                "VALUES(1001, 'model', 'conflict', '1.0', 1)"
            )
            database.execute(
                "INSERT INTO model_info(plugin_id,function_type) "
                "VALUES(1001, 'CONFLICT')"
            )

def create_v4_database(path, rows=None):
    rows = rows or [
        (7, "model", "baseline_model", "1.5", 1),
        (1001, "host", "demo_model", "1.0", 1),
    ]
    with sqlite3.connect(path) as database:
        database.executescript(
            """
            CREATE TABLE plugin(
                plugin_id INTEGER PRIMARY KEY CHECK(plugin_id > 0),
                plugin_type TEXT NOT NULL CHECK(plugin_type IN ('model','host')),
                name TEXT NOT NULL CHECK(length(name) > 0 AND name = trim(name)),
                package_version TEXT NOT NULL
                    CHECK(length(package_version) > 0 AND package_version = trim(package_version)),
                enabled INTEGER NOT NULL CHECK(enabled IN (0,1)),
                UNIQUE(plugin_type,name,package_version)
            );
            PRAGMA user_version=4;
            """
        )
        database.executemany("INSERT INTO plugin VALUES(?,?,?,?,?)", rows)

class PluginRegistryTest(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.directory = Path(self.temporary.name)
        self.database = self.directory / "plugin.db"

    def tearDown(self):
        self.temporary.cleanup()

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

    def migrate(self, *args):
        return run_tool(MIGRATOR, "--database", self.database, "--migrations", MIGRATIONS, *args)

    def custom_catalog(self, records):
        path = self.directory / "catalog.json"
        path.write_text(json.dumps({"models": records}))
        manifest = self.directory / "manifest.json"
        manifest.write_text(json.dumps({"catalogs": [path.name]}))
        return manifest

    def create_v7(self, identity="model.bellhop_ioa", digest="a" * 64):
        with sqlite3.connect(self.database) as connection:
            connection.executescript((ROOT / "test/fixtures/model/LegacyPluginSchemaV7.sql").read_text())
            connection.execute("INSERT INTO plugin VALUES(?,?,?,?)", (identity, "旧目录模型", "model", 0))
            connection.execute("INSERT INTO plugin_release VALUES(?,?,?,?,?,?)", (identity, "1.5", digest, "原始模型", "1.5", 0))

    def create_v9(self, schema=None):
        with sqlite3.connect(self.database) as connection:
            connection.executescript(SCHEMA_V9.read_text() if schema is None else schema)
            connection.execute("INSERT INTO plugin VALUES(?,?,?,?,?)", ("dcp.acoustic", "声场", "", None, None))
            connection.execute("INSERT INTO plugin VALUES(?,?,?,?,?)", ("model.propogation.1", "目录模型", "model", "propogation", "1"))
            connection.executemany("INSERT INTO plugin_release VALUES(?,?,?,?)", [
                ("dcp.acoustic", "1.0", None, None),
                ("model.propogation.1", "1.5", "原始模型包", "1.5"),
                ("model.propogation.1", "2.0+build.1", "原始模型包", "2.0+build.1"),
            ])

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

    def test_v9_migration_preserves_identity_and_backup_history_and_is_idempotent(self):
        self.create_v9()
        rows = self.registry_rows()
        before = self.database.read_bytes()
        checked = self.migrate("--check-only")
        self.assertEqual(checked.returncode, 0, checked.stderr)
        self.assertEqual(self.database.read_bytes(), before)
        self.assertEqual(list(self.directory.glob("*.bak")), [])
        result = self.migrate()
        self.assertEqual(result.returncode, 0, result.stderr)
        migrated_plugins = self.registry_rows()
        self.assertEqual([row[:5] for row in migrated_plugins], rows)
        self.assertEqual({row[0]: row[5] for row in migrated_plugins},
                         {"dcp.acoustic": None, "model.propogation.1": "原始模型包"})
        backups = list(self.directory.glob("*.bak"))
        self.assertEqual(len(backups), 1)
        with sqlite3.connect(backups[0]) as connection:
            self.assertEqual(connection.execute("PRAGMA user_version").fetchone()[0], 9)
        with sqlite3.connect(self.database) as connection:
            self.assertEqual(connection.execute("PRAGMA user_version").fetchone()[0], 12)
            self.assertEqual(connection.execute("PRAGMA foreign_key_check").fetchall(), [])
            connection.execute("PRAGMA foreign_keys=ON")
            connection.execute("UPDATE plugin SET display_name=? WHERE plugin_id='dcp.acoustic'", ("\0\n\r\x1b",))
            connection.execute("DELETE FROM plugin WHERE plugin_id='model.propogation.1'")
            self.assertEqual(connection.execute("SELECT name FROM sqlite_master WHERE type='table'").fetchall(), [("plugin",)])
        current = self.database.read_bytes()
        for args in ((), ("--check-only",), ("--require-current",)):
            repeated = self.migrate(*args)
            self.assertEqual(repeated.returncode, 0, repeated.stderr)
            self.assertEqual(self.database.read_bytes(), current)
            self.assertEqual(list(self.directory.glob("*.bak")), backups)

    def test_v9_old_display_rules_are_checked_before_relaxation(self):
        self.create_v9()
        # 旧SQL允许制表符，旧Python规则禁止；迁移不能跳过旧9的完整验收。
        with sqlite3.connect(self.database) as connection:
            connection.execute("UPDATE plugin SET display_name=? WHERE plugin_id='dcp.acoustic'", ("含\t制表符",))
        before = self.database.read_bytes()
        result = self.migrate()
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("展示名", result.stderr)
        self.assertEqual(self.database.read_bytes(), before)
        self.assertEqual(list(self.directory.glob("*.bak")), [])

    def test_v9_missing_old_constraint_is_rejected_without_replacement(self):
        schema = SCHEMA_V9.read_text()
        start = schema.index("    display_name TEXT NOT NULL")
        end = schema.index("    adapter TEXT NOT NULL", start)
        schema = schema[:start] + "    display_name TEXT NOT NULL,\n" + schema[end:]
        self.create_v9(schema)
        before = self.database.read_bytes()
        result = self.migrate()
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("Schema v9 数据约束未生效", result.stderr)
        self.assertEqual(self.database.read_bytes(), before)
        self.assertEqual(list(self.directory.glob("*.bak")), [])

    def test_migration_failure_after_rebuild_keeps_original_database(self):
        self.create_v9()
        migrations = self.directory / "migrations"
        shutil.copytree(MIGRATIONS, migrations)
        sql = migrations / "009_to_010.sql"
        sql.write_text(sql.read_text().replace("PRAGMA user_version = 10;", "SELECT * FROM missing_migration_table;\nPRAGMA user_version = 10;"))
        before = self.database.read_bytes()
        result = run_tool(MIGRATOR, "--database", self.database, "--migrations", migrations)
        self.assertNotEqual(result.returncode, 0)
        self.assertEqual(self.database.read_bytes(), before)
        self.assertEqual(list(self.directory.glob("*.bak")), [])

    def test_v7_transcription_uses_fixed_schema9_instead_of_latest_baseline(self):
        self.create_v7()
        migrations = self.directory / "migrations"
        shutil.copytree(MIGRATIONS, migrations)
        (self.directory / "plugin_schema.sql").write_text("SELECT * FROM forbidden_latest_schema;\n")
        result = run_tool(MIGRATOR, "--database", self.database, "--migrations", migrations)
        self.assertEqual(result.returncode, 0, result.stderr)
        with sqlite3.connect(self.database) as connection:
            self.assertEqual(connection.execute("PRAGMA user_version").fetchone()[0], 12)

    def test_all_fourteen_records_come_from_authoritative_combinations(self):
        result = self.generate()
        self.assertEqual(result.returncode, 0, result.stderr)
        with sqlite3.connect(self.database) as connection:
            self.assertEqual(connection.execute("PRAGMA user_version").fetchone()[0], 12)
            self.assertEqual(connection.execute("SELECT count(*) FROM plugin").fetchone()[0], 14)
            expected = {f"model.propogation.{number}" for number in range(1, 15)}
            self.assertEqual({r[0] for r in connection.execute("SELECT plugin_id FROM plugin")}, expected)
            self.assertEqual(connection.execute("SELECT name FROM sqlite_master WHERE type='table'").fetchall(), [("plugin",)])
            self.assertFalse({"enabled", "version", "external_version", "package_digest"}
                             & {row[1] for row in connection.execute("PRAGMA table_info(plugin)")})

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
                         "resources/db/plugin_catalog.sql", "resources/db/plugin_schema.sql",
                         "src/contracts/protocol/execution_types.proto"):
            destination = source / relative
            destination.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(ROOT / relative, destination)
        (source / "main.cpp").write_text("int main() { return 0; }\n")
        # 只安装 model，不执行 platform 的 CLI 安装；保留其声明所需的源路径。
        (source / "sqlite3").write_text("#!/bin/sh\nexit 0\n")
        (source / "CMakeLists.txt").write_text(
            "cmake_minimum_required(VERSION 3.16)\n"
            "project(CatalogInstallFixture VERSION 1.0 LANGUAGES CXX)\n"
            "set(CMAKE_CXX_STANDARD 17)\n"
            "set(DCP_TARGET_ARCH fixture)\n"
            'set(DCP_SQLITE3_CLI "${CMAKE_CURRENT_SOURCE_DIR}/sqlite3")\n'
            "foreach(target dcp_platform dcp_fast_acoustic_plugin dcp_model)\n"
            "  add_executable(${target} main.cpp)\n"
            "endforeach()\n"
            f'include("{(ROOT / "cmake/DcpInstall.cmake").as_posix()}")\n')
        catalogs = source / "config"
        catalogs.mkdir()
        (catalogs / "plugin_catalogs.json").write_text('{"catalogs": ["missing.json"]}\n')
        commands = (["cmake", "-S", str(source), "-B", str(build), "-DCMAKE_BUILD_TYPE=Release"],
                    ["cmake", "--build", str(build), "--target", "dcp_model", "--parallel", "2"],
                    ["cmake", "--install", str(build), "--prefix", str(installed), "--component", "model"])
        for command in commands:
            result = subprocess.run(command, capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, f"{command}\n{result.stdout}\n{result.stderr}")
        catalog_directory = installed / "share/dcp"
        expected = {"plugin_schema.sql", "plugin_catalog.sql"}
        self.assertEqual({path.name for path in catalog_directory.iterdir()}, expected)
        for name in expected:
            self.assertEqual((catalog_directory / name).read_bytes(), (ROOT / "resources/db" / name).read_bytes())
        self.assertFalse((installed / "plugins/model/conf").exists())
        self.assertEqual(list(installed.rglob("*.json")), [])
        metadata = build / "dcp-build-metadata.json"
        self.assertEqual(json.loads(metadata.read_text())["rpc_version"], 12)
        protocol = source / "src/contracts/protocol/execution_types.proto"
        protocol.write_text(protocol.read_text().replace("package dcp.execution.v12;", "package dcp.execution.v13;"))
        result = subprocess.run(commands[0], capture_output=True, text=True)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertEqual(json.loads(metadata.read_text())["rpc_version"], 13)
        protocol.write_text('syntax = "proto3";\n')
        result = subprocess.run(commands[0], capture_output=True, text=True)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("公共执行合同缺少唯一的带版本 package", result.stdout + result.stderr)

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
            self.assertEqual(connection.execute("SELECT count(*) FROM plugin").fetchone(), (15,))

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

    def test_v7_migration_removes_digest_and_removes_static_disabled_flags(self):
        self.create_v7()
        before = self.database.read_bytes()
        result = self.migrate("--check-only")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(self.database.read_bytes(), before)
        self.assertEqual(list(self.directory.glob("*.bak")), [])
        result = self.migrate()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(len(list(self.directory.glob("*.bak"))), 1)
        with sqlite3.connect(self.database) as connection:
            self.assertEqual(connection.execute("PRAGMA user_version").fetchone()[0], 12)
            self.assertEqual(connection.execute("SELECT plugin_id,external_name FROM plugin").fetchone(),
                             ("model.propogation.1", "原始模型"))
            self.assertEqual(connection.execute("SELECT name FROM sqlite_master WHERE type='table'").fetchall(), [("plugin",)])
        self.assertEqual(self.migrate().returncode, 0)
        self.assertEqual(len(list(self.directory.glob("*.bak"))), 1)

    def test_legacy_null_digest_does_not_block_migration(self):
        self.create_v7(digest=None)
        result = self.migrate()
        self.assertEqual(result.returncode, 0, result.stderr)
        with sqlite3.connect(self.database) as connection:
            self.assertEqual(connection.execute("SELECT external_name FROM plugin").fetchone(), ("原始模型",))

    def test_v8_migration_preserves_identity_and_discards_static_versions(self):
        version = "1.6.1+sha256." + "a" * 64
        with sqlite3.connect(self.database) as connection:
            connection.executescript((ROOT / "test/fixtures/model/LegacyPluginSchemaV8.sql").read_text())
            connection.execute("INSERT INTO plugin VALUES('dcp.acoustic','声场','',NULL,NULL)")
            connection.execute("INSERT INTO plugin_release VALUES(?,?,?,NULL,NULL)", ("dcp.acoustic", version, "a" * 64))
        before = self.database.read_bytes()
        result = self.migrate("--check-only")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(self.database.read_bytes(), before)
        result = self.migrate()
        self.assertEqual(result.returncode, 0, result.stderr)
        with sqlite3.connect(self.database) as connection:
            self.assertEqual(connection.execute("SELECT * FROM plugin").fetchall(),
                             [("dcp.acoustic", "声场", "", None, None, None)])
            self.assertEqual(connection.execute("SELECT name FROM sqlite_master WHERE type='table'").fetchall(), [("plugin",)])
        backup = next(self.directory.glob("*.bak"))
        with sqlite3.connect(backup) as connection:
            self.assertEqual(connection.execute("SELECT version FROM plugin_release").fetchone(), (version,))

    def test_v8_path_still_rejects_old_invalid_display_metadata(self):
        with sqlite3.connect(self.database) as connection:
            connection.executescript((ROOT / "test/fixtures/model/LegacyPluginSchemaV8.sql").read_text())
            connection.execute("INSERT INTO plugin VALUES(?,?,?,?,?)", ("dcp.acoustic", "旧\t展示名", "", None, None))
            connection.execute("INSERT INTO plugin_release VALUES(?,?,?,?,?)", ("dcp.acoustic", "1.0", None, None, None))
        before = self.database.read_bytes()
        result = self.migrate()
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("展示名", result.stderr)
        self.assertEqual(self.database.read_bytes(), before)
        self.assertEqual(list(self.directory.glob("*.bak")), [])

    def test_unknown_site_identity_requires_explicit_mapping(self):
        self.create_v7(identity="model.site")
        before = self.database.read_bytes()
        self.assertNotEqual(self.migrate().returncode, 0)
        self.assertEqual(self.database.read_bytes(), before)
        mapping = self.directory / "mapping.json"
        mapping.write_text(json.dumps([{"old_plugin_id": "model.site", "function_type": "CUSTOM", "model_id": 3}]))
        result = self.migrate("--identity-map", mapping)
        self.assertEqual(result.returncode, 0, result.stderr)
        with sqlite3.connect(self.database) as connection:
            self.assertEqual(connection.execute("SELECT plugin_id FROM plugin").fetchone()[0], "model.custom.3")

    def test_merge_conflict_preserves_original(self):
        self.create_v7(identity="model.site_a")
        with sqlite3.connect(self.database) as connection:
            connection.execute("INSERT INTO plugin VALUES('model.site_b','旧目录模型','model',1)")
            connection.execute("INSERT INTO plugin_release VALUES('model.site_b','1.5',?,'冲突元数据','1.5',1)", ("b" * 64,))
        mapping = self.directory / "mapping.json"
        mapping.write_text(json.dumps([{"old_plugin_id": old, "function_type": "CUSTOM", "model_id": 1}
                                      for old in ("model.site_a", "model.site_b")]))
        before = self.database.read_bytes()
        self.assertNotEqual(self.migrate("--identity-map", mapping).returncode, 0)
        self.assertEqual(before, self.database.read_bytes())
        self.assertEqual(list(self.directory.glob("*.bak")), [])

    def test_future_schema_and_missing_migration_preserve_original(self):
        self.create_v7()
        with sqlite3.connect(self.database) as connection:
            connection.execute("PRAGMA user_version=99")
        before = self.database.read_bytes()
        self.assertNotEqual(self.migrate().returncode, 0)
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


    def test_older_versions_follow_audited_steps_before_combination_migration(self):
        for version, create in ((2, create_v2_database), (3, create_v3_database), (4, create_v4_database)):
            with self.subTest(version=version):
                if self.database.exists():
                    self.database.unlink()
                create(self.database)
                before = self.database.read_bytes()
                rejected = self.migrate("--check-only")
                self.assertNotEqual(rejected.returncode, 0)
                self.assertEqual(self.database.read_bytes(), before)
                self.assertEqual(list(self.directory.glob("*.bak")), [])

    def test_known_v5_identity_reaches_v12_without_overwriting_previous_backup(self):
        with sqlite3.connect(self.database) as connection:
            connection.executescript((ROOT / "test/fixtures/model/LegacyPluginSchemaV5.sql").read_text())
            connection.execute("INSERT INTO plugin VALUES('model','',1,'am_bellhop_kylin_lib_IOA','1.5',0)")
        sentinel = self.directory / "plugin.db.v5.previous.bak"
        sentinel.write_bytes(b"previous backup")
        before = self.database.read_bytes()
        result = self.migrate("--check-only")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(before, self.database.read_bytes())
        result = self.migrate()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(sentinel.read_bytes(), b"previous backup")
        with sqlite3.connect(self.database) as connection:
            self.assertEqual(connection.execute("PRAGMA user_version").fetchone()[0], 12)
            self.assertEqual(connection.execute("SELECT plugin_id FROM plugin").fetchone()[0], "model.propogation.1")

if __name__ == "__main__":
    unittest.main()
