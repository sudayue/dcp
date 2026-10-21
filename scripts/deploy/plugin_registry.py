"""Schema v12 静态目录的值校验、预置 SQL 导入与身份登记。"""
import argparse
from contextlib import closing
import json
import os
from pathlib import Path
import re
import sqlite3
import uuid
import sys
import tempfile

CURRENT_SCHEMA_VERSION = 12

class RegistryError(RuntimeError):
    """目录格式、组合身份或稳定包匹配信息冲突。"""

def valid_id(value):
    return isinstance(value, str) and re.fullmatch(r"[a-z][a-z0-9._-]{0,127}", value) is not None

def valid_text(value, maximum=512):
    return (isinstance(value, str) and 0 < len(value.encode("utf-8")) <= maximum
            and value == value.strip() and all(ord(c) >= 32 and ord(c) != 127 for c in value))

def valid_display_name(value):
    """展示名是可选元数据，仅限制字符串类型和 UTF-8 字节数。"""
    return isinstance(value, str) and len(value.encode("utf-8")) <= 512

def model_identity(function_type, model_id):
    if not isinstance(function_type, str) or isinstance(model_id, bool):
        raise RegistryError("Model 组合字段类型非法")
    function_type = function_type.lower()
    text = str(model_id)
    if not valid_id(function_type) or re.fullmatch(r"[0-9]{1,128}", text) is None or not int(text):
        raise RegistryError("Model 类型或正十进制 ID 非法")
    model_id = str(int(text))
    plugin_id = f"model.{function_type}.{model_id}"
    if not valid_id(plugin_id):
        raise RegistryError("Model 组合身份超过长度限制")
    return plugin_id, function_type, model_id

def validate_plugin(row):
    plugin_id, display_name, adapter, function_type, model_id, external_name = row
    if (not valid_id(plugin_id) or not valid_display_name(display_name)
            or not isinstance(adapter, str) or (adapter and not valid_id(adapter))):
        raise RegistryError("插件标识、展示名或加载适配器非法")
    if adapter == "model":
        expected = model_identity(function_type, model_id)
        if (plugin_id, function_type, model_id) != expected:
            raise RegistryError("Model 身份与规范组合字段不一致")
        if not valid_text(external_name):
            raise RegistryError("Model 稳定包匹配名非法")
    elif function_type is not None or model_id is not None or external_name is not None:
        raise RegistryError("非 Model 身份不能携带 Model 组合字段或包匹配名")


def expect_constraint_failure(connection, sql, parameters):
    connection.execute("SAVEPOINT registry_constraint_probe")
    try:
        try:
            connection.execute(sql, parameters)
        except sqlite3.IntegrityError:
            return
        raise RegistryError("Schema v12 数据约束未生效")
    finally:
        connection.execute("ROLLBACK TO registry_constraint_probe")
        connection.execute("RELEASE registry_constraint_probe")

def validate_constraints(connection):
    probe = "dcp.constraint_probe_" + uuid.uuid4().hex
    insert_plugin = ("INSERT INTO plugin(plugin_id,display_name,adapter,function_type,model_id,external_name) "
                     "VALUES(?,?,?,?,?,?)")
    invalid_plugins = [
        ("Upper", "模型", "", None, None, None), (probe, "中" * 171, "", None, None, None),
        (probe, sqlite3.Binary(b"name"), "", None, None, None),
        (probe, "模型", "model", None, None, "包"), (probe, "模型", "", "type", "1", None),
        (probe, "模型", "", None, None, "包"),
    ]
    for row in invalid_plugins:
        expect_constraint_failure(connection, insert_plugin, row)
    probe_type = "constraint_probe_" + uuid.uuid4().hex
    for name in (None, "", " 包 ", "含\0字符", "含\n换行", "含\x7f字符", "中" * 171, sqlite3.Binary(b"name")):
        row = ("model." + probe_type + ".1", "模型", "model", probe_type, "1", name)
        expect_constraint_failure(connection, insert_plugin, row)
    connection.execute("SAVEPOINT registry_display_probe")
    try:
        for display_name in ("", " ", "含\0控制\n\r\x1b字符", "中" * 170 + "ab"):
            connection.execute(insert_plugin, (probe, display_name, "", None, None, None))
            connection.execute("DELETE FROM plugin WHERE plugin_id=?", (probe,))
    finally:
        connection.execute("ROLLBACK TO registry_display_probe")
        connection.execute("RELEASE registry_display_probe")

def validate_registry(connection):
    connection.execute("PRAGMA foreign_keys=ON")
    version = connection.execute("PRAGMA user_version").fetchone()[0]
    if version != CURRENT_SCHEMA_VERSION:
        raise RegistryError(f"user_version={version}，期望 {CURRENT_SCHEMA_VERSION}")
    tables = {row[0] for row in connection.execute("SELECT name FROM sqlite_master WHERE type='table' AND name NOT LIKE 'sqlite_%'")}
    if tables != {"plugin"}:
        raise RegistryError("静态目录表集合不匹配")
    expected = {
        "plugin": (("plugin_id", "TEXT", 1, 1), ("display_name", "TEXT", 1, 0), ("adapter", "TEXT", 1, 0),
                   ("function_type", "TEXT", 0, 0), ("model_id", "TEXT", 0, 0), ("external_name", "TEXT", 0, 0))
    }
    for table, columns in expected.items():
        actual = tuple((r[1], r[2].upper(), r[3], r[5]) for r in connection.execute(f"PRAGMA table_info({table})"))
        if actual != columns:
            raise RegistryError(f"Schema v12 {table} 列合同不匹配")
    if connection.execute("PRAGMA integrity_check").fetchone()[0] != "ok" or connection.execute("PRAGMA foreign_key_check").fetchall():
        raise RegistryError("静态目录完整性或外键检查失败")
    for row in connection.execute("SELECT plugin_id,display_name,adapter,function_type,model_id,external_name FROM plugin"):
        validate_plugin(row)
    validate_constraints(connection)

def import_catalog(connection, catalog_path):
    """在调用方事务内执行预置目录 SQL，任何失败均回滚本次目录导入。"""
    catalog_sql = Path(catalog_path).read_text(encoding="utf-8")
    connection.execute("SAVEPOINT catalog_import")
    try:
        # executescript 会先提交现有事务；逐条执行才能保留安装器的整体回滚边界。
        statement = ""
        for line in catalog_sql.splitlines(keepends=True):
            statement += line
            if sqlite3.complete_statement(statement):
                connection.execute(statement)
                statement = ""
        if statement.strip():
            raise RegistryError("预置目录 SQL 存在未结束的语句")
        connection.execute("RELEASE catalog_import")
    except Exception:
        connection.execute("ROLLBACK TO catalog_import")
        connection.execute("RELEASE catalog_import")
        raise


def register_identity(connection, descriptor):
    """确认现有 Model 身份或登记其它实现；版本等包运行信息不参与静态身份校验。"""
    if not isinstance(descriptor, dict) or not {"plugin_id", "adapter"} <= descriptor.keys():
        raise RegistryError("登记描述缺少身份字段")
    if "source" in descriptor or "external_version" in descriptor:
        raise RegistryError("登记描述包含废弃 source 或 external_version 字段")
    display_name = descriptor.get("display_name", "")
    if not valid_display_name(display_name):
        raise RegistryError("登记展示名非法")
    identity = descriptor["plugin_id"]
    adapter = descriptor["adapter"]
    external_name = descriptor.get("external_name")
    existing = connection.execute(
        "SELECT plugin_id,display_name,adapter,function_type,model_id,external_name FROM plugin WHERE plugin_id=?",
        (identity,)).fetchone()
    if adapter == "model":
        if existing is None or existing[2] != "model":
            raise RegistryError("Model 必须先从权威目录导入组合身份")
        _, _, _, function_type, model_id, existing_name = existing
        if not valid_text(external_name) or external_name != existing_name:
            raise RegistryError("Model 稳定包匹配名与已有身份不一致，不能覆盖")
        if "function_type" in descriptor or "model_id" in descriptor:
            actual = model_identity(descriptor.get("function_type"), descriptor.get("model_id"))
            if actual != (identity, function_type, model_id):
                raise RegistryError("Model 包组合信息与目录身份不一致")
        matches = connection.execute("SELECT plugin_id FROM plugin WHERE adapter='model' "
                                     "AND function_type=? AND external_name=?", (function_type, external_name)).fetchall()
        if matches != [(identity,)]:
            raise RegistryError("Model 类型与包匹配名对应多个身份，不能确认身份")
        plugin = existing
    else:
        plugin = (identity, display_name, adapter, None, None, external_name)
    validate_plugin(plugin)
    if existing is None:
        connection.execute(
            "INSERT INTO plugin(plugin_id,display_name,adapter,function_type,model_id,external_name) VALUES(?,?,?,?,?,?)", plugin)
        return True
    if existing[2:] != plugin[2:]:
        raise RegistryError("已有逻辑身份及加载方式不能覆盖")
    return False


def fsync_file(path):
    with open(path, "rb") as stream:
        os.fsync(stream.fileno())


def fsync_directory(path):
    descriptor = os.open(path, os.O_RDONLY)
    try:
        os.fsync(descriptor)
    finally:
        os.close(descriptor)


def generate(schema_path, catalog_path, output_path, manifests=()):
    schema_sql = Path(schema_path).read_text(encoding="utf-8")
    output = Path(output_path).absolute()
    if output.is_symlink() or (output.exists() and not output.is_file()):
        raise RegistryError("输出静态库必须为普通文件")
    output.parent.mkdir(parents=True, exist_ok=True)
    descriptor, temporary = tempfile.mkstemp(prefix=".plugin_db_v12_", suffix=".tmp", dir=output.parent)
    os.close(descriptor)
    try:
        with closing(sqlite3.connect(temporary)) as connection, connection:
            connection.execute("PRAGMA foreign_keys=ON")
            if output.exists():
                with closing(sqlite3.connect(output.as_uri() + "?mode=ro", uri=True)) as source:
                    source.backup(connection)
                validate_registry(connection)
            else:
                connection.executescript(schema_sql)
            import_catalog(connection, catalog_path)
            for manifest in manifests:
                document = json.loads(Path(manifest).read_text(encoding="utf-8"))
                register_identity(connection, document.get("registration", document))
            validate_registry(connection)
        fsync_file(temporary)
        os.replace(temporary, output)
        fsync_directory(output.parent)
    finally:
        if os.path.exists(temporary):
            os.remove(temporary)

def register(database, descriptor_path):
    """只修改现存目录，确认或登记稳定身份；包版本不参与静态目录登记。"""
    path = Path(descriptor_path)
    if path.stat().st_size > 1024 * 1024:
        raise RegistryError("包登记描述超过 1 MiB")
    descriptor = json.loads(path.read_text(encoding="utf-8"))
    uri = Path(database).resolve().as_uri() + "?mode=rw"
    with closing(sqlite3.connect(uri, uri=True)) as connection, connection:
        connection.execute("PRAGMA foreign_keys=ON")
        connection.execute("BEGIN IMMEDIATE")
        validate_registry(connection)
        changed = register_identity(connection, descriptor)
        if changed:
            connection.commit()
        else:
            connection.rollback()
    return changed


def main():
    parser = argparse.ArgumentParser(description="生成或显式登记 DCP Schema v12 静态目录")
    commands = parser.add_subparsers(dest="action", required=True)
    generation = commands.add_parser("generate", help="原子生成目录并保留已有身份")
    generation.add_argument("--schema", required=True)
    generation.add_argument("--catalog", required=True, help="预置身份目录 SQL")
    generation.add_argument("--manifest", action="append", default=[])
    generation.add_argument("--output", required=True)
    registration = commands.add_parser("register", help="根据实际包描述确认或登记稳定身份")
    registration.add_argument("--database", required=True)
    registration.add_argument("--descriptor", required=True)
    args = parser.parse_args()
    try:
        if args.action == "generate":
            generate(args.schema, args.catalog, args.output, args.manifest)
            print(f"plugin.db Schema v12 生成成功: {args.output}；权威目录身份已导入，不维护版本准入")
        else:
            changed = register(args.database, args.descriptor)
            print("插件身份登记完成" if changed else "插件身份已经登记，元数据一致")
    except (OSError, sqlite3.Error, RegistryError, ValueError, KeyError, TypeError) as error:
        print(f"错误: plugin.db {args.action} 失败: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
