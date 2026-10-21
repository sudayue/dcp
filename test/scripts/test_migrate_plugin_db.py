#!/usr/bin/env python3
"""Schema 12 纯身份迁移、历史版本移除与只读迁移边界回归。"""

from contextlib import closing
from pathlib import Path
import shutil
import sqlite3
import subprocess
import sys
import tempfile
import unittest

sys.dont_write_bytecode = True
ROOT = Path(__file__).resolve().parents[2]
MIGRATOR = ROOT / "scripts/deploy/migrate-plugin-db.py"
MIGRATIONS = ROOT / "resources/db/migrations"
sys.path.insert(0, str(ROOT / "scripts/deploy"))
from plugin_registry import validate_registry


class PluginMigrationTest(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory(prefix="dcp-migration-")
        self.addCleanup(self.temporary.cleanup)
        self.directory = Path(self.temporary.name)
        self.database = self.directory / "plugin.db"

    def run_migration(self, *arguments, migrations=MIGRATIONS):
        return subprocess.run(
            [sys.executable, str(MIGRATOR), "--database", str(self.database),
             "--migrations", str(migrations), *map(str, arguments)], capture_output=True, text=True,
        )

    def create_v10(self, releases=None, display_name=""):
        if releases is None:
            releases = [("1.5", "原始模型", "1.5"), ("2.0+build.1", "原始模型", "2.0+build.1")]
        with closing(sqlite3.connect(self.database)) as connection, connection:
            connection.executescript((MIGRATIONS / "schema_010.sql").read_text(encoding="utf-8"))
            connection.execute("INSERT INTO plugin VALUES(?,?,?,?,?)",
                               ("model.propogation.2", display_name, "model", "propogation", "2"))
            connection.execute("INSERT INTO plugin VALUES('dcp.acoustic','声学','',NULL,NULL)")
            connection.execute("INSERT INTO plugin VALUES('custom.native','自定义','native',NULL,NULL)")
            connection.execute("INSERT INTO plugin_release VALUES('dcp.acoustic','V1.6.1',NULL,NULL)")
            connection.executemany("INSERT INTO plugin_release VALUES('model.propogation.2',?,?,?)", releases)

    def create_v11(self):
        with closing(sqlite3.connect(self.database)) as connection, connection:
            connection.executescript((MIGRATIONS / "schema_011.sql").read_text(encoding="utf-8"))
            connection.executemany("INSERT INTO plugin VALUES(?,?,?,?,?,?)", [
                ("dcp.acoustic", "", "", None, None, None),
                ("custom.native", " ", "native", None, None, None),
                ("model.propogation.2", "含\0控制\n字符", "model", "propogation", "2", "原始模型"),
                ("model.propogation.3", "未登记版本", "model", "propogation", "3", "另一个模型"),
            ])
            connection.executemany("INSERT INTO plugin_release VALUES(?,?)", [
                ("dcp.acoustic", "V1.6.1"), ("model.propogation.2", "1.0"),
                ("model.propogation.2", "9.0+build.7"),
            ])

    def snapshot(self):
        state = self.database.stat()
        return self.database.read_bytes(), state.st_mtime_ns, state.st_mode & 0o777

    def assert_rejected_without_changes(self, message=None):
        original = self.snapshot()
        for arguments in (("--check-only",), ()):
            with self.subTest(arguments=arguments):
                result = self.run_migration(*arguments)
                self.assertNotEqual(result.returncode, 0, result.stdout)
                if message is not None:
                    self.assertIn(message, result.stderr)
                self.assertEqual(self.snapshot(), original)
                self.assertEqual(list(self.directory.glob("*.bak")), [])
                self.assertEqual(list(self.directory.glob(".plugin_db_migrate_*")), [])

    def test_v10_preserves_identity_display_loaders_and_backs_up_all_versions(self):
        self.create_v10(display_name="含\0控制\n\r\x1b字符")
        self.database.chmod(0o640)
        result = self.run_migration()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("v10 迁移到 v12", result.stdout)
        self.assertEqual(self.database.stat().st_mode & 0o777, 0o640)
        with closing(sqlite3.connect(self.database)) as connection:
            validate_registry(connection)
            self.assertEqual(connection.execute("SELECT * FROM plugin ORDER BY plugin_id").fetchall(), [
                ("custom.native", "自定义", "native", None, None, None),
                ("dcp.acoustic", "声学", "", None, None, None),
                ("model.propogation.2", "含\0控制\n\r\x1b字符", "model", "propogation", "2", "原始模型"),
            ])
            self.assertEqual(connection.execute("SELECT name FROM sqlite_master WHERE type='table'").fetchall(),
                             [("plugin",)])
            self.assertEqual([row[1] for row in connection.execute("PRAGMA table_info(plugin)")],
                             ["plugin_id", "display_name", "adapter", "function_type", "model_id", "external_name"])
        backups = list(self.directory.glob("plugin.db.v10.*.bak"))
        self.assertEqual(len(backups), 1)
        with closing(sqlite3.connect(backups[0])) as connection:
            self.assertEqual(connection.execute("PRAGMA user_version").fetchone()[0], 10)
            self.assertEqual(connection.execute("SELECT * FROM plugin WHERE plugin_id='model.propogation.2'").fetchone(),
                             ("model.propogation.2", "含\0控制\n\r\x1b字符", "model", "propogation", "2"))
            self.assertEqual(connection.execute(
                "SELECT * FROM plugin_release WHERE plugin_id='model.propogation.2' ORDER BY version").fetchall(),
                [("model.propogation.2", "1.5", "原始模型", "1.5"),
                 ("model.propogation.2", "2.0+build.1", "原始模型", "2.0+build.1")])
        self.assertEqual(backups[0].stat().st_mode & 0o777, 0o640)
        migrated = self.snapshot()
        for arguments in ((), ("--check-only",), ("--require-current",)):
            repeated = self.run_migration(*arguments)
            self.assertEqual(repeated.returncode, 0, repeated.stderr)
            self.assertEqual(self.snapshot(), migrated)
            self.assertEqual(list(self.directory.glob("*.bak")), backups)

    def test_check_only_reads_readonly_v10_without_backup_or_replacement(self):
        self.create_v10()
        self.database.chmod(0o444)
        original = self.snapshot()
        result = self.run_migration("--check-only")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("v10->v12 迁移预检通过", result.stdout)
        self.assertEqual(self.snapshot(), original)
        self.assertEqual(list(self.directory.glob("*.bak")), [])
        current = self.run_migration("--require-current")
        self.assertNotEqual(current.returncode, 0)
        self.assertEqual(self.snapshot(), original)

    def test_readonly_current_database_validation_is_idempotent(self):
        self.create_v10()
        migrated = self.run_migration()
        self.assertEqual(migrated.returncode, 0, migrated.stderr)
        self.database.chmod(0o444)
        original = self.snapshot()
        backups = list(self.directory.glob("*.bak"))
        for arguments in ((), ("--check-only",), ("--require-current",)):
            result = self.run_migration(*arguments)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(self.snapshot(), original)
            self.assertEqual(list(self.directory.glob("*.bak")), backups)

    def test_different_external_names_for_one_model_are_not_merged(self):
        self.create_v10(releases=[("1.0", "包一", "1.0"), ("2.0", "包二", "2.0")])
        self.assert_rejected_without_changes("external_name 不一致")

    def test_v11_preserves_every_identity_even_without_historical_release(self):
        self.create_v11()
        with closing(sqlite3.connect(self.database)) as connection:
            identities = connection.execute("SELECT * FROM plugin ORDER BY plugin_id").fetchall()
            releases = connection.execute("SELECT * FROM plugin_release ORDER BY plugin_id,version").fetchall()
        original = self.snapshot()
        checked = self.run_migration("--check-only")
        self.assertEqual(checked.returncode, 0, checked.stderr)
        self.assertEqual(self.snapshot(), original)
        self.assertEqual(list(self.directory.glob("*.bak")), [])
        migrated = self.run_migration()
        self.assertEqual(migrated.returncode, 0, migrated.stderr)
        self.assertIn("v11 迁移到 v12", migrated.stdout)
        with closing(sqlite3.connect(self.database)) as connection:
            validate_registry(connection)
            self.assertEqual(connection.execute("SELECT * FROM plugin ORDER BY plugin_id").fetchall(), identities)
            self.assertEqual(connection.execute("SELECT name FROM sqlite_master WHERE type='table'").fetchall(),
                             [("plugin",)])
        backups = list(self.directory.glob("plugin.db.v11.*.bak"))
        self.assertEqual(len(backups), 1)
        with closing(sqlite3.connect(backups[0])) as connection:
            self.assertEqual(connection.execute("PRAGMA user_version").fetchone()[0], 11)
            self.assertEqual(connection.execute("SELECT * FROM plugin ORDER BY plugin_id").fetchall(), identities)
            self.assertEqual(connection.execute("SELECT * FROM plugin_release ORDER BY plugin_id,version").fetchall(),
                             releases)

    def test_v11_invalid_historical_release_is_rejected_before_removal(self):
        self.create_v11()
        with closing(sqlite3.connect(self.database)) as connection, connection:
            connection.execute("UPDATE plugin_release SET version='1.0-01' WHERE version='1.0'")
        self.assert_rejected_without_changes("Schema v11 插件发布身份非法")

    def test_v11_missing_historical_constraint_is_rejected(self):
        schema = (MIGRATIONS / "schema_011.sql").read_text(encoding="utf-8")
        schema = schema.replace("length(CAST(display_name AS BLOB)) <= 512", "1")
        with closing(sqlite3.connect(self.database)) as connection:
            connection.executescript(schema)
        self.assert_rejected_without_changes("Schema v11 约束未生效")

    def test_different_version_text_does_not_gate_identity_migration(self):
        for version, external_version in (("1.5", "V1.5"), ("2.0+build.1", "2.0"), ("V1.5", "1.5")):
            with self.subTest(version=version, external_version=external_version):
                self.database.unlink(missing_ok=True)
                self.create_v10(releases=[(version, "原始模型", external_version)])
                checked = self.run_migration("--check-only")
                self.assertEqual(checked.returncode, 0, checked.stderr)
                result = self.run_migration()
                self.assertEqual(result.returncode, 0, result.stderr)
                with closing(sqlite3.connect(self.database)) as connection:
                    validate_registry(connection)
                    self.assertEqual(connection.execute(
                        "SELECT external_name FROM plugin WHERE plugin_id='model.propogation.2'").fetchone(),
                        ("原始模型",))
                backup = next(self.directory.glob("plugin.db.v10.*.bak"))
                with closing(sqlite3.connect(backup)) as connection:
                    self.assertEqual(connection.execute(
                        "SELECT version,external_version FROM plugin_release WHERE plugin_id='model.propogation.2'"
                    ).fetchone(), (version, external_version))
                backup.unlink()

    def test_model_without_release_has_no_stable_external_name(self):
        self.create_v10(releases=[])
        self.assert_rejected_without_changes("Model 缺少可上移的外部匹配名")

    def test_missing_invalid_or_foreign_release_fields_are_rejected(self):
        corruptions = [
            "UPDATE plugin_release SET external_name=NULL,external_version=NULL WHERE plugin_id LIKE 'model.%'",
            "UPDATE plugin_release SET external_version=NULL WHERE plugin_id LIKE 'model.%'",
            "UPDATE plugin_release SET version='1.0-01' WHERE version='1.5'",
            "UPDATE plugin_release SET external_name=char(9)||'模型' WHERE plugin_id LIKE 'model.%'",
            "UPDATE plugin_release SET external_name='外部包',external_version=version WHERE plugin_id='dcp.acoustic'",
            "INSERT INTO plugin_release VALUES('unknown.identity','1.0',NULL,NULL)",
        ]
        for statement in corruptions:
            with self.subTest(statement=statement):
                self.database.unlink(missing_ok=True)
                self.create_v10()
                with closing(sqlite3.connect(self.database)) as connection, connection:
                    connection.execute("PRAGMA foreign_keys=OFF")
                    connection.execute("PRAGMA ignore_check_constraints=ON")
                    connection.execute(statement)
                self.assert_rejected_without_changes()

    def test_missing_historical_release_column_is_rejected(self):
        with closing(sqlite3.connect(self.database)) as connection, connection:
            connection.executescript(
                "CREATE TABLE plugin(plugin_id TEXT NOT NULL PRIMARY KEY,display_name TEXT NOT NULL,"
                "adapter TEXT NOT NULL,function_type TEXT,model_id TEXT);"
                "CREATE TABLE plugin_release(plugin_id TEXT NOT NULL,version TEXT NOT NULL,external_name TEXT,"
                "PRIMARY KEY(plugin_id,version));PRAGMA user_version=10;"
            )
        self.assert_rejected_without_changes("plugin_release 列合同不匹配")

    def test_v10_constraints_are_checked_before_new_schema_rebuild(self):
        schema = (MIGRATIONS / "schema_010.sql").read_text(encoding="utf-8")
        schema = schema.replace("length(CAST(display_name AS BLOB)) <= 512", "1")
        with closing(sqlite3.connect(self.database)) as connection:
            connection.executescript(schema)
        self.assert_rejected_without_changes("Schema v10 约束未生效")

    def test_v7_chain_reaches_v12_without_double_version_equality_requirement(self):
        with closing(sqlite3.connect(self.database)) as connection, connection:
            connection.executescript((ROOT / "test/fixtures/model/LegacyPluginSchemaV7.sql").read_text())
            connection.execute("INSERT INTO plugin VALUES('model.ram_ioa','旧展示名','model',1)")
            connection.execute("INSERT INTO plugin_release VALUES('model.ram_ioa','1.5',NULL,'原始模型','V1.5',1)")
            connection.execute("INSERT INTO plugin_release VALUES('model.ram_ioa','2.0',NULL,'原始模型','9.0',0)")
        result = self.run_migration()
        self.assertEqual(result.returncode, 0, result.stderr)
        with closing(sqlite3.connect(self.database)) as connection:
            validate_registry(connection)
            self.assertEqual(connection.execute("SELECT * FROM plugin").fetchone(),
                             ("model.propogation.2", "旧展示名", "model", "propogation", "2", "原始模型"))
            self.assertEqual(connection.execute("SELECT name FROM sqlite_master WHERE type='table'").fetchall(),
                             [("plugin",)])

    def test_missing_final_sql_leaves_original_legacy_database(self):
        self.create_v10()
        migrations = self.directory / "migrations"
        shutil.copytree(MIGRATIONS, migrations)
        (migrations / "010_to_012.sql").unlink()
        original = self.snapshot()
        result = self.run_migration(migrations=migrations)
        self.assertNotEqual(result.returncode, 0)
        self.assertEqual(self.snapshot(), original)
        self.assertEqual(list(self.directory.glob("*.bak")), [])

    def test_final_sql_guard_rejects_ambiguous_names_before_rebuild(self):
        self.create_v10(releases=[("1.0", "包一", "1.0"), ("2.0", "包二", "2.0")])
        original = self.snapshot()
        with closing(sqlite3.connect(self.database)) as connection:
            with self.assertRaises(sqlite3.IntegrityError):
                connection.executescript((MIGRATIONS / "010_to_012.sql").read_text(encoding="utf-8"))
            self.assertEqual(connection.execute("PRAGMA user_version").fetchone()[0], 10)
            self.assertEqual(connection.execute("SELECT count(*) FROM plugin_release").fetchone()[0], 3)
            connection.rollback()
        self.assertEqual(self.snapshot(), original)


if __name__ == "__main__":
    unittest.main()
