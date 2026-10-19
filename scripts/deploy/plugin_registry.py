"""Schema v10 静态目录的值校验、权威 JSON 导入与发布登记。"""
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

CURRENT_SCHEMA_VERSION = 10

class RegistryError(RuntimeError):
    """目录格式、组合身份或发布元数据冲突。"""

def valid_id(value):
    return isinstance(value, str) and re.fullmatch(r"[a-z][a-z0-9._-]{0,127}", value) is not None

def valid_text(value, maximum=512):
    return (isinstance(value, str) and 0 < len(value.encode("utf-8")) <= maximum
            and value == value.strip() and all(ord(c) >= 32 and ord(c) != 127 for c in value))

def valid_display_name(value):
    """展示名是可选元数据，仅限制字符串类型和 UTF-8 字节数。"""
    return isinstance(value, str) and len(value.encode("utf-8")) <= 512

def valid_version(value):
    if not isinstance(value, str) or not 0 < len(value) <= 128:
        return False
    version_pattern = (r"[Vv]?(?:0|[1-9][0-9]*)(?:\.(?:0|[1-9][0-9]*)){0,2}"
                       r"(?:-([0-9A-Za-z-]+(?:\.[0-9A-Za-z-]+)*))?"
                       r"(?:\+([0-9A-Za-z-]+(?:\.[0-9A-Za-z-]+)*))?")
    version_match = re.fullmatch(version_pattern, value)
    if version_match is None:
        return False
    prerelease = value.split("+", 1)[0].partition("-")[2]
    return all(not part.isdigit() or len(part) == 1 or part[0] != "0" for part in prerelease.split("."))

def normalize_version(value):
    if not valid_version(value):
        raise RegistryError("发布版本非法")
    return value[1:] if value.startswith(("V", "v")) else value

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
    plugin_id, display_name, adapter, function_type, model_id = row
    if not valid_id(plugin_id) or not valid_display_name(display_name) or (adapter and not valid_id(adapter)):
        raise RegistryError("插件标识、展示名或加载适配器非法")
    if adapter == "model":
        expected = model_identity(function_type, model_id)
        if (plugin_id, function_type, model_id) != expected:
            raise RegistryError("Model 身份与规范组合字段不一致")
    elif function_type is not None or model_id is not None:
        raise RegistryError("非 Model 身份不能携带 Model 组合字段")

def validate_release(row):
    plugin_id, version, name, external_version = row
    if not valid_id(plugin_id) or not valid_version(version):
        raise RegistryError("插件发布身份非法")
    if (name is None) != (external_version is None):
        raise RegistryError("外部名称及版本必须同时给出")
    if name is not None and (not valid_text(name) or not valid_version(external_version)):
        raise RegistryError("外部包元数据非法")

def expect_constraint_failure(connection, sql, parameters):
    connection.execute("SAVEPOINT registry_constraint_probe")
    try:
        try:
            connection.execute(sql, parameters)
        except sqlite3.IntegrityError:
            return
        raise RegistryError("Schema v10 数据约束未生效")
    finally:
        connection.execute("ROLLBACK TO registry_constraint_probe")
        connection.execute("RELEASE registry_constraint_probe")

def validate_constraints(connection):
    probe = "dcp.constraint_probe_" + uuid.uuid4().hex
    insert_plugin = "INSERT INTO plugin(plugin_id,display_name,adapter,function_type,model_id) VALUES(?,?,?,?,?)"
    for row in [("Upper", "模型", "", None, None), (probe, "中" * 171, "", None, None),
                (probe, sqlite3.Binary(b"name"), "", None, None),
                (probe, "模型", "model", None, None), (probe, "模型", "", "type", "1")]:
        expect_constraint_failure(connection, insert_plugin, row)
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
            expect_constraint_failure(connection, insert_release, row)
        row = (probe, "1.0", None, None)
        connection.execute(insert_release, row)
        expect_constraint_failure(connection, insert_release, row)
        connection.execute("DELETE FROM plugin WHERE plugin_id=?", (probe,))
        if connection.execute("SELECT count(*) FROM plugin_release WHERE plugin_id=?", (probe,)).fetchone()[0]:
            raise RegistryError("发布外键级联约束未生效")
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
            raise RegistryError(f"Schema v10 {table} 列合同不匹配")
    if connection.execute("PRAGMA integrity_check").fetchone()[0] != "ok" or connection.execute("PRAGMA foreign_key_check").fetchall():
        raise RegistryError("静态目录完整性或外键检查失败")
    for row in connection.execute("SELECT plugin_id,display_name,adapter,function_type,model_id FROM plugin"):
        validate_plugin(row)
    for row in connection.execute("SELECT plugin_id,version,external_name,external_version FROM plugin_release"):
        validate_release(row)
    for adapter, name in connection.execute("SELECT p.adapter,r.external_name FROM plugin p JOIN plugin_release r USING(plugin_id)"):
        if (adapter == "model") != (name is not None):
            raise RegistryError("加载适配器与外部包元数据不一致")
    validate_constraints(connection)

def catalog_paths(manifest):
    manifest = Path(manifest)
    document = json.loads(manifest.read_text(encoding="utf-8"))
    names = document.get("catalogs")
    if not isinstance(names, list) or not names or len(names) != len(set(names)):
        raise RegistryError("权威目录清单必须非空且没有重复文件")
    result = []
    for name in names:
        if not isinstance(name, str) or Path(name).name != name or name in {".", ".."}:
            raise RegistryError("目录清单只接受同目录的显式文件名")
        result.append(manifest.parent / name)
    return result

def import_catalogs(connection, paths):
    records = []
    seen = set()
    for path in paths:
        models = json.loads(Path(path).read_text(encoding="utf-8")).get("models")
        if not isinstance(models, list):
            raise RegistryError("权威目录缺少 models 数组")
        for value in models:
            identity, function_type, model_id = model_identity(value["function_type"], value["id"])
            if identity in seen:
                raise RegistryError(f"权威目录归一化后组合键冲突：{identity}")
            seen.add(identity)
            plugin = (identity, value["name"], "model", function_type, model_id)
            version = normalize_version(value["model_version"])
            release = (identity, version, value["name"], version)
            validate_plugin(plugin)
            validate_release(release)
            records.append((plugin, release))
    connection.execute("SAVEPOINT catalog_import")
    try:
        for plugin, release in records:
            plugin_id, _, requested_adapter, requested_function_type, requested_model_id = plugin
            existing = connection.execute(
                "SELECT plugin_id,display_name,adapter,function_type,model_id FROM plugin WHERE plugin_id=?",
                (plugin_id,)).fetchone()
            if existing:
                _, _, existing_adapter, existing_function_type, existing_model_id = existing
                existing_loading_identity = (existing_adapter, existing_function_type, existing_model_id)
                requested_loading_identity = (requested_adapter, requested_function_type, requested_model_id)
                if existing_loading_identity != requested_loading_identity:
                    raise RegistryError("权威目录与已有逻辑身份组合冲突")
            connection.execute(
                "INSERT INTO plugin(plugin_id,display_name,adapter,function_type,model_id) VALUES(?,?,?,?,?) "
                "ON CONFLICT(plugin_id) DO UPDATE SET display_name=excluded.display_name", plugin)
            # 目录只补充缺失发布，已有发布元数据保持原样。
            connection.execute(
                "INSERT OR IGNORE INTO plugin_release(plugin_id,version,external_name,external_version) "
                "VALUES(?,?,?,?)", release)
        connection.execute("RELEASE catalog_import")
    except Exception:
        connection.execute("ROLLBACK TO catalog_import")
        connection.execute("RELEASE catalog_import")
        raise
    return len(records)

def register_release(connection, descriptor):
    if not isinstance(descriptor, dict) or "source" in descriptor or not {"plugin_id", "adapter", "version"} <= descriptor.keys():
        raise RegistryError("登记描述缺少身份字段或包含废弃 source")
    display_name = descriptor.get("display_name", "")
    if not valid_display_name(display_name):
        raise RegistryError("登记展示名非法")
    identity = descriptor["plugin_id"]
    adapter = descriptor["adapter"]
    existing = connection.execute(
        "SELECT plugin_id,display_name,adapter,function_type,model_id FROM plugin WHERE plugin_id=?",
        (identity,)).fetchone()
    if existing is not None:
        _, _, existing_adapter, existing_function_type, existing_model_id = existing
    if adapter == "model":
        if existing is None or existing_adapter != "model":
            raise RegistryError("Model 必须先从权威目录导入组合身份")
        plugin = existing
        if "function_type" in descriptor or "model_id" in descriptor:
            actual = model_identity(descriptor.get("function_type"), descriptor.get("model_id"))
            existing_model_identity = (identity, existing_function_type, existing_model_id)
            if actual != existing_model_identity:
                raise RegistryError("Model 包组合信息与选定目录身份不一致")
    else:
        plugin = (identity, display_name, adapter, None, None)
    release = (identity, normalize_version(descriptor["version"]),
               descriptor.get("external_name"), descriptor.get("external_version"))
    release_identity, release_version, external_name, external_version = release
    validate_plugin(plugin)
    validate_release(release)
    if (adapter == "model") != (external_name is not None):
        raise RegistryError("加载适配器与外部包元数据不一致")
    changed = False
    if existing is None:
        connection.execute(
            "INSERT INTO plugin(plugin_id,display_name,adapter,function_type,model_id) VALUES(?,?,?,?,?)", plugin)
        changed = True
    else:
        _, _, requested_adapter, requested_function_type, requested_model_id = plugin
        existing_loading_identity = (existing_adapter, existing_function_type, existing_model_id)
        requested_loading_identity = (requested_adapter, requested_function_type, requested_model_id)
        if existing_loading_identity != requested_loading_identity:
            raise RegistryError("已有逻辑身份及加载方式不能覆盖")
    previous = connection.execute(
        "SELECT plugin_id,version,external_name,external_version FROM plugin_release WHERE plugin_id=? AND version=?",
        (release_identity, release_version)).fetchone()
    if previous is None:
        connection.execute(
            "INSERT INTO plugin_release(plugin_id,version,external_name,external_version) VALUES(?,?,?,?)", release)
        return True
    _, _, previous_external_name, previous_external_version = previous
    existing_external_mapping = (previous_external_name, previous_external_version)
    requested_external_mapping = (external_name, external_version)
    if existing_external_mapping != requested_external_mapping:
        raise RegistryError("同一发布的外部包元数据不同，不能覆盖")
    return changed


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
    descriptor, temporary = tempfile.mkstemp(prefix=".plugin_db_v10_", suffix=".tmp", dir=output.parent)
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

def register(database, descriptor_path):
    """只修改现存目录，绑定实际包描述；相同发布的不同正文不得覆盖。"""
    path = Path(descriptor_path)
    if path.stat().st_size > 1024 * 1024:
        raise RegistryError("包登记描述超过 1 MiB")
    descriptor = json.loads(path.read_text(encoding="utf-8"))
    uri = Path(database).resolve().as_uri() + "?mode=rw"
    with closing(sqlite3.connect(uri, uri=True)) as connection, connection:
        connection.execute("PRAGMA foreign_keys=ON")
        connection.execute("BEGIN IMMEDIATE")
        validate_registry(connection)
        changed = register_release(connection, descriptor)
        if changed:
            connection.commit()
        else:
            connection.rollback()
    return changed


def main():
    parser = argparse.ArgumentParser(description="生成或显式登记 DCP Schema v10 静态目录")
    commands = parser.add_subparsers(dest="action", required=True)
    generation = commands.add_parser("generate", help="原子生成目录并保留已有发布")
    generation.add_argument("--schema", required=True)
    generation.add_argument("--catalog-manifest", required=True)
    generation.add_argument("--manifest", action="append", default=[])
    generation.add_argument("--output", required=True)
    registration = commands.add_parser("register", help="将实际包描述绑定到现有目录")
    registration.add_argument("--database", required=True)
    registration.add_argument("--descriptor", required=True)
    args = parser.parse_args()
    try:
        if args.action == "generate":
            generate(args.schema, args.catalog_manifest, args.output, args.manifest)
            print(f"plugin.db Schema v10 生成成功: {args.output}；权威目录身份已导入，发布按逻辑身份和版本登记")
        else:
            changed = register(args.database, args.descriptor)
            print("插件包登记完成" if changed else "插件包已经登记，元数据一致")
    except (OSError, sqlite3.Error, RegistryError, ValueError, KeyError, TypeError) as error:
        print(f"错误: plugin.db {args.action} 失败: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
