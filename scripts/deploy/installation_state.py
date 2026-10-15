#!/usr/bin/env python3
"""安装意图与全量包身份；不把运行状态或静态插件登记当作管理状态。"""

import json
from pathlib import Path
import re
import tempfile


STATE_FILE = ".dcp-installation.json"
COMPONENTS = {"platform", "acoustic", "model"}


def _validate(state):
    identity = state.get("bundle_id")
    if identity is not None and (not isinstance(identity, str) or re.fullmatch(r"[0-9a-f]{64}", identity) is None):
        raise ValueError("安装状态的全量包摘要非法")
    components = state.get("bundle_components")
    if not isinstance(components, dict) or any(name not in COMPONENTS or not isinstance(value, str)
        or re.fullmatch(r"[0-9a-f]{64}", value) is None for name, value in components.items()):
        raise ValueError("安装状态的组件摘要非法")
    if identity is not None and set(components) != COMPONENTS:
        raise ValueError("已安装全量包必须保留三个组件的来源摘要")
    if state.get("service_manager") not in {"systemd", "manual"}:
        raise ValueError("安装状态的服务管理方式非法")
    enabled = state.get("enabled_instances")
    if not isinstance(enabled, list) or len(set(enabled)) != len(enabled) or any(not isinstance(name, str)
        or re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9._-]{0,127}", name) is None for name in enabled):
        raise ValueError("安装状态的启用实例清单非法")
    removed = state.get("removed_components")
    if not isinstance(removed, list) or len(set(removed)) != len(removed) or any(name not in COMPONENTS for name in removed):
        raise ValueError("安装状态的卸载组件清单非法")


def load_state(prefix):
    path = Path(prefix) / STATE_FILE
    if path.is_symlink():
        raise ValueError("安装状态不能是符号链接")
    if not path.exists():
        return {"bundle_id": None, "bundle_components": {}, "service_manager": "manual",
                "enabled_instances": [], "removed_components": []}
    if not path.is_file() or path.stat().st_size > 1024 * 1024:
        raise ValueError("安装状态不是有界普通文件")
    state = json.loads(path.read_text(encoding="utf-8"))
    if not isinstance(state, dict):
        raise ValueError("安装状态必须是对象")
    _validate(state)
    return state


def save_state(prefix, state):
    _validate(state)
    path = Path(prefix) / STATE_FILE
    if path.is_symlink():
        raise ValueError("安装状态不能是符号链接")
    path.parent.mkdir(parents=True, exist_ok=True)
    temporary = None
    try:
        with tempfile.NamedTemporaryFile(mode="w", encoding="utf-8", prefix=".dcp-state-",
                                         dir=path.parent, delete=False) as stream:
            temporary = Path(stream.name)
            json.dump(state, stream, ensure_ascii=False, indent=2)
            stream.write("\n")
        temporary.replace(path)
    finally:
        if temporary is not None:
            temporary.unlink(missing_ok=True)
