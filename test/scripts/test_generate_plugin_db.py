#!/usr/bin/env python3
"""Schema v7 静态目录、包摘要绑定及无损迁移行为测试。"""

import json
from pathlib import Path
import shutil
import sqlite3
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
SCHEMA = ROOT / "resources/db/plugin_schema.sql"
DATA = ROOT / "resources/db/plugin_data.sql"
GENERATOR = ROOT / "scripts/build/generate_plugin_db.py"
MIGRATOR = ROOT / "scripts/deploy/migrate-plugin-db.py"
REGISTRAR = ROOT / "scripts/deploy/register-plugin.py"
MIGRATIONS = ROOT / "resources/db/migrations"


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
        self.temporary = tempfile.TemporaryDirectory(prefix="dcp_registry_test_")
        self.directory = Path(self.temporary.name)
        self.database = self.directory / "plugin.db"

    def tearDown(self):
        self.temporary.cleanup()

    def generate(self):
        result = run_tool(GENERATOR, "--schema", SCHEMA, "--data", DATA, "--output", self.database)
        self.assertEqual(0, result.returncode, result.stderr)

    def create_legacy(self, rows):
        with sqlite3.connect(self.database) as connection:
            connection.executescript((ROOT / "test/fixtures/model/LegacyPluginSchemaV5.sql").read_text())
            connection.executemany("INSERT INTO plugin VALUES(?,?,?,?,?,?)", rows)

    def migrate(self, *args):
        return run_tool(MIGRATOR, "--database", self.database, "--migrations", ROOT / "resources/db/migrations", *args)

    def release(self, digest="a" * 64, **changes):
        descriptor = {"plugin_id": "model.bellhop_ioa", "display_name": "审核过的声场模型",
                      "adapter": "model", "version": "1.5", "package_digest": digest,
                      "external_name": "am_bellhop_kylin_lib_IOA", "external_version": "1.5"}
        descriptor.update(changes)
        path = self.directory / "release.json"
        path.write_text(json.dumps(descriptor, ensure_ascii=False))
        return run_tool(REGISTRAR, "--database", self.database, "--descriptor", path)

    def test_baseline_keeps_thirteen_model_mappings_without_fabricated_digest(self):
        self.generate()
        with sqlite3.connect(self.database) as connection:
            self.assertEqual(7, connection.execute("PRAGMA user_version").fetchone()[0])
            self.assertEqual(13, connection.execute("SELECT count(*) FROM plugin WHERE adapter='model'").fetchone()[0])
            rows = connection.execute("SELECT package_digest, external_name, external_version, enabled "
                                      "FROM plugin_release WHERE external_name IS NOT NULL").fetchall()
            self.assertEqual(13, len(rows))
            self.assertTrue(all(row[0] is None and row[2] == "1.5" and row[3] == 1 for row in rows))
            self.assertEqual([], connection.execute("PRAGMA foreign_key_check").fetchall())

    def test_binding_is_explicit_idempotent_and_conflicting_content_is_rejected(self):
        self.generate()
        first = self.release()
        self.assertEqual(0, first.returncode, first.stderr)
        self.assertEqual(0, self.release().returncode)
        before = self.database.read_bytes()
        result = self.release("b" * 64)
        self.assertNotEqual(0, result.returncode)
        self.assertIn("摘要", result.stderr)
        self.assertEqual(before, self.database.read_bytes())

    def test_binding_cannot_change_external_mapping_or_existing_display_name(self):
        self.generate()
        result = self.release(external_name="another_model")
        self.assertNotEqual(0, result.returncode)
        self.assertIn("外部", result.stderr)
        with sqlite3.connect(self.database) as connection:
            self.assertIsNone(connection.execute("SELECT package_digest FROM plugin_release "
                                                 "WHERE plugin_id='model.bellhop_ioa'").fetchone()[0])

    def test_release_versions_and_unrelated_disabled_registrations_survive_updates(self):
        self.generate()
        self.assertEqual(0, self.release().returncode)
        result = self.release("b" * 64, version="2.0", external_version="2.0")
        self.assertEqual(0, result.returncode, result.stderr)
        with sqlite3.connect(self.database) as connection:
            connection.execute("UPDATE plugin SET enabled=0 WHERE plugin_id='model.ram_ioa'")
        self.assertEqual(0, self.release().returncode)
        with sqlite3.connect(self.database) as connection:
            self.assertEqual(0, connection.execute("SELECT enabled FROM plugin WHERE plugin_id='model.ram_ioa'").fetchone()[0])
            self.assertEqual(2, connection.execute("SELECT count(*) FROM plugin_release WHERE plugin_id='model.bellhop_ioa'").fetchone()[0])

    def test_invalid_plugin_id_and_digest_do_not_mutate_database(self):
        self.generate()
        for fields in [{"plugin_id": "../model"}, {"plugin_id": "Model.upper"}, {"package_digest": "A" * 64},
                       {"version": "1.5\nBad: header"}, {"display_name": "invalid\0name"}]:
            before = self.database.read_bytes()
            result = self.release(**fields)
            self.assertNotEqual(0, result.returncode, fields)
            self.assertEqual(before, self.database.read_bytes())

    def test_known_legacy_mapping_preserves_name_version_and_disabled_state(self):
        self.create_legacy([("model", "", 1, "am_bellhop_kylin_lib_IOA", "1.5", 0)])
        result = self.migrate()
        self.assertEqual(0, result.returncode, result.stderr)
        with sqlite3.connect(self.database) as connection:
            self.assertEqual(("model.bellhop_ioa", "1.5", None, "am_bellhop_kylin_lib_IOA", "1.5", 0),
                             connection.execute("SELECT * FROM plugin_release").fetchone())
        self.assertTrue(list(self.directory.glob("plugin.db.v5.*.bak")))

    def test_unknown_legacy_identity_requires_an_explicit_mapping(self):
        self.create_legacy([("model", "site", 88, "站点模型", "9.0", 0)])
        before = self.database.read_bytes()
        result = self.migrate()
        self.assertNotEqual(0, result.returncode)
        self.assertIn("映射", result.stderr)
        self.assertEqual(before, self.database.read_bytes())
        mapping = self.directory / "mapping.json"
        mapping.write_text(json.dumps([{"type": "model", "subtype": "site", "id": 88, "name": "站点模型",
                                       "plugin_id": "site.acoustic", "source": "external", "adapter": "model"}], ensure_ascii=False))
        result = self.migrate("--identity-map", mapping)
        self.assertEqual(0, result.returncode, result.stderr)
        with sqlite3.connect(self.database) as connection:
            self.assertEqual(("站点模型", "9.0", 0), connection.execute("SELECT external_name, external_version, enabled FROM plugin_release").fetchone())

    def test_legacy_host_registration_is_retained_as_unbound_provenance(self):
        self.create_legacy([("host", "", 1001, "demo_model", "1.0", 1)])
        result = self.migrate()
        self.assertEqual(0, result.returncode, result.stderr)
        with sqlite3.connect(self.database) as connection:
            self.assertEqual(("legacy_iplugin", 1), connection.execute("SELECT adapter, enabled FROM plugin").fetchone())
            self.assertEqual((None, "demo_model", "1.0", 1), connection.execute("SELECT package_digest, external_name, external_version, enabled FROM plugin_release").fetchone())

    def test_preflight_migration_does_not_modify_source_or_create_a_backup(self):
        self.create_legacy([("model", "", 1, "am_bellhop_kylin_lib_IOA", "1.5", 1)])
        before = self.database.read_bytes()
        result = self.migrate("--check-only")
        self.assertEqual(0, result.returncode, result.stderr)
        self.assertEqual(before, self.database.read_bytes())
        self.assertEqual([], list(self.directory.glob("*.bak")))

    def test_current_validation_rejects_missing_constraints(self):
        with sqlite3.connect(self.database) as connection:
            connection.executescript("CREATE TABLE plugin(plugin_id TEXT PRIMARY KEY,display_name TEXT,source TEXT,adapter TEXT,enabled INTEGER);"
                                     "CREATE TABLE plugin_release(plugin_id TEXT,version TEXT,package_digest TEXT,external_name TEXT,external_version TEXT,enabled INTEGER);PRAGMA user_version=6;")
        result = self.migrate("--require-current")
        self.assertNotEqual(0, result.returncode)

    def test_generator_failure_preserves_existing_output(self):
        self.database.write_bytes(b"preserved original database")
        bad = self.directory / "bad.sql"
        bad.write_text("INSERT INTO absent VALUES(1);")
        result = run_tool(GENERATOR, "--schema", SCHEMA, "--data", bad, "--output", self.database)
        self.assertNotEqual(0, result.returncode)
        self.assertEqual(b"preserved original database", self.database.read_bytes())

    def test_versions_two_three_and_four_follow_the_audited_chain(self):
        for version, creator in [(2, create_v2_database), (3, create_v3_database), (4, create_v4_database)]:
            with self.subTest(version=version):
                if self.database.exists():
                    self.database.unlink()
                if version == 2:
                    creator(self.database)
                else:
                    creator(self.database, [(1, "model", "am_bellhop_kylin_lib_IOA", "1.5", 1),
                                             (1001, "host", "demo_model", "1.0", 0)])
                extra = ()
                with sqlite3.connect(self.database) as connection:
                    if version == 2:
                        for mapping in json.loads((MIGRATIONS / "005_to_006.json").read_text()):
                            if mapping["type"] == "model":
                                connection.execute("UPDATE plugin_info SET name=? WHERE plugin_id=?", (mapping["name"], mapping["id"]))
                        site_map = self.directory / "site-mapping.json"
                        site_map.write_text(json.dumps([{"type": "model", "subtype": "", "id": 100, "name": "site-model",
                                                        "plugin_id": "site.model", "source": "external", "adapter": "model"}]))
                        extra = ("--identity-map", site_map)
                result = self.migrate(*extra)
                self.assertEqual(0, result.returncode, result.stderr)
                with sqlite3.connect(self.database) as connection:
                    self.assertEqual(7, connection.execute("PRAGMA user_version").fetchone()[0])
                    self.assertEqual(("am_bellhop_kylin_lib_IOA", "1.5", None), connection.execute(
                        "SELECT external_name,external_version,package_digest FROM plugin_release WHERE plugin_id='model.bellhop_ioa'").fetchone())

    def test_unknown_future_version_and_missing_sql_preserve_source(self):
        self.create_legacy([("model", "", 1, "am_bellhop_kylin_lib_IOA", "1.5", 1)])
        with sqlite3.connect(self.database) as connection:
            connection.execute("PRAGMA user_version=99")
        before = self.database.read_bytes()
        self.assertNotEqual(0, self.migrate().returncode)
        self.assertEqual(before, self.database.read_bytes())
        with sqlite3.connect(self.database) as connection:
            connection.execute("PRAGMA user_version=5")
        before = self.database.read_bytes()
        empty = self.directory / "empty-migrations"
        empty.mkdir()
        result = run_tool(MIGRATOR, "--database", self.database, "--migrations", empty)
        self.assertNotEqual(0, result.returncode)
        self.assertEqual(before, self.database.read_bytes())

    def test_schema_rejects_invalid_identifiers_unbound_versions_and_foreign_keys(self):
        self.generate()
        with sqlite3.connect(self.database) as connection:
            connection.execute("PRAGMA foreign_keys=ON")
            for plugin_id in ["Upper", "../path", "bad id", "a" * 129, "a\0b"]:
                with self.assertRaises(sqlite3.IntegrityError):
                    connection.execute("INSERT INTO plugin VALUES(?, '无效', '', 1)", (plugin_id,))
            with self.assertRaises(sqlite3.IntegrityError):
                connection.execute("INSERT INTO plugin_release VALUES('absent','1.0',NULL,NULL,NULL,1)")
            with self.assertRaises(sqlite3.IntegrityError):
                connection.execute("INSERT INTO plugin_release VALUES('dcp.acoustic','1.0',NULL,'孤立名称',NULL,1)")

    def test_current_check_is_read_only_and_registration_does_not_enable_disabled_release(self):
        self.generate()
        with sqlite3.connect(self.database) as connection:
            connection.execute("UPDATE plugin_release SET enabled=0 WHERE plugin_id='model.bellhop_ioa'")
        before = self.database.read_bytes()
        result = self.migrate("--require-current")
        self.assertEqual(0, result.returncode, result.stderr)
        self.assertEqual(before, self.database.read_bytes())
        self.assertEqual(0, self.release().returncode)
        with sqlite3.connect(self.database) as connection:
            self.assertEqual(0, connection.execute("SELECT enabled FROM plugin_release WHERE plugin_id='model.bellhop_ioa'").fetchone()[0])

    def create_v6(self):
        with sqlite3.connect(self.database) as connection:
            connection.executescript((ROOT / "test/fixtures/model/LegacyPluginSchemaV6.sql").read_text())
            connection.execute("INSERT INTO plugin VALUES('test.native','直接实现','builtin','',0)")
            connection.execute("INSERT INTO plugin VALUES('test.model','模型实现','external','model',1)")
            connection.execute("INSERT INTO plugin_release VALUES('test.native','1.0',?,NULL,NULL,0)", ("a" * 64,))
            connection.execute("INSERT INTO plugin_release VALUES('test.model','2.0',?,'模型原名称','9.0',1)", ("b" * 64,))
            connection.execute("INSERT INTO plugin_release VALUES('test.model','3.0',NULL,'模型原名称','10.0',0)")

    def test_v6_migration_preserves_bound_unbound_disabled_and_external_identity(self):
        self.create_v6()
        with sqlite3.connect(self.database) as connection:
            plugins = connection.execute("SELECT plugin_id,display_name,adapter,enabled FROM plugin ORDER BY plugin_id").fetchall()
            releases = connection.execute("SELECT * FROM plugin_release ORDER BY plugin_id,version").fetchall()
        result = self.migrate()
        self.assertEqual(0, result.returncode, result.stderr)
        with sqlite3.connect(self.database) as connection:
            self.assertEqual(7, connection.execute("PRAGMA user_version").fetchone()[0])
            self.assertEqual(plugins, connection.execute("SELECT * FROM plugin ORDER BY plugin_id").fetchall())
            self.assertEqual(releases, connection.execute("SELECT * FROM plugin_release ORDER BY plugin_id,version").fetchall())
            self.assertNotIn("source", [row[1] for row in connection.execute("PRAGMA table_info(plugin)")])
            self.assertEqual([], connection.execute("PRAGMA foreign_key_check").fetchall())
            with self.assertRaises(sqlite3.IntegrityError):
                connection.execute("UPDATE plugin_release SET package_digest=? WHERE plugin_id='test.native'", ("c" * 64,))
        before = self.database.read_bytes()
        self.assertEqual(0, self.migrate().returncode)
        self.assertEqual(before, self.database.read_bytes())
        self.assertEqual(1, len(list(self.directory.glob("plugin.db.v6.*.bak"))))

    def test_v6_preflight_does_not_change_database_or_create_backup(self):
        self.create_v6()
        before = self.database.read_bytes()
        result = self.migrate("--check-only")
        self.assertEqual(0, result.returncode, result.stderr)
        self.assertEqual(before, self.database.read_bytes())
        self.assertEqual([], list(self.directory.glob("*.bak")))

    def test_v6_migration_failure_preserves_original_database(self):
        self.create_v6()
        before = self.database.read_bytes()
        migrations = self.directory / "broken-migrations"
        shutil.copytree(MIGRATIONS, migrations)
        step = migrations / "006_to_007.sql"
        step.write_text(step.read_text().replace("DROP TABLE plugin;", "DROP TABLE plugin;\nINVALID SQL;"))
        result = run_tool(MIGRATOR, "--database", self.database, "--migrations", migrations)
        self.assertNotEqual(0, result.returncode)
        self.assertEqual(before, self.database.read_bytes())
        self.assertEqual([], list(self.directory.glob("*.bak")))

    def test_v6_invalid_source_is_rejected_only_at_legacy_migration_boundary(self):
        self.create_v6()
        with sqlite3.connect(self.database) as connection:
            connection.execute("PRAGMA ignore_check_constraints=ON")
            connection.execute("UPDATE plugin SET source='unknown' WHERE plugin_id='test.native'")
        before = self.database.read_bytes()
        self.assertNotEqual(0, self.migrate().returncode)
        self.assertEqual(before, self.database.read_bytes())

    def test_new_registration_rejects_retired_source_field_without_writing(self):
        self.generate()
        before = self.database.read_bytes()
        result = self.release(source="external")
        self.assertNotEqual(0, result.returncode)
        self.assertIn("source", result.stderr)
        self.assertEqual(before, self.database.read_bytes())

    def test_repeated_migration_does_not_overwrite_a_previous_backup(self):
        self.create_legacy([("model", "", 1, "am_bellhop_kylin_lib_IOA", "1.5", 1)])
        sentinel = self.directory / "plugin.db.v5.previous.bak"
        sentinel.write_bytes(b"old backup remains")
        self.assertEqual(0, self.migrate().returncode)
        self.assertEqual(b"old backup remains", sentinel.read_bytes())
        before = self.database.read_bytes()
        self.assertEqual(0, self.migrate().returncode)
        self.assertEqual(before, self.database.read_bytes())


if __name__ == "__main__":
    unittest.main()
