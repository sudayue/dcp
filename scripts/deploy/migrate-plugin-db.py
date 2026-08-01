#!/usr/bin/env python3
"""将 DCP 插件权威数据库安全迁移到当前 Schema 版本。"""

# 迁移后的 v3 Schema 由 PluginIdentityResolver（src/plugins/Identity/）以只读方式消费，
# 通过 UNIQUE(type, name, version) 约束完成 plugin_id 解析。

import argparse
import os
import shutil
import sqlite3
import sys
import tempfile


CURRENT_SCHEMA_VERSION = 3
HOST_PLUGIN_ID = 1001
HOST_NAME = "demo_model"
HOST_VERSION = "1.0"


def parse_args():
    """解析命令行参数。"""
    parser = argparse.ArgumentParser(description="迁移已有 plugin.db 到当前 Schema 版本")
    parser.add_argument("--database", required=True, help="待迁移 plugin.db 路径")
    parser.add_argument("--migration", required=True, help="v2 到 v3 的版本化迁移 SQL 路径")
    parser.add_argument("--check-only", action="store_true", help="仅在一致性副本上演练迁移，不修改原数据库")
    return parser.parse_args()


def fail(message):
    """以中文错误终止迁移。"""
    raise RuntimeError(message)


def validate_tables(connection):
    """验证迁移所需的基础表存在。"""
    tables = {
        row[0]
        for row in connection.execute(
            "SELECT name FROM sqlite_master WHERE type='table' AND name NOT LIKE 'sqlite_%';"
        )
    }
    if tables != {"plugin_info", "model_info"}:
        fail(f"数据库表集合为 {sorted(tables)}，期望 plugin_info/model_info")


def validate_current_database(connection):
    """验证 v3 数据库满足正式身份约束。"""
    validate_tables(connection)
    invalid_types = connection.execute(
        "SELECT DISTINCT type FROM plugin_info WHERE type NOT IN ('model', 'host');"
    ).fetchall()
    if invalid_types:
        fail(f"存在不支持的插件类型: {[row[0] for row in invalid_types]}")

    host_row = connection.execute(
        "SELECT type, name, version, enabled FROM plugin_info WHERE plugin_id=?;",
        (HOST_PLUGIN_ID,),
    ).fetchone()
    if host_row != ("host", HOST_NAME, HOST_VERSION, 1):
        fail(f"plugin_id={HOST_PLUGIN_ID} 不是启用的 {HOST_NAME} {HOST_VERSION} Host")

    if connection.execute("PRAGMA integrity_check;").fetchone()[0] != "ok":
        fail("integrity_check 未通过")
    if connection.execute("PRAGMA foreign_key_check;").fetchall():
        fail("foreign_key_check 存在违规记录")

    connection.execute("SAVEPOINT validate_schema;")
    constraint_checks = (
        ("plugin_id 正数约束", "INSERT INTO plugin_info(plugin_id,type,name,version) VALUES(-1,'model','x','1')"),
        ("插件类型约束", "INSERT INTO plugin_info(type,name,version) VALUES('other','schema-type-check','1')"),
        ("enabled 约束", "INSERT INTO plugin_info(type,name,version,enabled) VALUES('model','schema-enabled-check','1',2)"),
        ("外键约束", "INSERT INTO model_info(plugin_id,function_type) VALUES(-999999,'X')"),
    )
    try:
        for description, statement in constraint_checks:
            try:
                connection.execute(statement)
            except sqlite3.IntegrityError:
                continue
            fail(f"Schema 缺少{description}")
        connection.execute("INSERT INTO plugin_info(type,name,version) VALUES('model','schema-duplicate-check','1')")
        try:
            connection.execute("INSERT INTO plugin_info(type,name,version) VALUES('model','schema-duplicate-check','1')")
        except sqlite3.IntegrityError:
            pass
        else:
            fail("Schema 缺少 type/name/version 唯一约束")
    finally:
        connection.execute("ROLLBACK TO validate_schema;")
        connection.execute("RELEASE validate_schema;")


def create_consistent_backup(database_path, backup_path):
    """通过 SQLite Backup API 生成包含 WAL 已提交内容的一致备份。"""
    with sqlite3.connect(database_path) as source_connection:
        with sqlite3.connect(backup_path) as backup_connection:
            source_connection.backup(backup_connection)
    shutil.copystat(database_path, backup_path)


def migrate_v2_to_v3(connection, migration_sql):
    """在单个事务内收紧 type 约束并增加源码 Host 身份。"""
    invalid_types = connection.execute(
        "SELECT DISTINCT type FROM plugin_info WHERE type NOT IN ('model', 'host');"
    ).fetchall()
    if invalid_types:
        fail(f"v2 数据库存在不支持的插件类型: {[row[0] for row in invalid_types]}")

    conflicting_id = connection.execute(
        "SELECT type, name, version FROM plugin_info WHERE plugin_id=?;", (HOST_PLUGIN_ID,)
    ).fetchone()
    if conflicting_id is not None:
        fail(f"plugin_id={HOST_PLUGIN_ID} 已被占用: {conflicting_id}")
    conflicting_identity = connection.execute(
        "SELECT plugin_id FROM plugin_info WHERE type='host' AND name=? AND version=?;",
        (HOST_NAME, HOST_VERSION),
    ).fetchone()
    if conflicting_identity is not None:
        fail(f"Host {HOST_NAME} {HOST_VERSION} 已使用 plugin_id={conflicting_identity[0]}")

    try:
        connection.executescript(migration_sql)
    except BaseException:
        connection.rollback()
        raise


def process_database(database_path, migration_sql, keep_backup):
    """校验或迁移单个数据库；正式迁移时保留并使用回滚备份。"""
    with sqlite3.connect(database_path) as connection:
        connection.execute("PRAGMA foreign_keys = ON;")
        schema_version = connection.execute("PRAGMA user_version;").fetchone()[0]
        if schema_version == CURRENT_SCHEMA_VERSION:
            validate_current_database(connection)
            return False, None
        if schema_version != 2:
            fail(f"不支持从 Schema v{schema_version} 迁移到 v{CURRENT_SCHEMA_VERSION}")
        validate_tables(connection)

    backup_path = f"{database_path}.v2.bak" if keep_backup else None
    if backup_path is not None:
        create_consistent_backup(database_path, backup_path)
    try:
        with sqlite3.connect(database_path) as connection:
            migrate_v2_to_v3(connection, migration_sql)
            connection.execute("PRAGMA foreign_keys = ON;")
            validate_current_database(connection)
    except BaseException:
        if backup_path is not None:
            shutil.copy2(backup_path, database_path)
        raise
    return True, backup_path


def main():
    """备份并迁移数据库；已是当前版本时仅校验。"""
    args = parse_args()
    database_path = os.path.abspath(args.database)
    migration_path = os.path.abspath(args.migration)
    if not os.path.isfile(database_path):
        print(f"错误: plugin.db 不存在: {database_path}", file=sys.stderr)
        return 1
    if not os.path.isfile(migration_path):
        print(f"错误: 迁移 SQL 不存在: {migration_path}", file=sys.stderr)
        return 1

    with open(migration_path, "r", encoding="utf-8") as migration_file:
        migration_sql = migration_file.read()

    try:
        if args.check_only:
            with tempfile.TemporaryDirectory(prefix="dcp_plugin_db_preflight_") as temporary_directory:
                check_path = os.path.join(temporary_directory, "plugin.db")
                create_consistent_backup(database_path, check_path)
                process_database(check_path, migration_sql, keep_backup=False)
            print(f"plugin.db 迁移预检通过: {database_path}")
            return 0

        migrated, backup_path = process_database(database_path, migration_sql, keep_backup=True)
        if migrated:
            print(f"plugin.db 已从 Schema v2 迁移到 v3: {database_path}")
            print(f"迁移前备份: {backup_path}")
        else:
            print(f"plugin.db 已是 Schema v{CURRENT_SCHEMA_VERSION}，校验通过: {database_path}")
        return 0
    except (OSError, sqlite3.Error, RuntimeError) as error:
        print(f"错误: plugin.db 迁移失败: {error}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
