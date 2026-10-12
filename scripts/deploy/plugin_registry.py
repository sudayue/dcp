"""Schema v8 静态目录的值校验、权威 JSON 导入与摘要绑定。"""
import json
from pathlib import Path
import re
import sqlite3
import uuid

CURRENT_SCHEMA_VERSION = 8

class RegistryError(RuntimeError):
    """目录格式、组合身份、发布或包内容冲突。"""

def valid_id(value):
    return isinstance(value, str) and re.fullmatch(r"[a-z][a-z0-9._-]{0,127}", value) is not None

def valid_text(value, maximum=512):
    return (isinstance(value, str) and 0 < len(value.encode("utf-8")) <= maximum
            and value == value.strip() and all(ord(c) >= 32 and ord(c) != 127 for c in value))

def valid_version(value):
    return (isinstance(value, str) and 0 < len(value) <= 128
            and re.fullmatch(r"[Vv]?(?:0|[1-9][0-9]*)(?:\.(?:0|[1-9][0-9]*)){0,2}"
                             r"(?:-([0-9A-Za-z-]+(?:\.[0-9A-Za-z-]+)*))?"
                             r"(?:\+([0-9A-Za-z-]+(?:\.[0-9A-Za-z-]+)*))?", value) is not None
            and all(not part.isdigit() or len(part) == 1 or part[0] != "0"
                    for part in value.split("+", 1)[0].partition("-")[2].split(".")))

def normalize_version(value):
    if not valid_version(value):
        raise RegistryError("发布版本非法")
    return value[1:] if value.startswith(("V", "v")) else value

def valid_digest(value):
    return isinstance(value, str) and re.fullmatch(r"[0-9a-f]{64}", value) is not None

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
    if not valid_id(plugin_id) or not valid_text(display_name) or (adapter and not valid_id(adapter)):
        raise RegistryError("插件标识、展示名或加载适配器非法")
    if adapter == "model":
        expected = model_identity(function_type, model_id)
        if (plugin_id, function_type, model_id) != expected:
            raise RegistryError("Model 身份与规范组合字段不一致")
    elif function_type is not None or model_id is not None:
        raise RegistryError("非 Model 身份不能携带 Model 组合字段")

def validate_release(row):
    plugin_id, version, digest, name, external_version = row
    if not valid_id(plugin_id) or not valid_version(version):
        raise RegistryError("插件发布身份非法")
    if digest is not None and not valid_digest(digest):
        raise RegistryError("包摘要必须为 64 字符小写 SHA-256")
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
        raise RegistryError("Schema v8 数据约束未生效")
    finally:
        connection.execute("ROLLBACK TO registry_constraint_probe")
        connection.execute("RELEASE registry_constraint_probe")

def validate_constraints(connection):
    probe = "dcp.constraint_probe_" + uuid.uuid4().hex
    insert_plugin = "INSERT INTO plugin VALUES(?,?,?,?,?)"
    for row in [("Upper", "模型", "", None, None), (probe, "", "", None, None),
                (probe, "模型", "model", None, None), (probe, "模型", "", "type", "1")]:
        expect_constraint_failure(connection, insert_plugin, row)
    connection.execute("SAVEPOINT registry_release_probe")
    try:
        connection.execute(insert_plugin, (probe, "验证用插件", "", None, None))
        insert_release = "INSERT INTO plugin_release VALUES(?,?,?,?,?)"
        for row in [(probe, "", None, None, None), (probe, "1.0", "A" * 64, None, None),
                    (probe, "1.0", "a" * 63, None, None), (probe, "1.0", None, "模型", None),
                    (probe + "_absent", "1.0", None, None, None)]:
            expect_constraint_failure(connection, insert_release, row)
        row = (probe, "1.0", "a" * 64, None, None)
        connection.execute(insert_release, row)
        expect_constraint_failure(connection, insert_release, row)
        expect_constraint_failure(connection, "UPDATE plugin_release SET package_digest=? WHERE plugin_id=?", ("b" * 64, probe))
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
                           ("package_digest", "TEXT", 0, 0), ("external_name", "TEXT", 0, 0),
                           ("external_version", "TEXT", 0, 0))
    }
    for table, columns in expected.items():
        actual = tuple((r[1], r[2].upper(), r[3], r[5]) for r in connection.execute(f"PRAGMA table_info({table})"))
        if actual != columns:
            raise RegistryError(f"Schema v8 {table} 列合同不匹配")
    if connection.execute("PRAGMA integrity_check").fetchone()[0] != "ok" or connection.execute("PRAGMA foreign_key_check").fetchall():
        raise RegistryError("静态目录完整性或外键检查失败")
    for row in connection.execute("SELECT * FROM plugin"):
        validate_plugin(row)
    for row in connection.execute("SELECT * FROM plugin_release"):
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
            release = (identity, version, None, value["name"], version)
            validate_plugin(plugin)
            validate_release(release)
            records.append((plugin, release))
    connection.execute("SAVEPOINT catalog_import")
    try:
        for plugin, release in records:
            existing = connection.execute("SELECT * FROM plugin WHERE plugin_id=?", (plugin[0],)).fetchone()
            if existing and existing[2:] != plugin[2:]:
                raise RegistryError("权威目录与已有逻辑身份组合冲突")
            connection.execute("INSERT INTO plugin VALUES(?,?,?,?,?) ON CONFLICT(plugin_id) DO UPDATE SET display_name=excluded.display_name", plugin)
            # 目录只建立未绑定发布；已取得包内容的发布及摘要保持原样。
            connection.execute("INSERT OR IGNORE INTO plugin_release VALUES(?,?,?,?,?)", release)
        connection.execute("RELEASE catalog_import")
    except Exception:
        connection.execute("ROLLBACK TO catalog_import")
        connection.execute("RELEASE catalog_import")
        raise
    return len(records)

def register_release(connection, descriptor):
    if not isinstance(descriptor, dict) or "source" in descriptor or not {"plugin_id", "display_name", "adapter", "version", "package_digest"} <= descriptor.keys():
        raise RegistryError("登记描述缺少身份字段或包含废弃 source")
    if not valid_text(descriptor["display_name"]):
        raise RegistryError("登记展示名非法")
    identity = descriptor["plugin_id"]
    adapter = descriptor["adapter"]
    existing = connection.execute("SELECT * FROM plugin WHERE plugin_id=?", (identity,)).fetchone()
    if adapter == "model":
        if existing is None or existing[2] != "model":
            raise RegistryError("Model 必须先从权威目录导入组合身份")
        plugin = existing
        if "function_type" in descriptor or "model_id" in descriptor:
            actual = model_identity(descriptor.get("function_type"), descriptor.get("model_id"))
            if actual != (existing[0], existing[3], existing[4]):
                raise RegistryError("Model 包组合信息与选定目录身份不一致")
    else:
        plugin = (identity, descriptor["display_name"], adapter, None, None)
    release = (identity, normalize_version(descriptor["version"]), descriptor["package_digest"],
               descriptor.get("external_name"), descriptor.get("external_version"))
    validate_plugin(plugin)
    validate_release(release)
    if release[2] is None:
        raise RegistryError("显式包登记必须提供实际摘要")
    if (adapter == "model") != (release[3] is not None):
        raise RegistryError("加载适配器与外部包元数据不一致")
    changed = False
    if existing is None:
        connection.execute("INSERT INTO plugin VALUES(?,?,?,?,?)", plugin)
        changed = True
    elif existing[2:] != plugin[2:]:
        raise RegistryError("已有逻辑身份及加载方式不能覆盖")
    previous = connection.execute("SELECT * FROM plugin_release WHERE plugin_id=? AND version=?", release[:2]).fetchone()
    if previous is None:
        connection.execute("INSERT INTO plugin_release VALUES(?,?,?,?,?)", release)
        return True
    if previous[2] is not None:
        if previous[2:] != release[2:]:
            raise RegistryError("同一发布的已绑定摘要或包元数据不同，不能覆盖")
        return changed
    connection.execute("UPDATE plugin_release SET package_digest=?,external_name=?,external_version=? WHERE plugin_id=? AND version=?", (*release[2:], *release[:2]))
    return True
