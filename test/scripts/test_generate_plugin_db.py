#!/usr/bin/env python3
"""plugin.db Schema / 基线数据 / 生成器测试（对应整改方案 §11.1 DB-01~05、DATA-01~04）。

仅使用 Python 标准库。可通过 CTest（dcp_scripts_plugin_db_test）
或直接 python3 -m unittest 运行。
"""

import json
import os
import sqlite3
import subprocess
import sys
import tempfile
import unittest

# 仓库根目录：test/scripts/ 的上两级
ROOT_DIR = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
SCHEMA_SQL = os.path.join(ROOT_DIR, "resources", "db", "plugin_schema.sql")
DATA_SQL = os.path.join(ROOT_DIR, "resources", "db", "plugin_data.sql")
CATALOG_JSON = os.path.join(ROOT_DIR, "config", "PROPOGATION.json")
GENERATOR = os.path.join(ROOT_DIR, "scripts", "build", "generate_plugin_db.py")

EXPECTED_MODEL_COUNT = 13


def read_text(path):
    """读取文本文件内容。"""
    with open(path, "r", encoding="utf-8") as f:
        return f.read()


def normalize_version(version):
    """与基线转换规则一致：去首尾空白并去除前导 V/v。"""
    version = version.strip()
    if version[:1] in ("V", "v"):
        version = version[1:]
    return version.strip()


class PluginDbTestBase(unittest.TestCase):
    """提供临时目录与建库辅助方法。"""

    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self._tmp.cleanup)
        self.db_path = os.path.join(self._tmp.name, "plugin.db")

    def execute_schema(self, db_path=None):
        """在指定路径上仅执行 Schema SQL。"""
        conn = sqlite3.connect(db_path or self.db_path)
        try:
            conn.execute("PRAGMA foreign_keys = ON;")
            conn.executescript(read_text(SCHEMA_SQL))
            conn.commit()
        finally:
            conn.close()

    def execute_schema_and_data(self, db_path=None):
        """在指定路径上执行 Schema 与基线数据 SQL。"""
        conn = sqlite3.connect(db_path or self.db_path)
        try:
            conn.execute("PRAGMA foreign_keys = ON;")
            conn.executescript(read_text(SCHEMA_SQL))
            conn.executescript(read_text(DATA_SQL))
            conn.commit()
        finally:
            conn.close()

    def connect(self, db_path=None):
        """打开数据库连接并开启连接级外键约束。"""
        conn = sqlite3.connect(db_path or self.db_path)
        conn.execute("PRAGMA foreign_keys = ON;")
        return conn


class TestPluginSchema(PluginDbTestBase):
    """Schema 结构约束测试（DB-01~05）。"""

    def test_db01_create_plugin_db(self):
        """DB-01：执行 Schema 后只存在 plugin_info/model_info 两张表，user_version=2。"""
        self.execute_schema()
        conn = self.connect()
        try:
            tables = {row[0] for row in conn.execute(
                "SELECT name FROM sqlite_master WHERE type='table' AND name NOT LIKE 'sqlite_%';")}
            self.assertEqual(tables, {"plugin_info", "model_info"})
            indexes = {row[0] for row in conn.execute(
                "SELECT name FROM sqlite_master WHERE type='index' AND name NOT LIKE 'sqlite_%';")}
            self.assertEqual(indexes, {"idx_plugin_info_type", "idx_plugin_info_enabled"})
            user_version = conn.execute("PRAGMA user_version;").fetchone()[0]
            self.assertEqual(user_version, 2)
        finally:
            conn.close()

    def test_db02_reject_orphan_model(self):
        """DB-02：无对应 plugin_info 时插入 model_info 失败（连接级 foreign_keys=ON）。"""
        self.execute_schema()
        conn = self.connect()
        try:
            with self.assertRaises(sqlite3.IntegrityError):
                conn.execute("INSERT INTO model_info (plugin_id, function_type) VALUES (999, 'PROPOGATION');")
        finally:
            conn.close()

    def test_db03_reject_invalid_plugin_id(self):
        """DB-03：plugin_id=0 或负数插入 plugin_info 失败。"""
        self.execute_schema()
        for invalid_plugin_id in (0, -1):
            conn = self.connect()
            try:
                with self.assertRaises(
                    sqlite3.IntegrityError, msg=f"plugin_id={invalid_plugin_id} 应被拒绝"
                ):
                    conn.execute(
                        "INSERT INTO plugin_info (plugin_id, type, name, version) VALUES (?, 'model', 'm', '1.0');",
                        (invalid_plugin_id,),
                    )
            finally:
                conn.close()

    def test_db04_reject_duplicate_plugin(self):
        """DB-04：重复 type/name/version 插入失败。"""
        self.execute_schema()
        conn = self.connect()
        try:
            conn.execute("INSERT INTO plugin_info (type, name, version) VALUES ('model', 'dup_model', '1.0');")
            with self.assertRaises(sqlite3.IntegrityError):
                conn.execute("INSERT INTO plugin_info (type, name, version) VALUES ('model', 'dup_model', '1.0');")
        finally:
            conn.close()

    def test_db05_cascade_delete_model(self):
        """DB-05：删除 plugin_info 时级联删除 model_info。"""
        self.execute_schema()
        conn = self.connect()
        try:
            conn.execute(
                "INSERT INTO plugin_info (plugin_id, type, name, version) VALUES (1, 'model', 'm', '1.0');"
            )
            conn.execute("INSERT INTO model_info (plugin_id, function_type) VALUES (1, 'PROPOGATION');")
            conn.execute("DELETE FROM plugin_info WHERE plugin_id = 1;")
            remaining = conn.execute("SELECT COUNT(*) FROM model_info;").fetchone()[0]
            self.assertEqual(remaining, 0)
        finally:
            conn.close()


class TestPluginBaselineData(PluginDbTestBase):
    """基线数据测试（DATA-01~04）。"""

    def test_data01_load_plugin_data(self):
        """DATA-01：Schema 与基线 SQL 可完整执行。"""
        self.execute_schema_and_data()
        self.assertTrue(os.path.isfile(self.db_path))

    def test_data02_check_model_count(self):
        """DATA-02：type='model' 数量严格等于 13。"""
        self.execute_schema_and_data()
        conn = self.connect()
        try:
            count = conn.execute("SELECT COUNT(*) FROM plugin_info WHERE type='model';").fetchone()[0]
            self.assertEqual(count, EXPECTED_MODEL_COUNT)
        finally:
            conn.close()

    def test_data03_keep_baseline_plugin_ids(self):
        """DATA-03：代表性 plugin_id 1、5、13 的 name/version 与当前基线一致。"""
        with open(CATALOG_JSON, "r", encoding="utf-8") as f:
            propagation_config = json.load(f)
        expected = {int(model["plugin_id"]): model for model in propagation_config["models"]}

        self.execute_schema_and_data()
        conn = self.connect()
        try:
            for plugin_id in (1, 5, 13):
                row = conn.execute(
                    "SELECT name, version FROM plugin_info WHERE plugin_id = ?;", (plugin_id,)
                ).fetchone()
                self.assertIsNotNone(row, f"plugin_id={plugin_id} 应存在于 plugin_info")
                self.assertEqual(row[0], expected[plugin_id]["name"].strip())
                self.assertEqual(row[1], normalize_version(expected[plugin_id]["model_version"]))
            # plugin_id=14 为测试占桩，不得导入
            row = conn.execute("SELECT COUNT(*) FROM plugin_info WHERE plugin_id = 14;").fetchone()
            self.assertEqual(row[0], 0)
        finally:
            conn.close()

    def test_data04_check_database_integrity(self):
        """DATA-04：integrity_check=ok 且 foreign_key_check 零行。"""
        self.execute_schema_and_data()
        conn = self.connect()
        try:
            integrity = conn.execute("PRAGMA integrity_check;").fetchone()[0]
            self.assertEqual(integrity, "ok")
            fk_rows = conn.execute("PRAGMA foreign_key_check;").fetchall()
            self.assertEqual(fk_rows, [])
        finally:
            conn.close()


class TestGeneratePluginDbFailures(PluginDbTestBase):
    """生成器失败用例：错误 Schema / 数据必须以非零退出码阻止打包。"""

    def run_generator(self, schema_text, data_text):
        """以给定 SQL 文本运行生成器，返回 CompletedProcess。"""
        schema_path = os.path.join(self._tmp.name, "schema.sql")
        data_path = os.path.join(self._tmp.name, "data.sql")
        output_path = os.path.join(self._tmp.name, "out", "plugin.db")
        with open(schema_path, "w", encoding="utf-8") as f:
            f.write(schema_text)
        with open(data_path, "w", encoding="utf-8") as f:
            f.write(data_text)
        return subprocess.run(
            [sys.executable, GENERATOR, "--schema", schema_path, "--data", data_path, "--output", output_path],
            capture_output=True, text=True)

    def test_broken_schema_fails(self):
        """建表 SQL 语法错误时生成器非零退出。"""
        result = self.run_generator("CREATE TABLE broken (id INTEGE PRIMARY KEY;", "")
        self.assertNotEqual(result.returncode, 0)

    def test_missing_model_info_fails(self):
        """数据缺少 model_info（Model 无扩展信息）时生成器非零退出。"""
        data_sql = (
            "BEGIN IMMEDIATE;\n"
            "INSERT INTO plugin_info (plugin_id, type, name, version, enabled) "
            "VALUES (1, 'model', 'm', '1.0', 1);\n"
            "COMMIT;\n"
        )
        result = self.run_generator(read_text(SCHEMA_SQL), data_sql)
        self.assertNotEqual(result.returncode, 0)

    def test_orphan_model_info_fails(self):
        """数据存在孤立 model_info 时生成器非零退出。"""
        data_sql = (
            "PRAGMA foreign_keys = OFF;\n"
            "BEGIN IMMEDIATE;\n"
            "INSERT INTO plugin_info (plugin_id, type, name, version, enabled) "
            "VALUES (1, 'model', 'm', '1.0', 1);\n"
            "INSERT INTO model_info (plugin_id, function_type) VALUES (999, 'PROPOGATION');\n"
            "COMMIT;\n"
        )
        result = self.run_generator(read_text(SCHEMA_SQL), data_sql)
        self.assertNotEqual(result.returncode, 0)

    def test_model_count_mismatch_fails(self):
        """Model 数量与 --expect-model-count 不一致时生成器非零退出。"""
        data_sql = (
            "BEGIN IMMEDIATE;\n"
            "INSERT INTO plugin_info (plugin_id, type, name, version, enabled) "
            "VALUES (1, 'model', 'm', '1.0', 1);\n"
            "INSERT INTO model_info (plugin_id, function_type) VALUES (1, 'PROPOGATION');\n"
            "COMMIT;\n"
        )
        # 期望 1 条但提供 2 条完整记录
        data_sql_two = data_sql.replace(
            "COMMIT;",
            "INSERT INTO plugin_info (plugin_id, type, name, version, enabled) "
            "VALUES (2, 'model', 'm2', '1.0', 1);\n"
            "INSERT INTO model_info (plugin_id, function_type) VALUES (2, 'PROPOGATION');\n"
            "COMMIT;")
        result = self.run_generator(read_text(SCHEMA_SQL), data_sql_two)
        self.assertNotEqual(result.returncode, 0)

    def test_non_contiguous_plugin_ids_fail(self):
        """Model 数量正确但 plugin_id 不是连续的 1..N 时生成器非零退出。"""
        statements = ["BEGIN IMMEDIATE;"]
        for plugin_id in range(2, 15):
            statements.append(
                "INSERT INTO plugin_info (plugin_id, type, name, version, enabled) "
                f"VALUES ({plugin_id}, 'model', 'm{plugin_id}', '1.0', 1);")
            statements.append(
                "INSERT INTO model_info (plugin_id, function_type) "
                f"VALUES ({plugin_id}, 'PROPOGATION');")
        statements.append("COMMIT;")
        data_sql = "\n".join(statements)
        result = self.run_generator(read_text(SCHEMA_SQL), data_sql)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("plugin_id 集合", result.stderr)

    def test_baseline_generation_succeeds(self):
        """使用仓库基线 SQL 时生成器成功，且产物通过完整性校验。"""
        output_path = os.path.join(self._tmp.name, "baseline", "plugin.db")
        result = subprocess.run(
            [sys.executable, GENERATOR, "--schema", SCHEMA_SQL, "--data", DATA_SQL, "--output", output_path],
            capture_output=True, text=True)
        self.assertEqual(result.returncode, 0, msg=result.stderr)
        conn = sqlite3.connect(output_path)
        try:
            self.assertEqual(conn.execute("PRAGMA integrity_check;").fetchone()[0], "ok")
            self.assertEqual(conn.execute("PRAGMA user_version;").fetchone()[0], 2)
        finally:
            conn.close()


if __name__ == "__main__":
    unittest.main()
