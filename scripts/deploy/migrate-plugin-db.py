#!/usr/bin/env python3
"""安全迁移 DCP plugin.db 到 Schema v12。

使用 v2 -> v3 -> v4 -> v5 -> v6 -> v7 -> v9 -> v10 -> v12 的明确迁移链；v8 先到 v9。
v11 直接移除静态发布表；v5 身份通过审核映射转录，v10 外部名称上移为稳定身份字段。
未知登记要求显式映射，禁止生成包摘要；迁移前应停止修改静态库的进程。
"""

import argparse
from dataclasses import dataclass
import json
import re
import os
from pathlib import Path
import shutil
import sqlite3
import stat
import sys
import tempfile

from plugin_registry import (
    CURRENT_SCHEMA_VERSION, RegistryError, fsync_directory, fsync_file, validate_registry,
)
import uuid


MIGRATION_FILES = {
    2: "002_to_003.sql",
    3: "003_to_004.sql",
    4: "004_to_005.sql",
    5: "005_to_006.sql",
    6: "006_to_007.sql",
}


def valid_digest(value):
    """仅校验历史 v6/v7 数据格式，不参与现行发布登记。"""
    return isinstance(value, str) and re.fullmatch(r"[0-9a-f]{64}", value) is not None

class MigrationError(RuntimeError):
    """迁移合同错误。"""


def parse_args():
    parser = argparse.ArgumentParser(description="迁移已有 plugin.db 到 Schema v12")
    parser.add_argument("--database", required=True, help="待迁移 plugin.db 路径")
    parser.add_argument(
        "--migrations",
        required=True,
        help="包含 v2 到 v12 的迁移 SQL、固定历史 Schema 及审核映射的目录",
    )
    parser.add_argument(
        "--check-only",
        action="store_true",
        help="在一致性副本上演练完整迁移，不修改原数据库",
    )
    parser.add_argument(
        "--require-current",
        action="store_true",
        help="要求数据库已经是严格合法的 Schema v12，不执行迁移",
    )
    parser.add_argument("--identity-map", help="站点旧身份到新 plugin_id 的显式 JSON 映射")
    return parser.parse_args()


def table_names(connection):
    return {
        row[0]
        for row in connection.execute(
            "SELECT name FROM sqlite_master "
            "WHERE type='table' AND name NOT LIKE 'sqlite_%'"
        )
    }


def schema_version(connection):
    return connection.execute("PRAGMA user_version").fetchone()[0]


def validate_integrity(connection):
    integrity = connection.execute("PRAGMA integrity_check").fetchone()[0]
    if integrity != "ok":
        raise MigrationError(f"integrity_check 返回: {integrity}")
    connection.execute("PRAGMA foreign_keys = ON")
    violations = connection.execute("PRAGMA foreign_key_check").fetchall()
    if violations:
        raise MigrationError(f"foreign_key_check 存在 {len(violations)} 行违规记录")


def validate_legacy_schema(connection, version):
    tables = table_names(connection)
    if tables != {"plugin_info", "model_info"}:
        raise MigrationError(
            f"Schema v{version} 表集合为 {sorted(tables)}，期望 plugin_info/model_info"
        )

    plugin_columns = {
        row[1] for row in connection.execute("PRAGMA table_info(plugin_info)")
    }
    required = {"plugin_id", "type", "name", "version", "enabled"}
    missing = required - plugin_columns
    if missing:
        raise MigrationError(
            f"Schema v{version} plugin_info 缺少列: {sorted(missing)}"
        )

    invalid_types = connection.execute(
        "SELECT DISTINCT type FROM plugin_info WHERE type NOT IN ('model', 'host')"
    ).fetchall()
    if invalid_types:
        raise MigrationError(
            f"Schema v{version} 存在不支持的插件类型: {[row[0] for row in invalid_types]}"
        )

    invalid_rows = connection.execute(
        "SELECT COUNT(*) FROM plugin_info "
        "WHERE plugin_id <= 0 OR enabled NOT IN (0, 1) "
        "OR length(trim(name)) = 0 OR length(trim(version)) = 0"
    ).fetchone()[0]
    if invalid_rows:
        raise MigrationError(
            f"Schema v{version} 存在 {invalid_rows} 条非法静态身份"
        )

    if version == 2:
        conflict = connection.execute(
            "SELECT type, name, version FROM plugin_info WHERE plugin_id=1001"
        ).fetchone()
        if conflict is not None:
            raise MigrationError(
                f"v2 的 plugin_id=1001 已被占用，无法加入 Demo Host: {conflict}"
            )
        identity_conflict = connection.execute(
            "SELECT plugin_id FROM plugin_info "
            "WHERE type='host' AND name='demo_model' AND version='1.0'"
        ).fetchone()
        if identity_conflict is not None:
            raise MigrationError(
                "v2 已存在 demo_model Host，但 plugin_id 不是 1001: "
                f"{identity_conflict[0]}"
            )

    validate_integrity(connection)


def expect_constraint_failure(connection, description, sql, parameters=()):
    connection.execute("SAVEPOINT validate_constraint")
    try:
        try:
            connection.execute(sql, parameters)
        except sqlite3.IntegrityError:
            return
        raise MigrationError(f"{description} 约束未生效: {sql}")
    finally:
        connection.execute("ROLLBACK TO validate_constraint")
        connection.execute("RELEASE validate_constraint")


def validate_v4_constraints(connection):
    next_id = connection.execute(
        "SELECT COALESCE(MAX(plugin_id), 0) + 1000000 FROM plugin"
    ).fetchone()[0]
    insert = (
        "INSERT INTO plugin(plugin_id,plugin_type,name,package_version,enabled) "
        "VALUES(?,?,?,?,?)"
    )
    for row in (
        (0, "model", "constraint-zero-id", "1.0", 1),
        (next_id, "other", "constraint-type", "1.0", 1),
        (next_id + 1, "model", " padded-name ", "1.0", 1),
        (next_id + 2, "model", "constraint-version", " 1.0 ", 1),
        (next_id + 3, "model", "constraint-enabled", "1.0", 2),
    ):
        expect_constraint_failure(connection, "Schema v4", insert, row)

    connection.execute("SAVEPOINT validate_v4_unique")
    try:
        connection.execute(
            insert,
            (next_id + 10, "model", "constraint-unique", "1.0", 1),
        )
        expect_constraint_failure(
            connection,
            "Schema v4",
            insert,
            (next_id + 11, "model", "constraint-unique", "1.0", 0),
        )
    finally:
        connection.execute("ROLLBACK TO validate_v4_unique")
        connection.execute("RELEASE validate_v4_unique")


def validate_v4_schema(connection):
    if schema_version(connection) != 4:
        raise MigrationError(f"user_version={schema_version(connection)}，期望 4")
    if table_names(connection) != {"plugin"}:
        raise MigrationError("Schema v4 表集合必须仅包含 plugin")
    expected_columns = (
        ("plugin_id", "INTEGER", 0, None, 1),
        ("plugin_type", "TEXT", 1, None, 0),
        ("name", "TEXT", 1, None, 0),
        ("package_version", "TEXT", 1, None, 0),
        ("enabled", "INTEGER", 1, None, 0),
    )
    actual_columns = tuple(
        (row[1], row[2].upper(), row[3], row[4], row[5])
        for row in connection.execute("PRAGMA table_info(plugin)")
    )
    if actual_columns != expected_columns:
        raise MigrationError(
            f"Schema v4 plugin 列合同为 {actual_columns}，期望 {expected_columns}"
        )
    invalid_rows = connection.execute(
        "SELECT COUNT(*) FROM plugin WHERE plugin_id <= 0 "
        "OR plugin_type NOT IN ('model', 'host') OR enabled NOT IN (0, 1) "
        "OR length(name)=0 OR name<>trim(name) "
        "OR length(package_version)=0 OR package_version<>trim(package_version)"
    ).fetchone()[0]
    if invalid_rows:
        raise MigrationError(f"Schema v4 存在 {invalid_rows} 条非法静态身份")
    validate_v4_constraints(connection)
    validate_integrity(connection)


def validate_v5_constraints(connection):
    next_id = connection.execute(
        "SELECT COALESCE(MAX(id), 0) + 1000000 FROM plugin"
    ).fetchone()[0]
    insert = (
        "INSERT INTO plugin(type,subtype,id,name,package_version,enabled) "
        "VALUES(?,?,?,?,?,?)"
    )
    for row in (
        ("model", "", 0, "constraint-zero-id", "1.0", 1),
        ("other", "", next_id, "constraint-type", "1.0", 1),
        ("model", "Upper", next_id + 1, "constraint-subtype", "1.0", 1),
        ("model", "_leading", next_id + 2, "constraint-leading", "1.0", 1),
        ("model", "a/b", next_id + 3, "constraint-slash", "1.0", 1),
        ("model", "a" * 65, next_id + 4, "constraint-length", "1.0", 1),
        ("model", "", next_id + 5, " padded-name ", "1.0", 1),
        ("model", "", next_id + 6, "constraint-version", " 1.0 ", 1),
        ("model", "", next_id + 7, "constraint-enabled", "1.0", 2),
    ):
        expect_constraint_failure(connection, "Schema v5", insert, row)

    connection.execute("SAVEPOINT validate_composite")
    try:
        connection.execute(
            insert,
            ("model", "acoustic", next_id + 10, "constraint-acoustic", "1.0", 1),
        )
        connection.execute(
            insert,
            ("model", "route", next_id + 10, "constraint-route", "1.0", 1),
        )
        expect_constraint_failure(
            connection,
            "Schema v5",
            insert,
            ("model", "acoustic", next_id + 10, "constraint-duplicate", "1.0", 1),
        )
    finally:
        connection.execute("ROLLBACK TO validate_composite")
        connection.execute("RELEASE validate_composite")

    connection.execute("SAVEPOINT validate_v5_unique")
    try:
        connection.execute(
            insert,
            ("model", "", next_id + 20, "constraint-unique", "1.0", 1),
        )
        expect_constraint_failure(
            connection,
            "Schema v5",
            insert,
            ("model", "route", next_id + 21, "constraint-unique", "1.0", 0),
        )
    finally:
        connection.execute("ROLLBACK TO validate_v5_unique")
        connection.execute("RELEASE validate_v5_unique")


def validate_v5_schema(connection):
    version = schema_version(connection)
    if version != 5:
        raise MigrationError(f"user_version={version}，期望 5")
    if table_names(connection) != {"plugin"}:
        raise MigrationError("Schema v5 表集合必须仅包含 plugin")
    expected_columns = (
        ("type", "TEXT", 1, None, 1),
        ("subtype", "TEXT", 1, "''", 2),
        ("id", "INTEGER", 1, None, 3),
        ("name", "TEXT", 1, None, 0),
        ("package_version", "TEXT", 1, None, 0),
        ("enabled", "INTEGER", 1, None, 0),
    )
    actual_columns = tuple(
        (row[1], row[2].upper(), row[3], row[4], row[5])
        for row in connection.execute("PRAGMA table_info(plugin)")
    )
    if actual_columns != expected_columns:
        raise MigrationError(
            f"Schema v5 plugin 列合同为 {actual_columns}，期望 {expected_columns}"
        )
    invalid_rows = connection.execute(
        "SELECT COUNT(*) FROM plugin "
        "WHERE id <= 0 OR type NOT IN ('model', 'host') "
        "OR (subtype <> '' AND (length(subtype) NOT BETWEEN 1 AND 64 "
        "OR substr(subtype, 1, 1) NOT GLOB '[a-z0-9]' "
        "OR subtype GLOB '*[^a-z0-9_-]*')) "
        "OR enabled NOT IN (0, 1) OR length(name)=0 OR name<>trim(name) "
        "OR length(package_version)=0 OR package_version<>trim(package_version)"
    ).fetchone()[0]
    if invalid_rows:
        raise MigrationError(f"Schema v5 存在 {invalid_rows} 条非法静态身份")
    validate_v5_constraints(connection)
    validate_integrity(connection)


def identity_set(connection, version):
    if version in (2, 3):
        return {(row[0], "", row[1], row[2], row[3], row[4]) for row in connection.execute(
            "SELECT type,plugin_id,name,version,enabled FROM plugin_info")}
    if version == 4:
        return {(row[0], "", row[1], row[2], row[3], row[4]) for row in connection.execute(
            "SELECT plugin_type,plugin_id,name,package_version,enabled FROM plugin")}
    return set(connection.execute("SELECT type,subtype,id,name,package_version,enabled FROM plugin"))


def read_migration(directory, source_version):
    path = Path(directory) / MIGRATION_FILES[source_version]
    return path.read_text(encoding="utf-8")


def read_mapping(path):
    path = Path(path)
    if path.stat().st_size > 1024 * 1024:
        raise MigrationError("身份映射文件超过 1 MiB")
    rows = json.loads(path.read_text(encoding="utf-8"))
    if not isinstance(rows, list):
        raise MigrationError("身份映射必须为 JSON 数组")
    result = {}
    for row in rows:
        if isinstance(row, dict) and "old_plugin_id" in row:
            continue
        if not isinstance(row, dict):
            raise MigrationError("身份映射行必须为对象")
        key = (row["type"], row["subtype"], row["id"], row["name"])
        if key in result:
            raise MigrationError("存在重复的旧身份映射")
        validate_v6_plugin((row["plugin_id"], row.get("display_name", row["name"]), row["source"], row["adapter"], 1))
        result[key] = row
    return result


def transcript_v5(connection, mappings):
    rows = list(connection.execute("SELECT type,subtype,id,name,package_version,enabled FROM plugin_v5"))
    for kind, subtype, old_id, name, version, enabled in rows:
        mapping = mappings.get((kind, subtype, old_id, name))
        if mapping is None:
            raise MigrationError(f"旧身份缺少显式映射: type={kind} subtype={subtype} id={old_id} name={name}")
        plugin_id = mapping["plugin_id"]
        plugin = (plugin_id, mapping.get("display_name", name), mapping["source"], mapping["adapter"], enabled)
        existing = connection.execute("SELECT * FROM plugin WHERE plugin_id=?", (plugin_id,)).fetchone()
        if existing is None:
            connection.execute("INSERT INTO plugin VALUES(?,?,?,?,?)", plugin)
        elif existing[:4] != plugin[:4]:
            raise MigrationError(f"映射到同一 plugin_id 的静态身份冲突: {plugin_id}")
        else:
            connection.execute("UPDATE plugin SET enabled=? WHERE plugin_id=?", (max(existing[4], enabled), plugin_id))
        connection.execute("INSERT INTO plugin_release VALUES(?,?,?,?,?,?)", (plugin_id, version, None, name, version, enabled))
    # 转录后逐行复核名称、版本、启用状态；核对成功才丢弃旧表。
    for kind, subtype, old_id, name, version, enabled in rows:
        mapping = mappings[(kind, subtype, old_id, name)]
        actual = connection.execute("SELECT external_name,external_version,enabled,package_digest FROM plugin_release "
                                    "WHERE plugin_id=? AND version=?", (mapping["plugin_id"], version)).fetchone()
        if actual != (name, version, enabled, None):
            raise MigrationError("迁移后旧包名称、版本或启用状态未完整保留")
    connection.execute("DROP TABLE plugin_v5")


def create_consistent_copy(source_path, destination_path, writable=False):
    source_uri = Path(source_path).resolve().as_uri() + "?mode=ro"
    with sqlite3.connect(source_uri, uri=True) as source:
        with sqlite3.connect(destination_path) as destination:
            source.backup(destination)
    shutil.copystat(source_path, destination_path)
    if writable:
        # 约束探针和迁移只写演练副本；原库可为只读，正式替换前再恢复原权限。
        destination = Path(destination_path)
        destination.chmod(stat.S_IMODE(destination.stat().st_mode) | stat.S_IWUSR)


# 历史来源字段只在迁移入口校验，不进入现行静态身份合同。
def validate_v6_plugin(row):
    plugin_id, display_name, source, adapter, enabled = row
    if not _v9_valid_id(plugin_id) or not _v9_valid_text(display_name) or enabled not in (0, 1):
        raise RegistryError("插件标识、展示名或启用状态非法")
    if source not in ("builtin", "external") or (source == "builtin" and adapter != "") or (source == "external" and not _v9_valid_id(adapter)):
        raise RegistryError("插件来源或适配器非法")


def validate_v6_release(row):
    plugin_id, version, digest, external_name, external_version, enabled = row
    if not _v9_valid_id(plugin_id) or not _v9_valid_version(version) or enabled not in (0, 1):
        raise RegistryError("插件版本登记非法")
    if digest is not None and not valid_digest(digest):
        raise RegistryError("包摘要必须为 SHA-256 的 64 个小写十六进制字符")
    if (external_name is None) != (external_version is None):
        raise RegistryError("外部模型名称和版本必须同时给出")
    if external_name is not None and (not _v9_valid_text(external_name) or not _v9_valid_version(external_version)):
        raise RegistryError("外部模型映射非法")


def expect_v6_constraint_failure(connection, sql, parameters):
    connection.execute("SAVEPOINT registry_constraint_probe")
    try:
        try:
            connection.execute(sql, parameters)
        except sqlite3.IntegrityError:
            return
        raise RegistryError("Schema v6 数据约束未生效")
    finally:
        connection.execute("ROLLBACK TO registry_constraint_probe")
        connection.execute("RELEASE registry_constraint_probe")


def validate_v6_constraints(connection):
    probe_id = "dcp.constraint_probe_" + uuid.uuid4().hex
    insert_plugin = "INSERT INTO plugin VALUES(?,?,?,?,?)"
    for row in [("../invalid", "模型", "builtin", "", 1), ("Upper", "模型", "builtin", "", 1),
                (probe_id, "", "builtin", "", 1), (probe_id, "模型", "other", "", 1),
                (probe_id, "模型", "builtin", "model", 1), (probe_id, "模型", "external", "", 1),
                (probe_id, "模型", "builtin", "", 2)]:
        expect_v6_constraint_failure(connection, insert_plugin, row)
    connection.execute("SAVEPOINT registry_release_probe")
    try:
        connection.execute(insert_plugin, (probe_id, "验证用插件", "builtin", "", 1))
        insert_release = "INSERT INTO plugin_release VALUES(?,?,?,?,?,?)"
        for row in [(probe_id, "", None, None, None, 1), (probe_id, "1.0", "A" * 64, None, None, 1),
                    (probe_id, "1.0", "a" * 63, None, None, 1), (probe_id, "1.0", None, "模型", None, 1),
                    (probe_id, "1.0", None, None, None, 2), (probe_id + "_absent", "1.0", None, None, None, 1)]:
            expect_v6_constraint_failure(connection, insert_release, row)
        connection.execute(insert_release, (probe_id, "1.0", "a" * 64, None, None, 1))
        expect_v6_constraint_failure(connection, insert_release, (probe_id, "1.0", "a" * 64, None, None, 1))
        expect_v6_constraint_failure(connection, "UPDATE plugin_release SET package_digest=? WHERE plugin_id=?", ("b" * 64, probe_id))
        connection.execute("DELETE FROM plugin WHERE plugin_id=?", (probe_id,))
        if connection.execute("SELECT count(*) FROM plugin_release WHERE plugin_id=?", (probe_id,)).fetchone()[0] != 0:
            raise RegistryError("版本登记的外键级联约束未生效")
    finally:
        connection.execute("ROLLBACK TO registry_release_probe")
        connection.execute("RELEASE registry_release_probe")


def validate_v6_registry(connection):
    connection.execute("PRAGMA foreign_keys=ON")
    version = connection.execute("PRAGMA user_version").fetchone()[0]
    if version != 6:
        raise RegistryError(f"user_version={version}，期望 {6}")
    tables = {row[0] for row in connection.execute("SELECT name FROM sqlite_master WHERE type='table' AND name NOT LIKE 'sqlite_%'")}
    if tables != {"plugin", "plugin_release"}:
        raise RegistryError(f"表集合为 {sorted(tables)}，期望 plugin/plugin_release")
    expected = {
        "plugin": (("plugin_id", "TEXT", 1, 1), ("display_name", "TEXT", 1, 0), ("source", "TEXT", 1, 0),
                   ("adapter", "TEXT", 1, 0), ("enabled", "INTEGER", 1, 0)),
        "plugin_release": (("plugin_id", "TEXT", 1, 1), ("version", "TEXT", 1, 2), ("package_digest", "TEXT", 0, 0),
                           ("external_name", "TEXT", 0, 0), ("external_version", "TEXT", 0, 0), ("enabled", "INTEGER", 1, 0)),
    }
    for table, columns in expected.items():
        actual = tuple((row[1], row[2].upper(), row[3], row[5]) for row in connection.execute(f"PRAGMA table_info({table})"))
        if actual != columns:
            raise RegistryError(f"Schema v6 {table} 列合同不匹配")
    if connection.execute("PRAGMA integrity_check").fetchone()[0] != "ok":
        raise RegistryError("静态登记完整性检查失败")
    if connection.execute("PRAGMA foreign_key_check").fetchall():
        raise RegistryError("静态登记存在外键违规记录")
    for row in connection.execute("SELECT * FROM plugin"):
        validate_v6_plugin(row)
    for row in connection.execute("SELECT * FROM plugin_release"):
        validate_v6_release(row)
    for source, adapter, name, version in connection.execute("SELECT p.source,p.adapter,r.external_name,r.external_version FROM plugin p JOIN plugin_release r USING(plugin_id)"):
        if source == "builtin" and (name is not None or version is not None):
            raise RegistryError("内置实现不能冒用外部包映射")
        if adapter == "model" and (name is None or version is None):
            raise RegistryError("Model 版本必须登记外部包名称和版本")
    validate_v6_constraints(connection)



def _v7_valid_id(value):
    return isinstance(value, str) and re.fullmatch(r"[a-z][a-z0-9._-]{0,127}", value) is not None


def _v7_valid_text(value, maximum=512):
    return (isinstance(value, str) and 0 < len(value.encode("utf-8")) <= maximum and value == value.strip()
            and all(ord(character) >= 32 and ord(character) != 127 for character in value))


def _v7_valid_version(value):
    return (isinstance(value, str) and 0 < len(value) <= 128
            and all(32 < ord(character) < 127 and character not in "/\\" for character in value))


def _v7_valid_digest(value):
    return isinstance(value, str) and re.fullmatch(r"[0-9a-f]{64}", value) is not None


def _v7_validate_plugin(row):
    plugin_id, display_name, adapter, enabled = row
    if not _v7_valid_id(plugin_id) or not _v7_valid_text(display_name) or enabled not in (0, 1):
        raise RegistryError("插件标识、展示名或启用状态非法")
    if adapter != "" and not _v7_valid_id(adapter):
        raise RegistryError("加载适配器非法")


def _v7_validate_release(row):
    plugin_id, version, digest, external_name, external_version, enabled = row
    if not _v7_valid_id(plugin_id) or not _v7_valid_version(version) or enabled not in (0, 1):
        raise RegistryError("插件版本登记非法")
    if digest is not None and not _v7_valid_digest(digest):
        raise RegistryError("包摘要必须为 SHA-256 的 64 个小写十六进制字符")
    if (external_name is None) != (external_version is None):
        raise RegistryError("外部模型名称和版本必须同时给出")
    if external_name is not None and (not _v7_valid_text(external_name) or not _v7_valid_version(external_version)):
        raise RegistryError("外部模型映射非法")


def _v7_expect_constraint_failure(connection, sql, parameters):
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


def _v7_validate_constraints(connection):
    probe_id = "dcp.constraint_probe_" + uuid.uuid4().hex
    insert_plugin = "INSERT INTO plugin VALUES(?,?,?,?)"
    for row in [("../invalid", "模型", "", 1), ("Upper", "模型", "", 1),
                (probe_id, "", "", 1), (probe_id, "模型", "Invalid", 1),
                (probe_id, "模型", "", 2)]:
        _v7_expect_constraint_failure(connection, insert_plugin, row)
    connection.execute("SAVEPOINT registry_release_probe")
    try:
        connection.execute(insert_plugin, (probe_id, "验证用插件", "", 1))
        insert_release = "INSERT INTO plugin_release VALUES(?,?,?,?,?,?)"
        for row in [(probe_id, "", None, None, None, 1), (probe_id, "1.0", "A" * 64, None, None, 1),
                    (probe_id, "1.0", "a" * 63, None, None, 1), (probe_id, "1.0", None, "模型", None, 1),
                    (probe_id, "1.0", None, None, None, 2), (probe_id + "_absent", "1.0", None, None, None, 1)]:
            _v7_expect_constraint_failure(connection, insert_release, row)
        connection.execute(insert_release, (probe_id, "1.0", "a" * 64, None, None, 1))
        _v7_expect_constraint_failure(connection, insert_release, (probe_id, "1.0", "a" * 64, None, None, 1))
        _v7_expect_constraint_failure(connection, "UPDATE plugin_release SET package_digest=? WHERE plugin_id=?", ("b" * 64, probe_id))
        connection.execute("DELETE FROM plugin WHERE plugin_id=?", (probe_id,))
        if connection.execute("SELECT count(*) FROM plugin_release WHERE plugin_id=?", (probe_id,)).fetchone()[0] != 0:
            raise RegistryError("版本登记的外键级联约束未生效")
    finally:
        connection.execute("ROLLBACK TO registry_release_probe")
        connection.execute("RELEASE registry_release_probe")


def _v7_validate_registry(connection):
    connection.execute("PRAGMA foreign_keys=ON")
    version = connection.execute("PRAGMA user_version").fetchone()[0]
    if version != 7:
        raise RegistryError(f"user_version={version}，期望 {7}")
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
        _v7_validate_plugin(row)
    for row in connection.execute("SELECT * FROM plugin_release"):
        _v7_validate_release(row)
    for adapter, name, version in connection.execute("SELECT p.adapter,r.external_name,r.external_version FROM plugin p JOIN plugin_release r USING(plugin_id)"):
        if adapter == "" and (name is not None or version is not None):
            raise RegistryError("直接加载实现不能冒用外部包映射")
        if adapter == "model" and (name is None or version is None):
            raise RegistryError("Model 版本必须登记外部包名称和版本")
    _v7_validate_constraints(connection)


def validate_source(connection, version):
    if version in (2, 3):
        validate_legacy_schema(connection, version)
    elif version == 4:
        validate_v4_schema(connection)
    elif version == 5:
        validate_v5_schema(connection)
    elif version == 6:
        validate_v6_registry(connection)
    elif version == 7:
        _v7_validate_registry(connection)
    else:
        raise MigrationError(f"不支持从 Schema v{version} 迁移到 v12")



# Schema 9 是历史迁移的固定中间合同，不复用当前可选展示名规则。
def _v9_valid_id(value):
    return isinstance(value, str) and re.fullmatch(r"[a-z][a-z0-9._-]{0,127}", value) is not None

def _v9_valid_text(value, maximum=512):
    return (isinstance(value, str) and 0 < len(value.encode("utf-8")) <= maximum
            and value == value.strip() and all(ord(c) >= 32 and ord(c) != 127 for c in value))

def _v9_valid_version(value):
    return (isinstance(value, str) and 0 < len(value) <= 128
            and re.fullmatch(r"[Vv]?(?:0|[1-9][0-9]*)(?:\.(?:0|[1-9][0-9]*)){0,2}"
                             r"(?:-([0-9A-Za-z-]+(?:\.[0-9A-Za-z-]+)*))?"
                             r"(?:\+([0-9A-Za-z-]+(?:\.[0-9A-Za-z-]+)*))?", value) is not None
            and all(not part.isdigit() or len(part) == 1 or part[0] != "0"
                    for part in value.split("+", 1)[0].partition("-")[2].split(".")))

def _v9_normalize_version(value):
    if not _v9_valid_version(value):
        raise RegistryError("发布版本非法")
    return value[1:] if value.startswith(("V", "v")) else value

def _v9_model_identity(function_type, model_id):
    if not isinstance(function_type, str) or isinstance(model_id, bool):
        raise RegistryError("Model 组合字段类型非法")
    function_type = function_type.lower()
    text = str(model_id)
    if not _v9_valid_id(function_type) or re.fullmatch(r"[0-9]{1,128}", text) is None or not int(text):
        raise RegistryError("Model 类型或正十进制 ID 非法")
    model_id = str(int(text))
    plugin_id = f"model.{function_type}.{model_id}"
    if not _v9_valid_id(plugin_id):
        raise RegistryError("Model 组合身份超过长度限制")
    return plugin_id, function_type, model_id

def _v9_validate_plugin(row):
    plugin_id, display_name, adapter, function_type, model_id = row
    if not _v9_valid_id(plugin_id) or not _v9_valid_text(display_name) or (adapter and not _v9_valid_id(adapter)):
        raise RegistryError("插件标识、展示名或加载适配器非法")
    if adapter == "model":
        expected = _v9_model_identity(function_type, model_id)
        if (plugin_id, function_type, model_id) != expected:
            raise RegistryError("Model 身份与规范组合字段不一致")
    elif function_type is not None or model_id is not None:
        raise RegistryError("非 Model 身份不能携带 Model 组合字段")

def _v9_validate_release(row):
    plugin_id, version, name, external_version = row
    if not _v9_valid_id(plugin_id) or not _v9_valid_version(version):
        raise RegistryError("插件发布身份非法")
    if (name is None) != (external_version is None):
        raise RegistryError("外部名称及版本必须同时给出")
    if name is not None and (not _v9_valid_text(name) or not _v9_valid_version(external_version)):
        raise RegistryError("外部包元数据非法")

def _v9_expect_constraint_failure(connection, sql, parameters):
    connection.execute("SAVEPOINT registry_constraint_probe")
    try:
        try:
            connection.execute(sql, parameters)
        except sqlite3.IntegrityError:
            return
        raise RegistryError("Schema v9 数据约束未生效")
    finally:
        connection.execute("ROLLBACK TO registry_constraint_probe")
        connection.execute("RELEASE registry_constraint_probe")

def _v9_validate_constraints(connection):
    probe = "dcp.constraint_probe_" + uuid.uuid4().hex
    insert_plugin = "INSERT INTO plugin VALUES(?,?,?,?,?)"
    for row in [("Upper", "模型", "", None, None), (probe, "", "", None, None),
                (probe, "模型", "model", None, None), (probe, "模型", "", "type", "1")]:
        _v9_expect_constraint_failure(connection, insert_plugin, row)
    connection.execute("SAVEPOINT registry_release_probe")
    try:
        connection.execute(insert_plugin, (probe, "验证用插件", "", None, None))
        insert_release = "INSERT INTO plugin_release VALUES(?,?,?,?)"
        for row in [(probe, "", None, None), (probe, "1.0", "模型", None),
                    (probe + "_absent", "1.0", None, None)]:
            _v9_expect_constraint_failure(connection, insert_release, row)
        row = (probe, "1.0", None, None)
        connection.execute(insert_release, row)
        _v9_expect_constraint_failure(connection, insert_release, row)
        connection.execute("DELETE FROM plugin WHERE plugin_id=?", (probe,))
        if connection.execute("SELECT count(*) FROM plugin_release WHERE plugin_id=?", (probe,)).fetchone()[0]:
            raise RegistryError("发布外键级联约束未生效")
    finally:
        connection.execute("ROLLBACK TO registry_release_probe")
        connection.execute("RELEASE registry_release_probe")

def _v9_validate_registry(connection):
    connection.execute("PRAGMA foreign_keys=ON")
    version = connection.execute("PRAGMA user_version").fetchone()[0]
    if version != 9:
        raise RegistryError(f"user_version={version}，期望 {9}")
    tables = {row[0] for row in connection.execute("SELECT name FROM sqlite_master WHERE type='table' AND name NOT LIKE 'sqlite_%'")}
    if tables != {"plugin", "plugin_release"}:
        raise RegistryError("静态目录表集合不匹配")
    expected = {
        "plugin": (("plugin_id", "TEXT", 1, 1), ("display_name", "TEXT", 1, 0), ("adapter", "TEXT", 1, 0),
                   ("function_type", "TEXT", 0, 0), ("model_id", "TEXT", 0, 0)),
        "plugin_release": (("plugin_id", "TEXT", 1, 1), ("version", "TEXT", 1, 2),
                           ("external_name", "TEXT", 0, 0),
                           ("external_version", "TEXT", 0, 0))
    }
    for table, columns in expected.items():
        actual = tuple((r[1], r[2].upper(), r[3], r[5]) for r in connection.execute(f"PRAGMA table_info({table})"))
        if actual != columns:
            raise RegistryError(f"Schema v9 {table} 列合同不匹配")
    if connection.execute("PRAGMA integrity_check").fetchone()[0] != "ok" or connection.execute("PRAGMA foreign_key_check").fetchall():
        raise RegistryError("静态目录完整性或外键检查失败")
    for row in connection.execute("SELECT * FROM plugin"):
        _v9_validate_plugin(row)
    for row in connection.execute("SELECT * FROM plugin_release"):
        _v9_validate_release(row)
    for adapter, name in connection.execute("SELECT p.adapter,r.external_name FROM plugin p JOIN plugin_release r USING(plugin_id)"):
        if (adapter == "model") != (name is not None):
            raise RegistryError("加载适配器与外部包元数据不一致")
    _v9_validate_constraints(connection)


def _v10_validate_plugin(row):
    """冻结 v10 可选展示名和五列身份规则，不受现行目录字段调整影响。"""
    plugin_id, display_name, adapter, function_type, model_id = row
    if (not _v9_valid_id(plugin_id) or not isinstance(display_name, str)
            or len(display_name.encode("utf-8")) > 512 or (adapter and not _v9_valid_id(adapter))):
        raise RegistryError("Schema v10 插件标识、展示名或加载适配器非法")
    if adapter == "model":
        if (plugin_id, function_type, model_id) != _v9_model_identity(function_type, model_id):
            raise RegistryError("Schema v10 Model 身份与规范组合字段不一致")
    elif function_type is not None or model_id is not None:
        raise RegistryError("Schema v10 非 Model 身份不能携带 Model 组合字段")


def _v10_validate_constraints(connection):
    probe = "dcp.constraint_probe_" + uuid.uuid4().hex
    insert_plugin = "INSERT INTO plugin(plugin_id,display_name,adapter,function_type,model_id) VALUES(?,?,?,?,?)"
    for row in [("Upper", "模型", "", None, None), (probe, "中" * 171, "", None, None),
                (probe, sqlite3.Binary(b"name"), "", None, None),
                (probe, "模型", "model", None, None), (probe, "模型", "", "type", "1")]:
        expect_constraint_failure(connection, "Schema v10", insert_plugin, row)
    connection.execute("SAVEPOINT registry_display_probe")
    try:
        for display_name in ("", " ", "含\0控制\n\r\x1b字符", "中" * 170 + "ab"):
            connection.execute(insert_plugin, (probe, display_name, "", None, None))
            connection.execute("DELETE FROM plugin WHERE plugin_id=?", (probe,))
    finally:
        connection.execute("ROLLBACK TO registry_display_probe")
        connection.execute("RELEASE registry_display_probe")
    connection.execute("SAVEPOINT registry_release_probe")
    try:
        connection.execute(insert_plugin, (probe, "验证用插件", "", None, None))
        insert_release = "INSERT INTO plugin_release(plugin_id,version,external_name,external_version) VALUES(?,?,?,?)"
        for row in [(probe, "", None, None), (probe, "1.0", "模型", None),
                    (probe + "_absent", "1.0", None, None)]:
            expect_constraint_failure(connection, "Schema v10", insert_release, row)
        row = (probe, "1.0", None, None)
        connection.execute(insert_release, row)
        expect_constraint_failure(connection, "Schema v10", insert_release, row)
        connection.execute("DELETE FROM plugin WHERE plugin_id=?", (probe,))
        if connection.execute("SELECT count(*) FROM plugin_release WHERE plugin_id=?", (probe,)).fetchone()[0]:
            raise RegistryError("Schema v10 发布外键级联约束未生效")
    finally:
        connection.execute("ROLLBACK TO registry_release_probe")
        connection.execute("RELEASE registry_release_probe")


def _v10_validate_registry(connection):
    """历史 v10 合同独立验收；跨版本转换前不使用现行六列身份校验。"""
    connection.execute("PRAGMA foreign_keys=ON")
    if schema_version(connection) != 10 or table_names(connection) != {"plugin", "plugin_release"}:
        raise RegistryError("Schema v10 版本或静态目录表集合不匹配")
    expected = {
        "plugin": (("plugin_id", "TEXT", 1, 1), ("display_name", "TEXT", 1, 0), ("adapter", "TEXT", 1, 0),
                   ("function_type", "TEXT", 0, 0), ("model_id", "TEXT", 0, 0)),
        "plugin_release": (("plugin_id", "TEXT", 1, 1), ("version", "TEXT", 1, 2),
                           ("external_name", "TEXT", 0, 0), ("external_version", "TEXT", 0, 0)),
    }
    for table, columns in expected.items():
        actual = tuple((row[1], row[2].upper(), row[3], row[5])
                       for row in connection.execute(f"PRAGMA table_info({table})"))
        if actual != columns:
            raise RegistryError(f"Schema v10 {table} 列合同不匹配")
    validate_integrity(connection)
    for row in connection.execute("SELECT * FROM plugin"):
        _v10_validate_plugin(row)
    for row in connection.execute("SELECT * FROM plugin_release"):
        _v9_validate_release(row)
    for adapter, name in connection.execute(
            "SELECT p.adapter,r.external_name FROM plugin p JOIN plugin_release r USING(plugin_id)"):
        if (adapter == "model") != (name is not None):
            raise RegistryError("Schema v10 加载适配器与外部包元数据不一致")
    _v10_validate_constraints(connection)


def _v11_validate_registry(connection):
    """冻结六列身份与两列发布合同；现行纯身份校验不能代替历史数据验收。"""
    connection.execute("PRAGMA foreign_keys=ON")
    if schema_version(connection) != 11 or table_names(connection) != {"plugin", "plugin_release"}:
        raise RegistryError("Schema v11 版本或静态目录表集合不匹配")
    expected = {
        "plugin": (("plugin_id", "TEXT", 1, 1), ("display_name", "TEXT", 1, 0), ("adapter", "TEXT", 1, 0),
                   ("function_type", "TEXT", 0, 0), ("model_id", "TEXT", 0, 0), ("external_name", "TEXT", 0, 0)),
        "plugin_release": (("plugin_id", "TEXT", 1, 1), ("version", "TEXT", 1, 2)),
    }
    for table, columns in expected.items():
        actual = tuple((row[1], row[2].upper(), row[3], row[5])
                       for row in connection.execute(f"PRAGMA table_info({table})"))
        if actual != columns:
            raise RegistryError(f"Schema v11 {table} 列合同不匹配")
    validate_integrity(connection)
    for row in connection.execute("SELECT * FROM plugin"):
        _v10_validate_plugin(row[:5])
        _, _, adapter, _, _, external_name = row
        if not isinstance(adapter, str) or (adapter == "model" and not _v9_valid_text(external_name)):
            raise RegistryError("Schema v11 加载适配器或稳定包匹配名非法")
        if adapter != "model" and external_name is not None:
            raise RegistryError("Schema v11 非 Model 身份不能携带包匹配名")
    for plugin_id, version in connection.execute("SELECT * FROM plugin_release"):
        if not _v9_valid_id(plugin_id) or not _v9_valid_version(version):
            raise RegistryError("Schema v11 插件发布身份非法")
    _v11_validate_constraints(connection)


def _v11_validate_constraints(connection):
    probe = "dcp.constraint_probe_" + uuid.uuid4().hex
    insert_plugin = "INSERT INTO plugin VALUES(?,?,?,?,?,?)"
    for row in [("Upper", "模型", "", None, None, None), (probe, "中" * 171, "", None, None, None),
                (probe, sqlite3.Binary(b"name"), "", None, None, None),
                (probe, "模型", "model", None, None, "包"), (probe, "模型", "", "type", "1", None),
                (probe, "模型", "", None, None, "包")]:
        expect_constraint_failure(connection, "Schema v11", insert_plugin, row)
    probe_type = "constraint_probe_" + uuid.uuid4().hex
    for name in (None, "", " 包 ", "含\0字符", "含\n换行", "含\x7f字符", "中" * 171, sqlite3.Binary(b"name")):
        expect_constraint_failure(connection, "Schema v11", insert_plugin,
                                  ("model." + probe_type + ".1", "模型", "model", probe_type, "1", name))
    connection.execute("SAVEPOINT registry_display_probe")
    try:
        for display_name in ("", " ", "含\0控制\n\r\x1b字符", "中" * 170 + "ab"):
            connection.execute(insert_plugin, (probe, display_name, "", None, None, None))
            connection.execute("DELETE FROM plugin WHERE plugin_id=?", (probe,))
    finally:
        connection.execute("ROLLBACK TO registry_display_probe")
        connection.execute("RELEASE registry_display_probe")
    connection.execute("SAVEPOINT registry_release_probe")
    try:
        connection.execute(insert_plugin, (probe, "验证用插件", "", None, None, None))
        insert_release = "INSERT INTO plugin_release VALUES(?,?)"
        for row in [(probe, ""), (probe + "_absent", "1.0")]:
            expect_constraint_failure(connection, "Schema v11", insert_release, row)
        row = (probe, "1.0")
        connection.execute(insert_release, row)
        expect_constraint_failure(connection, "Schema v11", insert_release, row)
        connection.execute("DELETE FROM plugin WHERE plugin_id=?", (probe,))
        if connection.execute("SELECT count(*) FROM plugin_release WHERE plugin_id=?", (probe,)).fetchone()[0]:
            raise RegistryError("Schema v11 发布外键级联约束未生效")
    finally:
        connection.execute("ROLLBACK TO registry_release_probe")
        connection.execute("RELEASE registry_release_probe")


def v12_identity_rows(connection):
    """从历史发布提取稳定匹配名；旧发布版本只在备份中保留，不作为身份准入条件。"""
    plugins = []
    for row in connection.execute("SELECT * FROM plugin ORDER BY plugin_id"):
        plugin_id, _, adapter, _, _ = row
        releases = connection.execute(
            "SELECT version,external_name,external_version FROM plugin_release WHERE plugin_id=? ORDER BY version",
            (plugin_id,),
        ).fetchall()
        external_name = None
        if adapter == "model":
            names = {release[1] for release in releases}
            if not releases or None in names:
                raise MigrationError("Model 缺少可上移的外部匹配名：" + plugin_id)
            if len(names) != 1:
                raise MigrationError("同一 Model 的 external_name 不一致，不能无损上移：" + plugin_id)
            external_name = next(iter(names))
        plugins.append((*row, external_name))
    return plugins


def transcript_v7(connection, migration_directory, explicit_mapping=None):
    records = json.loads((Path(migration_directory) / "007_to_008.json").read_text())
    if explicit_mapping:
        records += json.loads(Path(explicit_mapping).read_text())
    mappings = {}
    for row in records:
        old_id = row.get("old_plugin_id", row.get("plugin_id"))
        if old_id in mappings:
            raise MigrationError("旧逻辑身份存在重复组合映射")
        mappings[old_id] = _v9_model_identity(row["function_type"], row["model_id"])
    plugins = {}
    releases = {}
    old_plugins = list(connection.execute("SELECT * FROM plugin"))
    old_releases = list(connection.execute("SELECT * FROM plugin_release"))
    identities = {}
    for old_id, display_name, adapter, _ in old_plugins:
        if adapter == "model":
            if old_id not in mappings:
                raise MigrationError(f"未知 Model 身份要求显式组合映射：{old_id}")
            identity, function_type, model_id = mappings[old_id]
        else:
            identity, function_type, model_id = old_id, None, None
        plugin = (identity, display_name, adapter, function_type, model_id)
        if identity in plugins and plugins[identity] != plugin:
            raise MigrationError("身份归并的目录元数据冲突")
        plugins[identity] = plugin
        identities[old_id] = identity
    for old_id, version, digest, name, external_version, _ in old_releases:
        release = (identities[old_id], _v9_normalize_version(version), name, external_version)
        key = release[:2]
        previous = releases.get(key)
        if previous and previous != release:
            raise MigrationError("归并发布的外部元数据冲突")
        releases[key] = release
    connection.execute("DROP TABLE plugin_release")
    connection.execute("DROP TABLE plugin")
    connection.executescript((Path(migration_directory) / "schema_009.sql").read_text())
    connection.executemany("INSERT INTO plugin VALUES(?,?,?,?,?)", plugins.values())
    connection.executemany("INSERT INTO plugin_release VALUES(?,?,?,?)", releases.values())

@dataclass(frozen=True)
class MigrationResult:
    """迁移结论；check-only 和已是当前版本时都没有新备份。"""

    original_schema_version: int
    changed: bool
    backup_path: str | None = None


def migrate_copy(database_path, migration_directory, explicit_mapping=None):
    with sqlite3.connect(database_path) as connection:
        original_schema_version = schema_version(connection)
        if original_schema_version == CURRENT_SCHEMA_VERSION:
            validate_registry(connection)
            return MigrationResult(original_schema_version=original_schema_version, changed=False)
        if original_schema_version == 8:
            # 先按旧链删除摘要，随后的固定 Schema 9 验收仍使用旧展示规则。
            before_plugins = list(connection.execute("SELECT * FROM plugin ORDER BY plugin_id"))
            before_releases = list(connection.execute("SELECT plugin_id,version,external_name,external_version FROM plugin_release ORDER BY plugin_id,version"))
            connection.executescript((Path(migration_directory) / "008_to_009.sql").read_text())
            after_plugins = list(connection.execute("SELECT * FROM plugin ORDER BY plugin_id"))
            after_releases = list(connection.execute("SELECT * FROM plugin_release ORDER BY plugin_id,version"))
            if before_plugins != after_plugins or before_releases != after_releases:
                raise MigrationError("v9 迁移未完整保留身份和发布元数据")
        elif original_schema_version not in (9, 10, 11):
            validate_source(connection, original_schema_version)
        original_identities = identity_set(connection, original_schema_version) if original_schema_version < 6 else set()
    if original_schema_version <= 7:
        mappings = read_mapping(Path(migration_directory) / "005_to_006.json") if original_schema_version < 6 else {}
        if explicit_mapping:
            mappings.update(read_mapping(explicit_mapping))
        for current_version in range(original_schema_version, 7):
            with sqlite3.connect(database_path) as connection:
                connection.execute("PRAGMA foreign_keys=ON")
                preserved = None
                if current_version == 6:
                    validate_v6_registry(connection)
                    preserved = (list(connection.execute("SELECT plugin_id,display_name,adapter,enabled FROM plugin ORDER BY plugin_id")),
                                 list(connection.execute("SELECT * FROM plugin_release ORDER BY plugin_id,version")))
                connection.executescript(read_migration(migration_directory, current_version))
                if preserved is not None:
                    actual = (list(connection.execute("SELECT * FROM plugin ORDER BY plugin_id")),
                              list(connection.execute("SELECT * FROM plugin_release ORDER BY plugin_id,version")))
                    if actual != preserved:
                        raise MigrationError("schema 7 迁移未完整保留静态身份和发布信息")
                if schema_version(connection) != current_version + 1:
                    raise MigrationError("迁移 SQL 没有正确递增版本")
                if current_version == 4:
                    if not original_identities <= identity_set(connection, 5):
                        raise MigrationError("迁移到 v5 时丢失旧登记")
                if current_version == 5:
                    if not original_identities <= set(connection.execute("SELECT type,subtype,id,name,package_version,enabled FROM plugin_v5")):
                        raise MigrationError("v6 转录前丢失旧登记")
                    transcript_v5(connection, mappings)
        with sqlite3.connect(database_path) as connection:
            _v7_validate_registry(connection)
            transcript_v7(connection, migration_directory, explicit_mapping)
    with sqlite3.connect(database_path) as connection:
        if schema_version(connection) == 9:
            _v9_validate_registry(connection)
            before_plugins = list(connection.execute("SELECT * FROM plugin ORDER BY plugin_id"))
            before_releases = list(connection.execute("SELECT * FROM plugin_release ORDER BY plugin_id,version"))
            connection.executescript((Path(migration_directory) / "009_to_010.sql").read_text())
            _v10_validate_registry(connection)
            after_plugins = list(connection.execute("SELECT * FROM plugin ORDER BY plugin_id"))
            after_releases = list(connection.execute("SELECT * FROM plugin_release ORDER BY plugin_id,version"))
            if before_plugins != after_plugins or before_releases != after_releases:
                raise MigrationError("v10 迁移未完整保留身份和发布元数据")
        if schema_version(connection) == 11:
            _v11_validate_registry(connection)
            before_plugins = list(connection.execute("SELECT * FROM plugin ORDER BY plugin_id"))
            migration_file = "011_to_012.sql"
        else:
            _v10_validate_registry(connection)
            before_plugins = v12_identity_rows(connection)
            migration_file = "010_to_012.sql"
        connection.executescript((Path(migration_directory) / migration_file).read_text())
        validate_registry(connection)
        after_plugins = list(connection.execute("SELECT * FROM plugin ORDER BY plugin_id"))
        if before_plugins != after_plugins:
            raise MigrationError("v12 迁移未完整保留身份和稳定外部名称")
    return MigrationResult(original_schema_version=original_schema_version, changed=True)


def source_signature(path):
    result = []
    for suffix in ("", "-wal"):
        candidate = Path(str(path) + suffix)
        if candidate.exists():
            state = candidate.stat()
            result.append((suffix, state.st_ino, state.st_size, state.st_mtime_ns))
    return result


def validate_current_database(database_path):
    with tempfile.TemporaryDirectory(prefix="dcp_registry_validate_") as directory:
        copy = Path(directory) / "plugin.db"
        create_consistent_copy(database_path, copy, writable=True)
        with sqlite3.connect(copy) as connection:
            validate_registry(connection)


def migrate_database(database_path, migration_directory, check_only, explicit_mapping=None):
    database_path = Path(database_path).absolute()
    if not database_path.is_file() or database_path.is_symlink():
        raise MigrationError("plugin.db 必须为现存普通文件")
    original_mode = stat.S_IMODE(database_path.stat().st_mode)
    signature = source_signature(database_path)
    descriptor, temporary = tempfile.mkstemp(prefix=".plugin_db_migrate_", suffix=".tmp", dir=database_path.parent)
    os.close(descriptor)
    try:
        create_consistent_copy(database_path, temporary, writable=True)
        result = migrate_copy(temporary, migration_directory, explicit_mapping)
        original_schema_version = result.original_schema_version
        if check_only or not result.changed:
            return result
        if signature != source_signature(database_path):
            raise MigrationError("迁移期间源数据库发生变化，请停止静态库写入后重试")
        backup_descriptor, backup_path = tempfile.mkstemp(prefix=database_path.name + f".v{original_schema_version}.", suffix=".bak", dir=database_path.parent)
        os.close(backup_descriptor)
        create_consistent_copy(database_path, backup_path)
        fsync_file(backup_path)
        Path(temporary).chmod(original_mode)
        fsync_file(temporary)
        if signature != source_signature(database_path):
            raise MigrationError("保存备份期间源数据库发生变化，已保留备份并停止替换")
        os.replace(temporary, database_path)
        # 静态库无后台写者；同目录副本已经包含迁移前的 WAL 内容。
        for suffix in ("-wal", "-shm"):
            sidecar = Path(str(database_path) + suffix)
            if sidecar.exists():
                sidecar.unlink()
        fsync_directory(database_path.parent)
        return MigrationResult(original_schema_version=original_schema_version, changed=True, backup_path=backup_path)
    finally:
        if os.path.exists(temporary):
            os.remove(temporary)


def main():
    args = parse_args()
    try:
        if args.require_current:
            validate_current_database(args.database)
            print(f"plugin.db Schema v12 严格校验通过: {Path(args.database).absolute()}")
            return 0
        result = migrate_database(args.database, args.migrations, args.check_only, args.identity_map)
    except (OSError, sqlite3.Error, MigrationError, RegistryError, ValueError, KeyError, TypeError) as error:
        print(f"错误: plugin.db 迁移失败: {error}", file=sys.stderr)
        return 1
    if args.check_only:
        print(f"plugin.db v{result.original_schema_version}->v12 迁移预检通过" if result.changed else "plugin.db Schema v12 校验通过")
    elif result.changed:
        print(f"plugin.db 已从 v{result.original_schema_version} 迁移到 v12: {Path(args.database).absolute()}")
        print(f"迁移前备份: {result.backup_path}")
    else:
        print("plugin.db 已是 Schema v12，校验通过")
    return 0


if __name__ == "__main__":
    sys.exit(main())
