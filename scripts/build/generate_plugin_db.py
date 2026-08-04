#!/usr/bin/env python3
"""由受审 SQL 生成 DCP plugin.db Schema v4。"""

import argparse
import os
import sqlite3
import sys
import tempfile


EXPECTED_USER_VERSION = 4
EXPECTED_MODEL_COUNT = 13
EXPECTED_HOST_COUNT = 1


class DatabaseError(RuntimeError):
    """生成或校验失败。"""


def parse_args():
    parser = argparse.ArgumentParser(description="生成并校验 DCP plugin.db Schema v4")
    parser.add_argument("--schema", required=True, help="plugin_schema.sql 路径")
    parser.add_argument("--data", required=True, help="plugin_data.sql 路径")
    parser.add_argument("--output", required=True, help="输出 plugin.db 路径")
    return parser.parse_args()


def read_text(path, description):
    if not os.path.isfile(path):
        raise DatabaseError(f"{description}不存在: {path}")
    with open(path, "r", encoding="utf-8") as source:
        return source.read()


def table_names(connection):
    return {
        row[0]
        for row in connection.execute(
            "SELECT name FROM sqlite_master "
            "WHERE type='table' AND name NOT LIKE 'sqlite_%'"
        )
    }


def expect_constraint_failure(connection, sql, parameters=()):
    connection.execute("SAVEPOINT validate_constraint")
    try:
        try:
            connection.execute(sql, parameters)
        except sqlite3.IntegrityError:
            return
        raise DatabaseError(f"Schema v4 约束未生效: {sql}")
    finally:
        connection.execute("ROLLBACK TO validate_constraint")
        connection.execute("RELEASE validate_constraint")


def validate_constraints(connection):
    next_id = connection.execute(
        "SELECT COALESCE(MAX(plugin_id), 0) + 1000000 FROM plugin"
    ).fetchone()[0]
    insert = (
        "INSERT INTO plugin"
        "(plugin_id,plugin_type,name,package_version,enabled) "
        "VALUES(?,?,?,?,?)"
    )
    invalid_rows = (
        (0, "model", "constraint-zero-id", "1.0", 1),
        (next_id, "other", "constraint-type", "1.0", 1),
        (next_id + 1, "model", " padded-name ", "1.0", 1),
        (next_id + 2, "model", "constraint-version", " 1.0 ", 1),
        (next_id + 3, "model", "constraint-enabled", "1.0", 2),
    )
    for row in invalid_rows:
        expect_constraint_failure(connection, insert, row)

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
            raise DatabaseError("Schema v4 静态身份 UNIQUE 约束未生效")
    finally:
        connection.execute("ROLLBACK TO validate_unique")
        connection.execute("RELEASE validate_unique")


def validate_schema(connection):
    if table_names(connection) != {"plugin"}:
        raise DatabaseError(
            f"表集合为 {sorted(table_names(connection))}，期望仅包含 plugin"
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
        raise DatabaseError(
            f"plugin 列合同为 {column_info}，期望 {expected_info}"
        )

    version = connection.execute("PRAGMA user_version").fetchone()[0]
    if version != EXPECTED_USER_VERSION:
        raise DatabaseError(
            f"user_version={version}，期望 {EXPECTED_USER_VERSION}"
        )

    integrity = connection.execute("PRAGMA integrity_check").fetchone()[0]
    if integrity != "ok":
        raise DatabaseError(f"integrity_check 返回: {integrity}")

    if connection.execute("PRAGMA foreign_key_check").fetchall():
        raise DatabaseError("foreign_key_check 存在违规记录")

    invalid = connection.execute(
        "SELECT COUNT(*) FROM plugin "
        "WHERE plugin_id <= 0 "
        "OR plugin_type NOT IN ('model', 'host') "
        "OR enabled NOT IN (0, 1) "
        "OR length(name) = 0 OR name <> trim(name) "
        "OR length(package_version) = 0 "
        "OR package_version <> trim(package_version)"
    ).fetchone()[0]
    if invalid:
        raise DatabaseError(f"存在 {invalid} 条不符合 v4 合同的身份记录")

    duplicates = connection.execute(
        "SELECT COUNT(*) FROM ("
        "SELECT plugin_type, name, package_version "
        "FROM plugin GROUP BY plugin_type, name, package_version "
        "HAVING COUNT(*) > 1)"
    ).fetchone()[0]
    if duplicates:
        raise DatabaseError(f"存在 {duplicates} 组重复静态身份")

    validate_constraints(connection)


def validate_baseline(connection):
    model_count = connection.execute(
        "SELECT COUNT(*) FROM plugin WHERE plugin_type='model'"
    ).fetchone()[0]
    if model_count != EXPECTED_MODEL_COUNT:
        raise DatabaseError(
            f"Model 数量为 {model_count}，期望 {EXPECTED_MODEL_COUNT}"
        )

    model_ids = [
        row[0]
        for row in connection.execute(
            "SELECT plugin_id FROM plugin "
            "WHERE plugin_type='model' ORDER BY plugin_id"
        )
    ]
    expected_ids = list(range(1, EXPECTED_MODEL_COUNT + 1))
    if model_ids != expected_ids:
        raise DatabaseError(f"Model plugin_id 为 {model_ids}，期望 {expected_ids}")

    host_rows = connection.execute(
        "SELECT plugin_id, name, package_version, enabled "
        "FROM plugin WHERE plugin_type='host'"
    ).fetchall()
    if host_rows != [(1001, "demo_model", "1.0", 1)]:
        raise DatabaseError(
            "Host 基线必须且只能为 (1001, demo_model, 1.0, enabled)"
        )


def validate_database(path):
    with sqlite3.connect(path) as connection:
        connection.execute("PRAGMA foreign_keys = ON")
        validate_schema(connection)
        validate_baseline(connection)


def execute_scripts(path, schema_sql, data_sql):
    with sqlite3.connect(path) as connection:
        connection.execute("PRAGMA foreign_keys = ON")
        connection.executescript(schema_sql)
        connection.executescript(data_sql)
        connection.commit()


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


def generate(schema_path, data_path, output_path):
    schema_sql = read_text(schema_path, "Schema 文件 ")
    data_sql = read_text(data_path, "基线数据文件 ")

    output_path = os.path.abspath(output_path)
    output_directory = os.path.dirname(output_path)
    os.makedirs(output_directory, exist_ok=True)

    descriptor, temporary_path = tempfile.mkstemp(
        prefix=".plugin_db_v4_", suffix=".tmp", dir=output_directory
    )
    os.close(descriptor)
    try:
        execute_scripts(temporary_path, schema_sql, data_sql)
        validate_database(temporary_path)
        fsync_file(temporary_path)
        os.replace(temporary_path, output_path)
        fsync_directory(output_directory)
    finally:
        if os.path.exists(temporary_path):
            os.remove(temporary_path)


def main():
    args = parse_args()
    try:
        generate(args.schema, args.data, args.output)
    except (OSError, sqlite3.Error, DatabaseError) as error:
        print(f"错误: plugin.db 生成失败: {error}", file=sys.stderr)
        return 1

    print(
        f"plugin.db Schema v4 生成成功: {args.output}，"
        f"Model 数量 {EXPECTED_MODEL_COUNT}，Host 数量 {EXPECTED_HOST_COUNT}"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
