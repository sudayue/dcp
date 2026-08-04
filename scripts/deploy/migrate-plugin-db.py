#!/usr/bin/env python3
"""安全迁移 DCP plugin.db 到 Schema v4。

只支持明确的版本链：
    v2 -> v3 -> v4
    v3 -> v4

迁移始终在同目录临时副本上完成并验证，通过后原子替换。
"""

import argparse
import os
from pathlib import Path
import shutil
import sqlite3
import sys
import tempfile


CURRENT_SCHEMA_VERSION = 4
MIGRATION_FILES = {
    2: "002_to_003.sql",
    3: "003_to_004.sql",
}


class MigrationError(RuntimeError):
    """迁移合同错误。"""


def parse_args():
    parser = argparse.ArgumentParser(description="迁移已有 plugin.db 到 Schema v4")
    parser.add_argument("--database", required=True, help="待迁移 plugin.db 路径")
    parser.add_argument(
        "--migrations",
        required=True,
        help="包含 002_to_003.sql 和 003_to_004.sql 的目录",
    )
    parser.add_argument(
        "--check-only",
        action="store_true",
        help="在一致性副本上演练完整迁移，不修改原数据库",
    )
    parser.add_argument(
        "--require-current",
        action="store_true",
        help="要求数据库已经是严格合法的 Schema v4，不执行迁移",
    )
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
            f"Schema v{version} 表集合为 {sorted(tables)}，"
            "期望 plugin_info/model_info"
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
        "SELECT DISTINCT type FROM plugin_info "
        "WHERE type NOT IN ('model', 'host')"
    ).fetchall()
    if invalid_types:
        raise MigrationError(
            f"Schema v{version} 存在不支持的插件类型: "
            f"{[row[0] for row in invalid_types]}"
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


def expect_v4_constraint(connection, sql, parameters=()):
    connection.execute("SAVEPOINT validate_constraint")
    try:
        try:
            connection.execute(sql, parameters)
        except sqlite3.IntegrityError:
            return
        raise MigrationError(f"Schema v4 约束未生效: {sql}")
    finally:
        connection.execute("ROLLBACK TO validate_constraint")
        connection.execute("RELEASE validate_constraint")


def validate_v4_constraints(connection):
    next_id = connection.execute(
        "SELECT COALESCE(MAX(plugin_id), 0) + 1000000 FROM plugin"
    ).fetchone()[0]
    insert = (
        "INSERT INTO plugin"
        "(plugin_id,plugin_type,name,package_version,enabled) "
        "VALUES(?,?,?,?,?)"
    )
    for row in (
        (0, "model", "constraint-zero-id", "1.0", 1),
        (next_id, "other", "constraint-type", "1.0", 1),
        (next_id + 1, "model", " padded-name ", "1.0", 1),
        (next_id + 2, "model", "constraint-version", " 1.0 ", 1),
        (next_id + 3, "model", "constraint-enabled", "1.0", 2),
    ):
        expect_v4_constraint(connection, insert, row)

    connection.execute("SAVEPOINT validate_unique")
    try:
        connection.execute(
            insert,
            (next_id + 10, "model", "constraint-unique", "1.0", 1),
        )
        try:
            connection.execute(
                insert,
                (next_id + 11, "model", "constraint-unique", "1.0", 0),
            )
        except sqlite3.IntegrityError:
            pass
        else:
            raise MigrationError("Schema v4 静态身份 UNIQUE 约束未生效")
    finally:
        connection.execute("ROLLBACK TO validate_unique")
        connection.execute("RELEASE validate_unique")


def validate_v4_schema(connection):
    version = schema_version(connection)
    if version != CURRENT_SCHEMA_VERSION:
        raise MigrationError(
            f"user_version={version}，期望 {CURRENT_SCHEMA_VERSION}"
        )

    tables = table_names(connection)
    if tables != {"plugin"}:
        raise MigrationError(
            f"Schema v4 表集合为 {sorted(tables)}，期望仅包含 plugin"
        )

    column_info = tuple(
        (row[1], row[2].upper(), row[3], row[4], row[5])
        for row in connection.execute("PRAGMA table_info(plugin)")
    )
    expected_info = (
        ("plugin_id", "INTEGER", 0, None, 1),
        ("plugin_type", "TEXT", 1, None, 0),
        ("name", "TEXT", 1, None, 0),
        ("package_version", "TEXT", 1, None, 0),
        ("enabled", "INTEGER", 1, None, 0),
    )
    if column_info != expected_info:
        raise MigrationError(
            f"Schema v4 plugin 列合同为 {column_info}，期望 {expected_info}"
        )

    invalid = connection.execute(
        "SELECT COUNT(*) FROM plugin "
        "WHERE plugin_id <= 0 "
        "OR plugin_type NOT IN ('model', 'host') "
        "OR enabled NOT IN (0, 1) "
        "OR length(name)=0 OR name<>trim(name) "
        "OR length(package_version)=0 "
        "OR package_version<>trim(package_version)"
    ).fetchone()[0]
    if invalid:
        raise MigrationError(f"Schema v4 存在 {invalid} 条非法静态身份")

    duplicates = connection.execute(
        "SELECT COUNT(*) FROM ("
        "SELECT plugin_type, name, package_version "
        "FROM plugin GROUP BY plugin_type, name, package_version "
        "HAVING COUNT(*) > 1)"
    ).fetchone()[0]
    if duplicates:
        raise MigrationError(f"Schema v4 存在 {duplicates} 组重复身份")

    host = connection.execute(
        "SELECT plugin_type, name, package_version "
        "FROM plugin WHERE plugin_id=1001"
    ).fetchone()
    if host != ("host", "demo_model", "1.0"):
        raise MigrationError(
            "plugin_id=1001 必须保持 demo_model 1.0 Host 身份"
        )

    validate_v4_constraints(connection)
    validate_integrity(connection)


def legacy_identities(connection):
    return {
        (row[0], row[1], row[2], row[3], row[4])
        for row in connection.execute(
            "SELECT plugin_id, type, name, version, enabled FROM plugin_info"
        )
    }


def v4_identities(connection):
    return {
        (row[0], row[1], row[2], row[3], row[4])
        for row in connection.execute(
            "SELECT plugin_id, plugin_type, name, package_version, enabled "
            "FROM plugin"
        )
    }


def read_migration(directory, source_version):
    filename = MIGRATION_FILES[source_version]
    path = os.path.join(directory, filename)
    if not os.path.isfile(path):
        raise MigrationError(f"缺少迁移 SQL: {path}")
    with open(path, "r", encoding="utf-8") as source:
        return source.read()


def create_consistent_copy(source_path, destination_path):
    if os.path.exists(destination_path):
        os.remove(destination_path)
    source_uri = Path(source_path).resolve().as_uri() + "?mode=ro"
    with sqlite3.connect(source_uri, uri=True) as source:
        with sqlite3.connect(destination_path) as destination:
            source.backup(destination)
    shutil.copystat(source_path, destination_path)


def fsync_file(path):
    descriptor = os.open(path, os.O_RDONLY)
    try:
        os.fsync(descriptor)
    finally:
        os.close(descriptor)


def fsync_directory(path):
    descriptor = os.open(path, os.O_RDONLY)
    try:
        os.fsync(descriptor)
    finally:
        os.close(descriptor)


def migrate_copy(database_path, migration_directory):
    with sqlite3.connect(database_path) as connection:
        source_version = schema_version(connection)
        if source_version == CURRENT_SCHEMA_VERSION:
            validate_v4_schema(connection)
            return source_version, False

        if source_version not in MIGRATION_FILES:
            raise MigrationError(
                f"不支持从 Schema v{source_version} "
                f"迁移到 v{CURRENT_SCHEMA_VERSION}"
            )

        validate_legacy_schema(connection, source_version)
        original_identities = legacy_identities(connection)

    current_version = source_version
    while current_version < CURRENT_SCHEMA_VERSION:
        migration_sql = read_migration(migration_directory, current_version)
        with sqlite3.connect(database_path) as connection:
            connection.execute("PRAGMA foreign_keys = ON")
            try:
                connection.executescript(migration_sql)
            except sqlite3.Error as error:
                raise MigrationError(
                    f"执行 {MIGRATION_FILES[current_version]} 失败: {error}"
                ) from error

            next_version = schema_version(connection)
            if next_version != current_version + 1:
                raise MigrationError(
                    f"{MIGRATION_FILES[current_version]} 完成后 "
                    f"user_version={next_version}，期望 {current_version + 1}"
                )

        current_version += 1

    with sqlite3.connect(database_path) as connection:
        validate_v4_schema(connection)
        migrated_identities = v4_identities(connection)
        missing = original_identities - migrated_identities
        if missing:
            raise MigrationError(
                "迁移后丢失或修改了既有 plugin_id 身份: "
                f"{sorted(missing)}"
            )

    return source_version, True


def remove_sidecars(database_path):
    for suffix in ("-wal", "-shm"):
        sidecar = database_path + suffix
        if os.path.exists(sidecar):
            os.remove(sidecar)


def validate_current_database(database_path):
    database_path = os.path.abspath(database_path)
    if not os.path.isfile(database_path):
        raise MigrationError(f"plugin.db 不存在: {database_path}")

    descriptor, temporary_path = tempfile.mkstemp(
        prefix="plugin_db_validate_", suffix=".tmp"
    )
    os.close(descriptor)
    try:
        create_consistent_copy(database_path, temporary_path)
        with sqlite3.connect(temporary_path) as connection:
            validate_v4_schema(connection)
    finally:
        if os.path.exists(temporary_path):
            os.remove(temporary_path)


def migrate_database(database_path, migration_directory, check_only):
    database_path = os.path.abspath(database_path)
    migration_directory = os.path.abspath(migration_directory)
    if not os.path.isfile(database_path):
        raise MigrationError(f"plugin.db 不存在: {database_path}")
    if not os.path.isdir(migration_directory):
        raise MigrationError(f"迁移目录不存在: {migration_directory}")

    database_directory = os.path.dirname(database_path)
    descriptor, temporary_path = tempfile.mkstemp(
        prefix=".plugin_db_migrate_", suffix=".tmp", dir=database_directory
    )
    os.close(descriptor)

    try:
        create_consistent_copy(database_path, temporary_path)
        source_version, migrated = migrate_copy(
            temporary_path, migration_directory
        )
        fsync_file(temporary_path)

        if check_only or not migrated:
            return source_version, migrated, None

        backup_path = f"{database_path}.v{source_version}.bak"
        backup_temporary = backup_path + ".tmp"
        try:
            create_consistent_copy(database_path, backup_temporary)
            fsync_file(backup_temporary)
            os.replace(backup_temporary, backup_path)
        finally:
            if os.path.exists(backup_temporary):
                os.remove(backup_temporary)

        os.replace(temporary_path, database_path)
        remove_sidecars(database_path)
        fsync_directory(database_directory)
        return source_version, True, backup_path
    finally:
        if os.path.exists(temporary_path):
            os.remove(temporary_path)


def main():
    args = parse_args()
    try:
        if args.require_current:
            validate_current_database(args.database)
            print(f"plugin.db Schema v4 严格校验通过: {os.path.abspath(args.database)}")
            return 0
        source_version, migrated, backup_path = migrate_database(
            args.database, args.migrations, args.check_only
        )
    except (OSError, sqlite3.Error, MigrationError) as error:
        print(f"错误: plugin.db 迁移失败: {error}", file=sys.stderr)
        return 1

    database_path = os.path.abspath(args.database)
    if args.check_only:
        if migrated:
            print(
                f"plugin.db v{source_version}->v4 迁移预检通过: "
                f"{database_path}"
            )
        else:
            print(f"plugin.db Schema v4 校验通过: {database_path}")
        return 0

    if migrated:
        print(
            f"plugin.db 已从 Schema v{source_version} 迁移到 v4: "
            f"{database_path}"
        )
        print(f"迁移前备份: {backup_path}")
    else:
        print(f"plugin.db 已是 Schema v4，校验通过: {database_path}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
