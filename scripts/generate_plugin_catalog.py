#!/usr/bin/env python3
"""开发时从显式权威目录生成预置 SQL；部署只使用已提交的 SQL。"""
import argparse
import json
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent / "deploy"))
from plugin_registry import RegistryError, model_identity, normalize_version, validate_plugin, validate_release

ROOT = Path(__file__).resolve().parents[1]


def catalog_paths(manifest):
    manifest = Path(manifest)
    document = json.loads(manifest.read_text(encoding="utf-8"))
    names = document.get("catalogs")
    if not isinstance(names, list) or not names:
        raise RegistryError("权威目录清单必须非空且没有重复文件")
    if any(not isinstance(name, str) or Path(name).name != name or name in {".", ".."} for name in names):
        raise RegistryError("目录清单只接受同目录的显式文件名")
    if len(names) != len(set(names)):
        raise RegistryError("权威目录清单必须非空且没有重复文件")
    return [manifest.parent / name for name in names]


def sql_text(value):
    return "'" + value.replace("'", "''") + "'"


def generate_catalog(manifest):
    records = []
    seen = set()
    for path in catalog_paths(manifest):
        models = json.loads(path.read_text(encoding="utf-8")).get("models")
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
    lines = [
        "-- DCP Schema v10 预置插件目录；由 scripts/generate_plugin_catalog.py 生成。",
        "-- 修改权威 JSON 后重新生成并提交；部署不读取 JSON。",
        "-- 调用方负责事务；只更新展示名、补充缺失发布，不覆盖已登记发布。",
        "CREATE TEMP TRIGGER dcp_catalog_identity_guard",
        "BEFORE INSERT ON main.plugin",
        "WHEN EXISTS (SELECT 1 FROM plugin WHERE plugin_id = NEW.plugin_id",
        "    AND (adapter IS NOT NEW.adapter OR function_type IS NOT NEW.function_type",
        "        OR model_id IS NOT NEW.model_id))",
        "BEGIN",
        "    SELECT RAISE(ABORT, '权威目录与已有逻辑身份组合冲突');",
        "END;",
        "",
    ]
    for plugin, release in records:
        lines.extend([
            "INSERT INTO plugin(plugin_id,display_name,adapter,function_type,model_id)",
            "VALUES(" + ",".join(map(sql_text, plugin)) + ")",
            "ON CONFLICT(plugin_id) DO UPDATE SET display_name=excluded.display_name;",
            "INSERT OR IGNORE INTO plugin_release(plugin_id,version,external_name,external_version)",
            "VALUES(" + ",".join(map(sql_text, release)) + ");",
            "",
        ])
    lines.append("DROP TRIGGER dcp_catalog_identity_guard;")
    return "\n".join(lines) + "\n"


def main():
    parser = argparse.ArgumentParser(description="生成或核对版本管理的预置插件目录 SQL")
    parser.add_argument("--manifest", type=Path, default=ROOT / "config/plugin_catalogs.json")
    parser.add_argument("--output", type=Path, default=ROOT / "resources/db/plugin_catalog.sql")
    parser.add_argument("--check", action="store_true", help="只核对 SQL 与目录源一致，不写文件")
    args = parser.parse_args()
    try:
        sql = generate_catalog(args.manifest)
        if args.check:
            if args.output.read_text(encoding="utf-8") != sql:
                raise RegistryError("预置目录 SQL 与权威 JSON 不一致，请重新生成并提交")
            print("预置目录 SQL 与权威 JSON 一致")
        else:
            args.output.write_text(sql, encoding="utf-8")
            print(f"预置目录 SQL 已生成：{args.output}")
    except (OSError, RegistryError, ValueError, KeyError, TypeError) as error:
        print(f"错误：{error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
