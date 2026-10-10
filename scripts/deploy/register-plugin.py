#!/usr/bin/env python3
"""将经过核对的包身份/版本/摘要写入静态目录，拒绝覆盖相同版本的不同内容。"""

import argparse
from contextlib import closing
import json
from pathlib import Path
import sqlite3
import sys

from plugin_registry import RegistryError, register_release, validate_registry


def main():
    parser = argparse.ArgumentParser(description="显式登记插件包到 Schema v7 静态目录")
    parser.add_argument("--database", required=True)
    parser.add_argument("--descriptor", required=True, help="实际包检查输出的 JSON 描述")
    args = parser.parse_args()
    try:
        path = Path(args.descriptor)
        if path.stat().st_size > 1024 * 1024:
            raise RegistryError("包登记描述超过 1 MiB")
        descriptor = json.loads(path.read_text(encoding="utf-8"))
        uri = Path(args.database).resolve().as_uri() + "?mode=rw"
        with closing(sqlite3.connect(uri, uri=True)) as connection, connection:
            connection.execute("PRAGMA foreign_keys=ON")
            connection.execute("BEGIN IMMEDIATE")
            validate_registry(connection)
            changed = register_release(connection, descriptor)
            if changed:
                connection.commit()
            else:
                connection.rollback()
    except (OSError, sqlite3.Error, RegistryError, ValueError, TypeError) as error:
        print(f"错误: 插件包登记失败: {error}", file=sys.stderr)
        return 1
    print("插件包登记完成" if changed else "插件包已经登记，内容一致")
    return 0


if __name__ == "__main__":
    sys.exit(main())
