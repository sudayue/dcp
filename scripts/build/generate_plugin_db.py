#!/usr/bin/env python3
"""由受审 SQL 生成并严格校验 DCP plugin.db Schema v6。"""

import argparse
import json
import os
from pathlib import Path
import sqlite3
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "deploy"))
from plugin_registry import RegistryError, validate_registry


def fsync_file(path):
    with open(path, "rb") as stream:
        os.fsync(stream.fileno())


def fsync_directory(path):
    descriptor = os.open(path, os.O_RDONLY)
    try:
        os.fsync(descriptor)
    finally:
        os.close(descriptor)


def validate_baseline(connection, schema_path):
    mapping_path = Path(schema_path).parent / "migrations/005_to_006.json"
    mappings = json.loads(mapping_path.read_text(encoding="utf-8"))
    expected = {(row["plugin_id"], row["name"], "1.5") for row in mappings if row["type"] == "model"}
    actual = set(connection.execute("SELECT plugin_id,external_name,external_version FROM plugin_release"))
    if actual != expected:
        raise RegistryError("13 个受审 Model 的名称和版本转录不一致")
    if connection.execute("SELECT count(*) FROM plugin_release WHERE package_digest IS NOT NULL").fetchone()[0]:
        raise RegistryError("源码基线不能伪造已绑定包摘要")
    native = connection.execute("SELECT source,adapter FROM plugin WHERE plugin_id='dcp.acoustic_tl'").fetchone()
    if native != ("builtin", ""):
        raise RegistryError("内置声场插件的静态身份缺失")


def generate(schema_path, data_path, output_path):
    schema_sql = Path(schema_path).read_text(encoding="utf-8")
    data_sql = Path(data_path).read_text(encoding="utf-8")
    output = Path(output_path).absolute()
    output.parent.mkdir(parents=True, exist_ok=True)
    descriptor, temporary = tempfile.mkstemp(prefix=".plugin_db_v6_", suffix=".tmp", dir=output.parent)
    os.close(descriptor)
    try:
        with sqlite3.connect(temporary) as connection:
            connection.execute("PRAGMA foreign_keys=ON")
            connection.executescript(schema_sql)
            connection.executescript(data_sql)
            validate_registry(connection)
            validate_baseline(connection, schema_path)
        fsync_file(temporary)
        os.replace(temporary, output)
        fsync_directory(output.parent)
    finally:
        if os.path.exists(temporary):
            os.remove(temporary)


def main():
    parser = argparse.ArgumentParser(description="生成 DCP 静态插件目录 Schema v6")
    parser.add_argument("--schema", required=True)
    parser.add_argument("--data", required=True)
    parser.add_argument("--output", required=True)
    args = parser.parse_args()
    try:
        generate(args.schema, args.data, args.output)
    except (OSError, sqlite3.Error, RegistryError, ValueError, KeyError) as error:
        print(f"错误: plugin.db 生成失败: {error}", file=sys.stderr)
        return 1
    print(f"plugin.db Schema v6 生成成功: {args.output}；13 个 Model 映射，实际包摘要待显式绑定")
    return 0


if __name__ == "__main__":
    sys.exit(main())
