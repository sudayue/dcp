#!/usr/bin/env python3
"""由权威 JSON 与组件清单 生成并严格校验 DCP plugin.db Schema v8。"""

import argparse
import json
import os
from pathlib import Path
import sqlite3
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "deploy"))
from plugin_registry import RegistryError, validate_registry, catalog_paths, import_catalogs, register_release


def fsync_file(path):
    with open(path, "rb") as stream:
        os.fsync(stream.fileno())


def fsync_directory(path):
    descriptor = os.open(path, os.O_RDONLY)
    try:
        os.fsync(descriptor)
    finally:
        os.close(descriptor)


def generate(schema_path, catalog_manifest, output_path, manifests=()):
    schema_sql = Path(schema_path).read_text(encoding="utf-8")
    output = Path(output_path).absolute()
    if output.is_symlink() or (output.exists() and not output.is_file()):
        raise RegistryError("输出静态库必须为普通文件")
    output.parent.mkdir(parents=True, exist_ok=True)
    descriptor, temporary = tempfile.mkstemp(prefix=".plugin_db_v8_", suffix=".tmp", dir=output.parent)
    os.close(descriptor)
    try:
        with sqlite3.connect(temporary) as connection:
            connection.execute("PRAGMA foreign_keys=ON")
            if output.exists():
                with sqlite3.connect(output.as_uri() + "?mode=ro", uri=True) as source:
                    source.backup(connection)
                validate_registry(connection)
            else:
                connection.executescript(schema_sql)
            import_catalogs(connection, catalog_paths(catalog_manifest))
            for manifest in manifests:
                document = json.loads(Path(manifest).read_text(encoding="utf-8"))
                register_release(connection, document.get("registration", document))
            validate_registry(connection)
        fsync_file(temporary)
        os.replace(temporary, output)
        fsync_directory(output.parent)
    finally:
        if os.path.exists(temporary):
            os.remove(temporary)


def main():
    parser = argparse.ArgumentParser(description="生成 DCP 静态插件目录 Schema v8")
    parser.add_argument("--schema", required=True)
    parser.add_argument("--catalog-manifest", required=True)
    parser.add_argument("--manifest", action="append", default=[])
    parser.add_argument("--output", required=True)
    args = parser.parse_args()
    try:
        generate(args.schema, args.catalog_manifest, args.output, args.manifest)
    except (OSError, sqlite3.Error, RegistryError, ValueError, KeyError, TypeError) as error:
        print(f"错误: plugin.db 生成失败: {error}", file=sys.stderr)
        return 1
    print(f"plugin.db Schema v8 生成成功: {args.output}；权威目录身份已导入，实际包摘要由组件/包显式绑定")
    return 0


if __name__ == "__main__":
    sys.exit(main())
