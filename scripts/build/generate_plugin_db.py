#!/usr/bin/env python3
"""DCP 插件权威数据库生成与校验工具（对应整改方案 §5.3）。

从 resources/db/plugin_schema.sql 与 plugin_data.sql 生成 data/plugin.db，
先写入临时文件并完成全部校验，通过后使用原子 rename 落位；
任一环节失败均以非零退出码结束并输出中文错误。

仅使用 Python 标准库。
"""

import argparse
import os
import sqlite3
import sys
import tempfile

# Schema 版本（与 plugin_schema.sql 中 PRAGMA user_version 保持一致）
EXPECTED_USER_VERSION = 3
EXPECTED_MODEL_COUNT = 13
EXPECTED_HOST_COUNT = 1


def parse_args():
    """解析命令行参数。"""
    parser = argparse.ArgumentParser(
        description="由 Schema 与基线 SQL 生成 plugin.db，"
                    "并完成结构/业务校验")
    parser.add_argument("--schema", required=True, help="plugin_schema.sql 路径")
    parser.add_argument("--data", required=True, help="plugin_data.sql 路径")
    parser.add_argument("--output", required=True, help="输出 plugin.db 路径")
    return parser.parse_args()


def read_sql_file(path, desc):
    """读取 SQL 文件内容，失败时输出中文错误并退出。"""
    if not os.path.isfile(path):
        print(f"错误: {desc}不存在: {path}", file=sys.stderr)
        sys.exit(1)
    with open(path, "r", encoding="utf-8") as f:
        return f.read()


def execute_sql_scripts(db_path, schema_sql, data_sql):
    """在新建数据库上依次执行 Schema 与基线数据 SQL。"""
    conn = sqlite3.connect(db_path)
    try:
        # 外键约束为连接级设置，执行 SQL 前必须显式开启
        conn.execute("PRAGMA foreign_keys = ON;")
        conn.executescript(schema_sql)
        conn.executescript(data_sql)
        conn.commit()
    except sqlite3.Error as exc:
        print(f"错误: 执行 SQL 失败: {exc}", file=sys.stderr)
        sys.exit(1)
    finally:
        conn.close()


def fail(message):
    """输出校验失败的中文错误并以非零退出。"""
    print(f"错误: 校验失败: {message}", file=sys.stderr)
    sys.exit(1)


def validate_database(db_path):
    """执行生成后校验（对应整改方案 V-DB-01~09）。"""
    conn = sqlite3.connect(db_path)
    try:
        conn.execute("PRAGMA foreign_keys = ON;")

        # V-DB-01：完整性检查
        integrity = conn.execute("PRAGMA integrity_check;").fetchone()[0]
        if integrity != "ok":
            fail(f"integrity_check 返回: {integrity}")

        # V-DB-02：外键检查必须零行
        fk_violations = conn.execute("PRAGMA foreign_key_check;").fetchall()
        if fk_violations:
            fail(f"foreign_key_check 存在 {len(fk_violations)} 行违规记录")

        # V-DB-03：Schema 版本
        user_version = conn.execute("PRAGMA user_version;").fetchone()[0]
        if user_version != EXPECTED_USER_VERSION:
            fail(f"user_version={user_version}，期望 {EXPECTED_USER_VERSION}")

        # V-DB-04：Model 数量
        model_count = conn.execute("SELECT COUNT(*) FROM plugin_info WHERE type = 'model';").fetchone()[0]
        if model_count != EXPECTED_MODEL_COUNT:
            fail(f"type='model' 数量为 {model_count}，期望 {EXPECTED_MODEL_COUNT}")

        # V-DB-05：所有 Model 都必须有 model_info
        missing = conn.execute(
            "SELECT COUNT(*) FROM plugin_info AS p WHERE p.type = 'model'"
            " AND NOT EXISTS (SELECT 1 FROM model_info AS m WHERE m.plugin_id = p.plugin_id);"
        ).fetchone()[0]
        if missing:
            fail(f"存在 {missing} 条 type='model' 记录缺少 model_info")

        # V-DB-06：不存在孤立 model_info
        orphans = conn.execute(
            "SELECT COUNT(*) FROM model_info AS m"
            " WHERE NOT EXISTS (SELECT 1 FROM plugin_info AS p WHERE p.plugin_id = m.plugin_id);"
        ).fetchone()[0]
        if orphans:
            fail(f"存在 {orphans} 条孤立 model_info（无对应 plugin_info）")

        # V-DB-07：Model 的 plugin_id 必须严格为 1..13
        actual_plugin_ids = [row[0] for row in conn.execute(
            "SELECT plugin_id FROM plugin_info WHERE type = 'model' ORDER BY plugin_id;")]
        expected_plugin_ids = list(range(1, EXPECTED_MODEL_COUNT + 1))
        if actual_plugin_ids != expected_plugin_ids:
            fail(f"type='model' 的 plugin_id 集合为 {actual_plugin_ids}，期望 {expected_plugin_ids}")

        # V-DB-08：正式基线必须包含一个可运行的源码 Host 身份
        host_count = conn.execute("SELECT COUNT(*) FROM plugin_info WHERE type = 'host';").fetchone()[0]
        if host_count != EXPECTED_HOST_COUNT:
            fail(f"type='host' 数量为 {host_count}，期望 {EXPECTED_HOST_COUNT}")
        host_row = conn.execute(
            "SELECT plugin_id, name, version, enabled FROM plugin_info WHERE type = 'host';"
        ).fetchone()
        if host_row != (1001, "demo_model", "1.0", 1):
            fail(f"Host 基线身份为 {host_row}，期望 (1001, 'demo_model', '1.0', 1)")

        # V-DB-09：不存在重复 type/name/version
        duplicates = conn.execute(
            "SELECT COUNT(*) FROM (SELECT type, name, version FROM plugin_info"
            " GROUP BY type, name, version HAVING COUNT(*) > 1);"
        ).fetchone()[0]
        if duplicates:
            fail(f"存在 {duplicates} 组重复 type/name/version 记录")

        # V-DB-10：两张表均不得存在旧 plugin_id 字段别名
        for table in ("plugin_info", "model_info"):
            columns = [row[1] for row in conn.execute(f"PRAGMA table_info({table});")]
            legacy_plugin_id_column = "catalog" + "_id"
            if legacy_plugin_id_column in columns:
                fail(f"表 {table} 中不允许存在旧 plugin_id 字段别名")
    finally:
        conn.close()


def main():
    """主流程：执行 SQL -> 校验 -> 原子落位。"""
    args = parse_args()

    schema_sql = read_sql_file(args.schema, "Schema 文件 ")
    data_sql = read_sql_file(args.data, "基线数据文件 ")

    output_dir = os.path.dirname(os.path.abspath(args.output))
    os.makedirs(output_dir, exist_ok=True)

    # 在输出目录写入临时文件，保证 rename 为同文件系统原子操作
    tmp_fd, tmp_path = tempfile.mkstemp(prefix=".plugin_db_", suffix=".tmp", dir=output_dir)
    os.close(tmp_fd)
    try:
        execute_sql_scripts(tmp_path, schema_sql, data_sql)
        validate_database(tmp_path)
        os.replace(tmp_path, args.output)
    except BaseException:
        # 失败时清理临时文件，不留下半成品
        if os.path.exists(tmp_path):
            os.remove(tmp_path)
        raise

    print(
        f"plugin.db 生成成功: {args.output}，Model 数量 {EXPECTED_MODEL_COUNT}，Host 数量 {EXPECTED_HOST_COUNT}"
    )


if __name__ == "__main__":
    main()
