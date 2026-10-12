"""Schema v7 静态登记的统一值校验与事务规则，仅使用 Python 标准库。"""

import re
import sqlite3
import uuid

CURRENT_SCHEMA_VERSION = 7


from plugin_registry import RegistryError


def valid_id(value):
    return isinstance(value, str) and re.fullmatch(r"[a-z][a-z0-9._-]{0,127}", value) is not None


def valid_text(value, maximum=512):
    return (isinstance(value, str) and 0 < len(value.encode("utf-8")) <= maximum and value == value.strip()
            and all(ord(character) >= 32 and ord(character) != 127 for character in value))


def valid_version(value):
    return (isinstance(value, str) and 0 < len(value) <= 128
            and all(32 < ord(character) < 127 and character not in "/\\" for character in value))


def valid_digest(value):
    return isinstance(value, str) and re.fullmatch(r"[0-9a-f]{64}", value) is not None


def validate_plugin(row):
    plugin_id, display_name, adapter, enabled = row
    if not valid_id(plugin_id) or not valid_text(display_name) or enabled not in (0, 1):
        raise RegistryError("插件标识、展示名或启用状态非法")
    if adapter != "" and not valid_id(adapter):
        raise RegistryError("加载适配器非法")


def validate_release(row):
    plugin_id, version, digest, external_name, external_version, enabled = row
    if not valid_id(plugin_id) or not valid_version(version) or enabled not in (0, 1):
        raise RegistryError("插件版本登记非法")
    if digest is not None and not valid_digest(digest):
        raise RegistryError("包摘要必须为 SHA-256 的 64 个小写十六进制字符")
    if (external_name is None) != (external_version is None):
        raise RegistryError("外部模型名称和版本必须同时给出")
    if external_name is not None and (not valid_text(external_name) or not valid_version(external_version)):
        raise RegistryError("外部模型映射非法")


def expect_constraint_failure(connection, sql, parameters):
    connection.execute("SAVEPOINT registry_constraint_probe")
    try:
        try:
            connection.execute(sql, parameters)
        except sqlite3.IntegrityError:
            return
        raise RegistryError("Schema v7 数据约束未生效")
    finally:
        connection.execute("ROLLBACK TO registry_constraint_probe")
        connection.execute("RELEASE registry_constraint_probe")


def validate_constraints(connection):
    probe_id = "dcp.constraint_probe_" + uuid.uuid4().hex
    insert_plugin = "INSERT INTO plugin VALUES(?,?,?,?)"
    for row in [("../invalid", "模型", "", 1), ("Upper", "模型", "", 1),
                (probe_id, "", "", 1), (probe_id, "模型", "Invalid", 1),
                (probe_id, "模型", "", 2)]:
        expect_constraint_failure(connection, insert_plugin, row)
    connection.execute("SAVEPOINT registry_release_probe")
    try:
        connection.execute(insert_plugin, (probe_id, "验证用插件", "", 1))
        insert_release = "INSERT INTO plugin_release VALUES(?,?,?,?,?,?)"
        for row in [(probe_id, "", None, None, None, 1), (probe_id, "1.0", "A" * 64, None, None, 1),
                    (probe_id, "1.0", "a" * 63, None, None, 1), (probe_id, "1.0", None, "模型", None, 1),
                    (probe_id, "1.0", None, None, None, 2), (probe_id + "_absent", "1.0", None, None, None, 1)]:
            expect_constraint_failure(connection, insert_release, row)
        connection.execute(insert_release, (probe_id, "1.0", "a" * 64, None, None, 1))
        expect_constraint_failure(connection, insert_release, (probe_id, "1.0", "a" * 64, None, None, 1))
        expect_constraint_failure(connection, "UPDATE plugin_release SET package_digest=? WHERE plugin_id=?", ("b" * 64, probe_id))
        connection.execute("DELETE FROM plugin WHERE plugin_id=?", (probe_id,))
        if connection.execute("SELECT count(*) FROM plugin_release WHERE plugin_id=?", (probe_id,)).fetchone()[0] != 0:
            raise RegistryError("版本登记的外键级联约束未生效")
    finally:
        connection.execute("ROLLBACK TO registry_release_probe")
        connection.execute("RELEASE registry_release_probe")


def validate_registry(connection):
    connection.execute("PRAGMA foreign_keys=ON")
    version = connection.execute("PRAGMA user_version").fetchone()[0]
    if version != CURRENT_SCHEMA_VERSION:
        raise RegistryError(f"user_version={version}，期望 {CURRENT_SCHEMA_VERSION}")
    tables = {row[0] for row in connection.execute("SELECT name FROM sqlite_master WHERE type='table' AND name NOT LIKE 'sqlite_%'")}
    if tables != {"plugin", "plugin_release"}:
        raise RegistryError(f"表集合为 {sorted(tables)}，期望 plugin/plugin_release")
    expected = {
        "plugin": (("plugin_id", "TEXT", 1, 1), ("display_name", "TEXT", 1, 0),
                   ("adapter", "TEXT", 1, 0), ("enabled", "INTEGER", 1, 0)),
        "plugin_release": (("plugin_id", "TEXT", 1, 1), ("version", "TEXT", 1, 2), ("package_digest", "TEXT", 0, 0),
                           ("external_name", "TEXT", 0, 0), ("external_version", "TEXT", 0, 0), ("enabled", "INTEGER", 1, 0)),
    }
    for table, columns in expected.items():
        actual = tuple((row[1], row[2].upper(), row[3], row[5]) for row in connection.execute(f"PRAGMA table_info({table})"))
        if actual != columns:
            raise RegistryError(f"Schema v7 {table} 列合同不匹配")
    if connection.execute("PRAGMA integrity_check").fetchone()[0] != "ok":
        raise RegistryError("静态登记完整性检查失败")
    if connection.execute("PRAGMA foreign_key_check").fetchall():
        raise RegistryError("静态登记存在外键违规记录")
    for row in connection.execute("SELECT * FROM plugin"):
        validate_plugin(row)
    for row in connection.execute("SELECT * FROM plugin_release"):
        validate_release(row)
    for adapter, name, version in connection.execute("SELECT p.adapter,r.external_name,r.external_version FROM plugin p JOIN plugin_release r USING(plugin_id)"):
        if adapter == "" and (name is not None or version is not None):
            raise RegistryError("直接加载实现不能冒用外部包映射")
        if adapter == "model" and (name is None or version is None):
            raise RegistryError("Model 版本必须登记外部包名称和版本")
    validate_constraints(connection)
