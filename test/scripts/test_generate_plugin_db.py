#!/usr/bin/env python3
"""plugin.db Schema v5 生成与迁移合同测试。"""

import pathlib
import sqlite3
import subprocess
import tempfile
import unittest


ROOT = pathlib.Path(__file__).resolve().parents[2]
SCHEMA = ROOT / "resources" / "db" / "plugin_schema.sql"
DATA = ROOT / "resources" / "db" / "plugin_data.sql"
MIGRATIONS = ROOT / "resources" / "db" / "migrations"
GENERATOR = ROOT / "scripts" / "build" / "generate_plugin_db.py"
MIGRATOR = ROOT / "scripts" / "deploy" / "migrate-plugin-db.py"


def run_generator(output, schema=SCHEMA, data=DATA):
    return subprocess.run(
        [
            "python3",
            str(GENERATOR),
            "--schema",
            str(schema),
            "--data",
            str(data),
            "--output",
            str(output),
        ],
        capture_output=True,
        text=True,
    )


def run_migrator(database, *extra):
    return subprocess.run(
        [
            "python3",
            str(MIGRATOR),
            "--database",
            str(database),
            "--migrations",
            str(MIGRATIONS),
            *extra,
        ],
        capture_output=True,
        text=True,
    )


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


class PluginDatabaseV5Test(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory(prefix="plugin_db_v5_")
        self.addCleanup(self.temporary.cleanup)
        self.root = pathlib.Path(self.temporary.name)

    def test_schema_is_exact_single_static_identity_table(self):
        database_path = self.root / "plugin.db"
        result = run_generator(database_path)
        self.assertEqual(0, result.returncode, result.stderr)

        with sqlite3.connect(database_path) as database:
            self.assertEqual(
                5, database.execute("PRAGMA user_version").fetchone()[0]
            )
            tables = {
                row[0]
                for row in database.execute(
                    "SELECT name FROM sqlite_master "
                    "WHERE type='table' AND name NOT LIKE 'sqlite_%'"
                )
            }
            self.assertEqual({"plugin"}, tables)
            columns = tuple(
                row[1]
                for row in database.execute("PRAGMA table_info(plugin)")
            )
            self.assertEqual(
                (
                    "type",
                    "subtype",
                    "id",
                    "name",
                    "package_version",
                    "enabled",
                ),
                columns,
            )

    def test_baseline_keeps_model_ids_and_demo_host(self):
        database_path = self.root / "plugin.db"
        self.assertEqual(0, run_generator(database_path).returncode)
        with sqlite3.connect(database_path) as database:
            model_ids = [
                row[0]
                for row in database.execute(
                    "SELECT id FROM plugin "
                    "WHERE type='model' ORDER BY id"
                )
            ]
            self.assertEqual(list(range(1, 14)), model_ids)
            host = database.execute(
                "SELECT id,name,package_version,enabled "
                "FROM plugin WHERE type='host'"
            ).fetchall()
            self.assertEqual([(1001, "demo_model", "1.0", 1)], host)
            self.assertEqual(
                "ok", database.execute("PRAGMA integrity_check").fetchone()[0]
            )

    def test_schema_accepts_composite_keys_and_rejects_invalid_subtypes(self):
        database_path = self.root / "plugin.db"
        self.assertEqual(0, run_generator(database_path).returncode)
        with sqlite3.connect(database_path) as database:
            database.execute(
                "INSERT INTO plugin(type,subtype,id,name,package_version,enabled) "
                "VALUES('model','acoustic',12,'acoustic-12','2.0',1)"
            )
            database.execute(
                "INSERT INTO plugin(type,subtype,id,name,package_version,enabled) "
                "VALUES('model','route',12,'route-12','2.0',1)"
            )
            for subtype in (
                "Acoustic",
                "_acoustic",
                "-acoustic",
                "acoustic/path",
                "acoustic.path",
                "acoustic%2fpath",
                "声场",
                "a" * 65,
            ):
                with self.assertRaises(sqlite3.IntegrityError, msg=subtype):
                    database.execute(
                        "INSERT INTO plugin(type,subtype,id,name,package_version,enabled) "
                        "VALUES('model',?,?,?, '2.0',1)",
                        (subtype, 10000 + len(subtype), f"invalid-{len(subtype)}"),
                    )

    def test_v4_to_v5_maps_existing_identity_to_empty_subtype(self):
        database_path = self.root / "plugin.db"
        rows = [
            (7, "model", "known_model", "1.5", 1),
            (100, "model", "site-model", "9.0", 0),
            (1001, "host", "demo_model", "1.0", 1),
        ]
        create_v4_database(database_path, rows)

        result = run_migrator(database_path)

        self.assertEqual(0, result.returncode, result.stderr)
        self.assertTrue(pathlib.Path(f"{database_path}.v4.bak").is_file())
        with sqlite3.connect(database_path) as database:
            self.assertEqual(5, database.execute("PRAGMA user_version").fetchone()[0])
            self.assertEqual(
                [(plugin_type, "", plugin_id, name, version, enabled)
                 for plugin_id, plugin_type, name, version, enabled in rows],
                database.execute(
                    "SELECT type,subtype,id,name,package_version,enabled "
                    "FROM plugin ORDER BY id"
                ).fetchall(),
            )

    def test_migrator_accepts_composite_identity(self):
        database_path = self.root / "plugin.db"
        self.assertEqual(0, run_generator(database_path).returncode)
        with sqlite3.connect(database_path) as database:
            database.execute(
                "INSERT INTO plugin(type,subtype,id,name,package_version,enabled) "
                "VALUES('model','acoustic',12,'acoustic-12','2.0',1)"
            )

        result = run_migrator(database_path, "--require-current")

        self.assertEqual(0, result.returncode, result.stderr)
        self.assertIn("严格校验通过", result.stdout)

    def test_migrator_accepts_same_id_with_different_subtype(self):
        database_path = self.root / "plugin.db"
        self.assertEqual(0, run_generator(database_path).returncode)
        with sqlite3.connect(database_path) as database:
            database.execute(
                "INSERT INTO plugin(type,subtype,id,name,package_version,enabled) "
                "VALUES('model','route',7,'route-7','2.0',1)"
            )
            database.execute(
                "INSERT INTO plugin(type,subtype,id,name,package_version,enabled) "
                "VALUES('model','acoustic',7,'acoustic-7','2.0',1)"
            )

        result = run_migrator(database_path, "--require-current")

        self.assertEqual(0, result.returncode, result.stderr)
        with sqlite3.connect(database_path) as database:
            self.assertEqual(
                3,
                database.execute(
                    "SELECT COUNT(*) FROM plugin WHERE id=7"
                ).fetchone()[0],
            )

    def test_migrator_accepts_same_id_with_different_type(self):
        database_path = self.root / "plugin.db"
        self.assertEqual(0, run_generator(database_path).returncode)
        with sqlite3.connect(database_path) as database:
            database.execute(
                "INSERT INTO plugin(type,subtype,id,name,package_version,enabled) "
                "VALUES('host','',7,'shared_id_host','1.0',1)"
            )

        result = run_migrator(database_path, "--require-current")

        self.assertEqual(0, result.returncode, result.stderr)
        with sqlite3.connect(database_path) as database:
            rows = database.execute(
                "SELECT type,subtype,id FROM plugin WHERE id=7 ORDER BY type"
            ).fetchall()
            self.assertEqual([("host", "", 7), ("model", "", 7)], rows)

    def test_generator_rejects_extra_or_legacy_tables(self):
        broken_schema = self.root / "broken.sql"
        broken_schema.write_text(
            SCHEMA.read_text(encoding="utf-8").replace(
                "PRAGMA user_version = 5;",
                "CREATE TABLE model_info(plugin_id INTEGER);"
                "PRAGMA user_version = 5;",
            ),
            encoding="utf-8",
        )
        result = run_generator(
            self.root / "broken.db", schema=broken_schema
        )
        self.assertNotEqual(0, result.returncode)
        self.assertIn("期望仅包含 plugin", result.stderr)

    def test_generator_failure_does_not_replace_existing_database(self):
        output = self.root / "plugin.db"
        output.write_bytes(b"sentinel")
        broken_data = self.root / "broken-data.sql"
        broken_data.write_text(
            DATA.read_text(encoding="utf-8").replace(
                "'demo_model'", "' demo_model '"
            ),
            encoding="utf-8",
        )
        result = run_generator(output, data=broken_data)
        self.assertNotEqual(0, result.returncode)
        self.assertEqual(b"sentinel", output.read_bytes())

    def test_v3_to_v5_preserves_all_identity_values_and_ids(self):
        database_path = self.root / "plugin.db"
        rows = [
            (7, "model", "known_model", "1.5", 1),
            (100, "model", "site-model", "9.0", 0),
            (1001, "host", "demo_model", "1.0", 1),
        ]
        create_v3_database(database_path, rows)

        result = run_migrator(database_path)
        self.assertEqual(0, result.returncode, result.stderr)
        self.assertTrue(pathlib.Path(f"{database_path}.v3.bak").is_file())

        with sqlite3.connect(database_path) as database:
            self.assertEqual(
                5, database.execute("PRAGMA user_version").fetchone()[0]
            )
            actual = database.execute(
                "SELECT id,type,name,package_version,enabled "
                "FROM plugin ORDER BY id"
            ).fetchall()
            self.assertEqual(rows, actual)
            self.assertEqual({"plugin"}, {
                row[0] for row in database.execute(
                    "SELECT name FROM sqlite_master "
                    "WHERE type='table' AND name NOT LIKE 'sqlite_%'"
                )
            })

    def test_v3_to_v5_preserves_disabled_demo_host(self):
        database_path = self.root / "plugin.db"
        rows = [
            (7, "model", "known_model", "1.5", 1),
            (1001, "host", "demo_model", "1.0", 0),
        ]
        create_v3_database(database_path, rows)

        result = run_migrator(database_path)
        self.assertEqual(0, result.returncode, result.stderr)
        with sqlite3.connect(database_path) as database:
            self.assertEqual(
                (1001, "host", "demo_model", "1.0", 0),
                database.execute(
                    "SELECT id,type,name,package_version,enabled "
                    "FROM plugin WHERE id=1001"
                ).fetchone(),
            )

    def test_v2_to_v5_runs_explicit_chain_and_preserves_site_record(self):
        database_path = self.root / "plugin.db"
        create_v2_database(database_path)

        check = run_migrator(database_path, "--check-only")
        self.assertEqual(0, check.returncode, check.stderr)
        with sqlite3.connect(database_path) as database:
            self.assertEqual(
                2, database.execute("PRAGMA user_version").fetchone()[0]
            )

        result = run_migrator(database_path)
        self.assertEqual(0, result.returncode, result.stderr)
        self.assertTrue(pathlib.Path(f"{database_path}.v2.bak").is_file())
        with sqlite3.connect(database_path) as database:
            self.assertEqual(
                (100, "model", "site-model", "9.0", 0),
                database.execute(
                    "SELECT id,type,name,package_version,enabled "
                    "FROM plugin WHERE id=100"
                ).fetchone(),
            )
            self.assertEqual(
                (1001, "host", "demo_model", "1.0", 1),
                database.execute(
                    "SELECT id,type,name,package_version,enabled "
                    "FROM plugin WHERE id=1001"
                ).fetchone(),
            )

    def test_conflict_failure_leaves_source_database_unchanged(self):
        database_path = self.root / "plugin.db"
        create_v2_database(database_path, conflict_id=True)
        before = database_path.read_bytes()

        result = run_migrator(database_path)
        self.assertNotEqual(0, result.returncode)
        self.assertIn("plugin_id=1001", result.stderr)
        self.assertEqual(before, database_path.read_bytes())
        with sqlite3.connect(database_path) as database:
            self.assertEqual(
                2, database.execute("PRAGMA user_version").fetchone()[0]
            )
        self.assertFalse(pathlib.Path(f"{database_path}.v2.bak").exists())

    def test_v5_constraint_failure_leaves_v3_source_unchanged(self):
        database_path = self.root / "plugin.db"
        create_v3_database(
            database_path,
            [
                (7, "model", " padded ", "1.5", 1),
                (1001, "host", "demo_model", "1.0", 1),
            ],
        )
        before = database_path.read_bytes()

        result = run_migrator(database_path)
        self.assertNotEqual(0, result.returncode)
        self.assertEqual(before, database_path.read_bytes())
        with sqlite3.connect(database_path) as database:
            self.assertEqual(
                3, database.execute("PRAGMA user_version").fetchone()[0]
            )

    def test_require_current_rejects_migratable_v3_database(self):
        database_path = self.root / "plugin.db"
        create_v3_database(database_path)

        result = run_migrator(database_path, "--require-current")

        self.assertNotEqual(0, result.returncode)
        self.assertIn("user_version=3", result.stderr)
        self.assertIn("期望 5", result.stderr)
        self.assertNotIn("表集合", result.stderr)
        with sqlite3.connect(database_path) as database:
            self.assertEqual(
                3, database.execute("PRAGMA user_version").fetchone()[0]
            )

    def test_require_current_accepts_strict_v5_database(self):
        database_path = self.root / "plugin.db"
        self.assertEqual(0, run_generator(database_path).returncode)

        result = run_migrator(database_path, "--require-current")

        self.assertEqual(0, result.returncode, result.stderr)
        self.assertIn("严格校验通过", result.stdout)

    def test_current_v5_is_validated_without_backup(self):
        database_path = self.root / "plugin.db"
        self.assertEqual(0, run_generator(database_path).returncode)
        result = run_migrator(database_path)
        self.assertEqual(0, result.returncode, result.stderr)
        self.assertIn("已是 Schema v5", result.stdout)
        self.assertFalse(pathlib.Path(f"{database_path}.v5.bak").exists())

    def test_current_v5_without_required_constraints_is_rejected(self):
        database_path = self.root / "plugin.db"
        with sqlite3.connect(database_path) as database:
            database.executescript(
                """
                CREATE TABLE plugin(
                    type TEXT NOT NULL,
                    subtype TEXT NOT NULL DEFAULT '',
                    id INTEGER NOT NULL,
                    name TEXT NOT NULL,
                    package_version TEXT NOT NULL,
                    enabled INTEGER NOT NULL,
                    PRIMARY KEY(type, subtype, id)
                );
                INSERT INTO plugin VALUES(
                    'host', '', 1001, 'demo_model', '1.0', 1
                );
                PRAGMA user_version=5;
                """
            )
        result = run_migrator(database_path)
        self.assertNotEqual(0, result.returncode)
        self.assertIn("约束未生效", result.stderr)

    def test_current_v5_without_static_identity_unique_is_rejected(self):
        database_path = self.root / "plugin.db"
        with sqlite3.connect(database_path) as database:
            database.executescript(
                """
                CREATE TABLE plugin(
                    type TEXT NOT NULL CHECK(type IN ('model','host')),
                    subtype TEXT NOT NULL DEFAULT '' CHECK(
                        subtype='' OR (
                            length(subtype) BETWEEN 1 AND 64
                            AND substr(subtype,1,1) GLOB '[a-z0-9]'
                            AND subtype NOT GLOB '*[^a-z0-9_-]*'
                        )
                    ),
                    id INTEGER NOT NULL CHECK(id > 0),
                    name TEXT NOT NULL CHECK(length(name)>0 AND name=trim(name)),
                    package_version TEXT NOT NULL CHECK(
                        length(package_version)>0
                        AND package_version=trim(package_version)
                    ),
                    enabled INTEGER NOT NULL CHECK(enabled IN (0,1)),
                    PRIMARY KEY(type,subtype,id)
                );
                INSERT INTO plugin VALUES(
                    'host', '', 1001, 'demo_model', '1.0', 1
                );
                PRAGMA user_version=5;
                """
            )

        result = run_migrator(database_path)

        self.assertNotEqual(0, result.returncode)
        self.assertIn("约束未生效", result.stderr)

    def test_unsupported_version_is_rejected(self):
        database_path = self.root / "plugin.db"
        with sqlite3.connect(database_path) as database:
            database.execute("CREATE TABLE legacy(id INTEGER)")
            database.execute("PRAGMA user_version=1")
        result = run_migrator(database_path)
        self.assertNotEqual(0, result.returncode)
        self.assertIn("不支持从 Schema v1", result.stderr)


if __name__ == "__main__":
    unittest.main()
