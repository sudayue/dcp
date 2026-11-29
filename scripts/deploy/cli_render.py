#!/usr/bin/env python3
"""dcpctl 终端表格与中文人类视图渲染；不修改原始 JSON 结果或发起业务写操作。"""

from dataclasses import dataclass
import errno
import json
import os
import shlex
import sys
from typing import Optional
import unicodedata

from deployment_state import process_releases


def cell_text(value):
    """单元格不含控制字符，避免名称、路径或错误破坏终端列布局。"""
    if value is None or value == "":
        return "-"
    text = str(value)
    return "".join(character if unicodedata.category(character) not in {"Cc", "Cs"}
                   else character.encode("unicode_escape").decode("ascii") for character in text)


def display_width(text):
    width = 0
    for character in text:
        if unicodedata.combining(character) or unicodedata.category(character) in {"Mn", "Me", "Cf"}:
            continue
        if unicodedata.east_asian_width(character) in {"W", "F"}:
            width += 2
        else:
            width += 1
    return width


def render_table(headers, rows, numeric=()):
    """按显示宽度排版；身份完整保留，文本左对齐，数字右对齐，列间固定两空格。"""
    values = [[cell_text(value) for value in row] for row in [headers, *rows]]
    widths = [max(display_width(row[column]) for row in values) for column in range(len(headers))]
    lines = []
    for row in values:
        cells = []
        for column, value in enumerate(row):
            padding = " " * (widths[column] - display_width(value))
            cells.append(padding + value if column in numeric else value + padding)
        lines.append("  ".join(cells).rstrip())
    return "\n".join(lines)


def phase_text(phase):
    labels = {"running": "运行中", "ready": "就绪", "stopped": "已停止", "starting": "启动中",
              "stopping": "停止中", "degraded": "降级运行", "failed": "失败", "paused": "暂停",
              "blocked": "受阻", "unavailable": "不可用", "configuration_error": "配置错误",
              "not_installed": "未安装", "unknown": "未知"}
    if phase is None:
        return "未知"
    return labels.get(phase, "未知（" + cell_text(phase) + "）")


def yes_no(value):
    if value is None:
        return "未知"
    return "是" if value else "否"


@dataclass(frozen=True)
class InstanceDisplayRow:
    """人类视图的来源事实；attributes 保留原有稀疏字段，不补造未知属性。"""

    instance_name: str
    kind: Optional[str]
    attributes: dict

    @classmethod
    def from_attributes(cls, value, *, kind=None):
        attributes = {key: item for key, item in value.items() if key not in {"instance_name", "kind"}}
        return cls(instance_name=value["instance_name"], kind=value.get("kind", kind),
                   attributes=attributes)


def display_instances(arguments, result):
    """只构造人类视图，不修改 JSON 原结果；离线运行事实来自 PID 身份检查。"""
    action = arguments.action
    operation = getattr(arguments, "operation", None)
    process_query = action == "status" or (action in {"start", "stop", "restart"}
                                           and arguments.kind == "plugins")
    if not process_query and (action, operation) not in {("plugin", "list"), ("watchdog", "status")}:
        return []
    plugins = result.get("plugins", {}) if action == "status" else {}
    if action == "plugin":
        plugins = result
    runtime = result.get("watchdog", {}) if action == "status" else result
    rows = {}
    for item in plugins.get("instances", []):
        attributes = {**item, "kind": "plugin"}
        rows[item["instance_name"]] = InstanceDisplayRow.from_attributes(attributes, kind="plugin")
    for item in runtime.get("children", []):
        name = item["instance_name"]
        previous = rows.get(name)
        attributes = {**(previous.attributes if previous is not None else {}), **item}
        previous_kind = previous.kind if previous is not None else None
        rows[name] = InstanceDisplayRow.from_attributes(attributes, kind=previous_kind)
    for item in result.get("processes", []):
        name = item["instance_name"]
        previous = rows.get(name)
        attributes = {**(previous.attributes if previous is not None else {}), **item}
        attributes["process_status"] = item.get("status")
        if previous is None or previous.attributes.get("phase", "unknown") == "unknown":
            attributes["phase"] = item.get("status")
        process_kind = "platform" if name == "platform" else "plugin"
        # 离线 PID 可确定进程事实，不能提供监督器的启动额度。
        attributes["kind"] = process_kind
        rows[name] = InstanceDisplayRow.from_attributes(attributes)
    kind = getattr(arguments, "kind", "all")
    name = getattr(arguments, "name", None)
    selected = []
    for row in rows.values():
        if kind == "platform" and row.kind != "platform":
            continue
        if kind in {"plugin", "plugins"} and row.kind != "plugin":
            continue
        if kind == "plugin" and name != row.instance_name:
            continue
        selected.append(row)
    return sorted(selected, key=lambda row: (row.kind != "platform", row.instance_name))


def instance_phase(row):
    phase = phase_text(row.attributes.get("phase"))
    configuration = row.attributes.get("configuration_state")
    labels = {"modified": "配置已变更", "missing": "配置已删除", "unreadable": "配置不可读"}
    if configuration in labels:
        phase += "（" + labels[configuration] + "）"
    return phase


def instance_table(rows, details):
    values = []
    for row in rows:
        platform = row.kind == "platform"
        detail = details.get(row.instance_name, {})
        component = "platform" if platform else row.attributes.get("component", detail.get("component", "未知"))
        plugin_id = "-" if platform else detail.get("plugin_id", "未知")
        enabled = "-" if platform else yes_no(row.attributes.get("enabled"))
        values.append([row.instance_name, component, plugin_id, enabled, instance_phase(row),
                       row.attributes.get("pid")])
    if not values:
        return "实例：无符合条件的实例。"
    return render_table(["实例名", "组件", "插件 ID", "启用", "状态", "PID"], values, numeric=(5,))


def local_registrations(rows, details, projection, role):
    """只有当前节点与进程代次都匹配时，才关联本机监督信息；旧记录继续独立展示。"""
    meta = projection.get("meta", {})
    owner = meta.get("owner_instance_id")
    if (projection.get("state") != "available" or projection.get("version") != 15 or not owner
            or role not in {"combined", "execution"} or meta.get("role") != role):
        return {}
    registrations = {}
    for row in rows:
        process = {**row.attributes, "instance_name": row.instance_name}
        if row.kind != "plugin" or not process.get("pid") or not process.get("start_ticks"):
            continue
        releases = [release for release in process_releases(process, projection)
                    if release.get("worker_instance_id") == owner
                    and release.get("plugin_id") == details.get(row.instance_name, {}).get("plugin_id")]
        if len(releases) == 1:
            registrations[row.instance_name] = releases[0]
    return registrations


def result_errors(result, rows, details):
    lines = []
    runtime = result.get("watchdog", result)
    if runtime.get("error"):
        lines.append("错误：" + cell_text(runtime["error"]))
    for name, message in runtime.get("model_scan_errors", {}).items():
        lines.append("模型发现 " + cell_text(name) + "：" + cell_text(message))
    error_rows = rows
    if not error_rows:
        error_rows = [InstanceDisplayRow.from_attributes(item) for item in runtime.get("children", [])]
    for row in error_rows:
        detail = details.get(row.instance_name, {})
        for message in (row.attributes.get("error"), detail.get("identity_error")):
            if message:
                lines.append(cell_text(row.instance_name) + "：" + cell_text(message))
    return lines


def verbose_instances(rows, details):
    lines = []
    for row in rows:
        detail = details.get(row.instance_name, {})
        lines.extend(["", "实例：" + cell_text(row.instance_name),
                      "配置：" + cell_text(row.attributes.get("config", detail.get("config"))),
                      "程序：" + cell_text(row.attributes.get("program", detail.get("program")))])
        for key, label in (("endpoint", "实例地址"), ("platform_endpoint", "平台地址")):
            lines.append(label + "：" + cell_text(row.attributes.get(key, detail.get(key))))
        lines.append("期望运行：" + yes_no(row.attributes.get("desired_running")))
        for key, label in (("starts_in_window", "当前窗口启动次数"),
                           ("remaining_start_budget", "当前窗口剩余启动次数"), ("last_exit_code", "最近退出码")):
            value = row.attributes.get(key)
            lines.append(label + "：" + ("未知" if value is None else cell_text(value)))
        lines.append("启动额度耗尽：" + yes_no(row.attributes.get("budget_exhausted")))
        resources = row.attributes.get("resources", {})
        if resources:
            lines.append("POSIX 进程组：" + cell_text(resources.get("process_group_id")))
            for key, label in (("memory_current_bytes", "进程组 RSS"),):
                value = resources.get(key)
                text = "未知" if value is None else format(value / (1024 * 1024), ".2f").rstrip("0").rstrip(".")
                lines.append(label + "（MiB）：" + text)
        if "projection" in row.attributes:
            lines.append("运维投影：" + cell_text(row.attributes["projection"]))
        if row.attributes.get("description_source"):
            source_labels = {"running": "当前运行配置", "last_run": "上次运行配置", "configured": "磁盘配置描述",
                             "unknown": "尚无有效描述"}
            source = row.attributes["description_source"]
            lines.append("描述来源：" + source_labels.get(source, source))
        if row.attributes.get("generation_id"):
            lines.append("管理代次：" + cell_text(row.attributes["generation_id"]))
        if row.attributes.get("config_sha256"):
            lines.append("启动配置摘要：" + cell_text(row.attributes["config_sha256"]))
        for release in row.attributes.get("releases", []):
            lines.append("投影发布：" + cell_text(release.get("plugin_id")) + " " + cell_text(release.get("version")))
    return lines


def runtime_table(headers, fields, rows, *, show_sources=False):
    """普通视图合并相同显示行，详细视图保留每个来源；不修改原始快照。"""
    values = []
    labels = {"cluster": "集群汇总", "local": "本机目录", "historical": "历史记录"}
    for row in rows:
        value = [row.get(field) for field in fields]
        if show_sources:
            scope = row.get("scope", "historical")
            value.insert(0, labels.get(scope, "未知（" + cell_text(scope) + "）"))
        values.append(value)
    if show_sources:
        return render_table(["数据来源", *headers], values)
    unique = list(dict.fromkeys(tuple(value) for value in values))
    return render_table(headers, unique)


def projection_differences(kind, local, cluster):
    """比较目录内容；来源和报告序号不属于节点或插件的业务差异。"""
    records = []
    for rows in (local, cluster):
        normalized = {}
        for row in rows:
            value = {key: item for key, item in row.items() if key not in {"scope", "projection_sequence"}}
            if "operations" in value:
                value["operations"] = [{key: item for key, item in operation.items() if key != "scope"}
                                       for operation in value["operations"]]
            identity = row.get("plugin_instance_id", row["worker_endpoint"])
            normalized[identity] = value
        records.append(normalized)
    local_records, cluster_records = records
    differences = []
    for identity in sorted(local_records.keys() | cluster_records.keys()):
        local_value = local_records.get(identity)
        cluster_value = cluster_records.get(identity)
        if local_value == cluster_value:
            continue
        if local_value is None or cluster_value is None:
            source = "集群汇总" if local_value is None else "本机目录"
            differences.append(kind + " " + identity + "：仅见于" + source)
            continue
        for field in sorted(local_value.keys() | cluster_value.keys()):
            if local_value.get(field) != cluster_value.get(field):
                differences.append(kind + " " + identity + " 的 " + field + "：本机="
                                   + json.dumps(local_value.get(field), ensure_ascii=False)
                                   + "；集群=" + json.dumps(cluster_value.get(field), ensure_ascii=False))
    return differences


def projection_view(projection):
    """combined 的本机节点采用本机完整目录，远端采用集群汇总；差异保留供诊断。"""
    nodes = projection.get("nodes", [])
    plugins = projection.get("plugins", [])
    differences = []
    if projection.get("meta", {}).get("role") != "combined":
        return nodes, plugins, differences
    local_endpoints = {row["worker_endpoint"] for row in nodes if row.get("scope") == "local"}
    selected = []
    for kind, rows in (("节点", nodes), ("插件", plugins)):
        for endpoint in sorted(local_endpoints):
            local = [row for row in rows if row.get("scope") == "local" and row["worker_endpoint"] == endpoint]
            cluster = [row for row in rows if row.get("scope") == "cluster" and row["worker_endpoint"] == endpoint]
            differences.extend(projection_differences(kind, local, cluster))
        selected.append([row for row in rows if row.get("scope") != "cluster"
                         or row["worker_endpoint"] not in local_endpoints])
    node_rows, plugin_rows = selected
    return node_rows, plugin_rows, differences


def plugin_status_table(plugins, projection, role, endpoint, instances):
    """插件统一列入登记表；本机监督事实只附在精确匹配的当前登记上，未确认实例另行保留。"""
    rows, details = instances or ((), {})
    local = {row.instance_name: row for row in rows if row.kind == "plugin"}
    registrations = local_registrations(rows, details, projection, role)
    values = []
    for plugin in plugins:
        name = plugin["instance_name"]
        process = local.get(name) if registrations.get(name) == plugin else None
        registration = "快照记录"
        if process is not None:
            registration = "已登记"
        elif (role in {"control", "combined", "execution"} and projection["state"] == "available"
              and projection.get("meta", {}).get("role") == role
              and endpoint and plugin["worker_endpoint"] != endpoint):
            registration = "已登记"
        values.append([plugin["worker_endpoint"], name, plugin["plugin_id"], plugin.get("version"),
                       yes_no(process.attributes.get("enabled")) if process else "-",
                       instance_phase(process) if process else "-", process.attributes.get("pid") if process else None,
                       registration])
    for name, process in local.items():
        if name in registrations:
            continue
        detail = details.get(name, {})
        values.append([endpoint or "未知", name, detail.get("plugin_id", "未知"), detail.get("version"),
                       yes_no(process.attributes.get("enabled")), instance_phase(process),
                       process.attributes.get("pid"), "未确认"])
    values.sort(key=lambda value: (value[0], value[1]))
    if not values:
        return "无登记记录。"
    return render_table(["所属节点", "实例名", "插件 ID", "版本", "启用", "进程状态", "PID", "登记"],
                        values, numeric=(6,))


def render_projection(projection, role, endpoint, *, verbose=False, instances=None):
    """按当前角色展示登记目录；异常在普通视图可见，来源与完整差异仅在详细视图展开。"""
    meta = projection.get("meta", {})
    state = projection["state"]
    state_labels = {"available": "可用", "stale": "快照陈旧", "historical": "历史格式", "missing": "缺失"}
    state_text = state_labels.get(state, state)
    if state.startswith("unavailable:"):
        state_text = "不可用：" + state[len("unavailable:"):].strip()
    ready = meta.get("ready")
    ready_text = yes_no(ready == 1 if ready is not None else None)
    lines = []
    if state != "available":
        lines.append("运行投影：" + cell_text(state_text))
    if ready is not None and ready != 1:
        lines.append("Platform 启动完成：" + ready_text)
    view_role = role
    if role is not None and meta.get("role") and meta["role"] != role:
        lines.append("提示：投影记录角色与当前节点角色不一致，以下为投影快照记录。")
        view_role = None
    if state == "historical":
        view_role = None
    nodes, plugins, differences = projection_view(projection)
    if differences:
        lines.append("提示：本机与集群记录不一致；当前列表采用本机目录，使用 --verbose 查看来源差异。")
    node_fields = ["worker_endpoint", "status", "worker_instance_id"]
    plugin_fields = ["worker_endpoint", "instance_name", "plugin_id", "version", "plugin_instance_id"]
    if view_role == "execution":
        for node in nodes:
            if node.get("status") != "ONLINE":
                lines.append("本机节点状态：" + cell_text(node.get("status")))
    if state != "missing" and not state.startswith("unavailable:"):
        if view_role != "execution":
            title = "集群执行节点" if view_role in {"control", "combined"} else "投影节点记录"
            node_rows = nodes
            if view_role == "combined":
                node_rows = [{**row, "worker_endpoint": row["worker_endpoint"] + "（本机）"}
                             if row["worker_endpoint"] == endpoint
                             and meta.get("owner_instance_id")
                             and row.get("worker_instance_id") == meta.get("owner_instance_id") else row
                             for row in nodes]
            lines.extend(["", title, runtime_table(["节点地址", "状态", "节点实例"], node_fields, node_rows)
                          if nodes else "无登记记录。"])
    if view_role == "execution":
        lines.append("登记范围：本机执行节点。")
    title = "集群插件登记" if view_role in {"control", "combined", "execution"} else "投影插件登记"
    lines.extend(["", title, plugin_status_table(plugins, projection, role, endpoint, instances)])
    if plugins:
        lines.append("启用、进程状态和 PID 仅显示本机监督信息；快照记录未关联当前本机进程。")
    if verbose:
        lines.extend(["", "投影详情", "运行投影：" + cell_text(state_text),
                      "投影文件：" + cell_text(projection.get("path")),
                      "投影记录角色：" + cell_text(meta.get("role")),
                      "Platform 实例：" + cell_text(meta.get("owner_instance_id")),
                      "Platform 启动完成：" + ready_text])
        if projection.get("nodes"):
            lines.extend(["", "节点来源记录", runtime_table(["节点地址", "状态", "节点实例"], node_fields,
                          projection["nodes"], show_sources=True)])
        if projection.get("plugins"):
            lines.extend(["", "插件来源记录", runtime_table(["所属节点", "实例名", "插件 ID", "版本", "插件实例"],
                          plugin_fields, projection["plugins"], show_sources=True)])
        if differences:
            lines.extend(["", "来源差异", *differences])
    return lines


def _render_status(arguments, result, display, instances):
    rows, _details = instances
    runtime = result.get("watchdog", result)
    online = "在线" if display.get("online") else "离线"
    if not display.get("online") and runtime.get("phase") == "unavailable":
        online = "不可用"
    described = display.get("platform", {})
    roles = {"control": "控制节点", "execution": "执行节点", "combined": "控制兼执行节点"}
    role = runtime.get("role")
    if role not in roles:
        role = described.get("role", described.get("platform_role"))
    if role not in roles:
        role = None
    role_text = roles[role] + "（" + role + "）" if role in roles else "未知"
    endpoint = described.get("rpc_endpoint")
    if not endpoint:
        endpoint = next((item.get("endpoint") for item in result.get("processes", [])
                         if item["instance_name"] == "platform"), None)
    lines = ["安装目录：" + cell_text(arguments.prefix), "当前节点：" + role_text,
             "本机地址：" + (cell_text(endpoint) if endpoint else "未知")]
    if role == "execution":
        lines.append("控制节点：" + (cell_text(described.get("control_endpoint"))
                                  if described.get("control_endpoint") else "未知"))
    lines.extend(["监督器：" + online, "项目：" + phase_text(runtime.get("phase"))])
    projection = result.get("runtime")
    if role == "execution" and projection and projection.get("meta", {}).get("owner_instance_id"):
        lines.append("Platform 实例：" + cell_text(projection["meta"]["owner_instance_id"]))
    if display.get("platform_error"):
        lines.append("节点配置：" + cell_text(display["platform_error"]))
    platform_rows = [row for row in rows if row.kind != "plugin"]
    if platform_rows:
        lines.extend(["", "本机实例", render_table(["实例名", "状态", "PID"],
                     [[row.instance_name, instance_phase(row), row.attributes.get("pid")]
                      for row in platform_rows], numeric=(2,))])
    if arguments.kind != "platform":
        projection = projection or {"state": "missing"}
        if arguments.kind == "plugin":
            projection = {**projection, "plugins": [plugin for plugin in projection.get("plugins", [])
                                                    if plugin["instance_name"] == arguments.name]}
        projection_lines = render_projection(
            projection, role, endpoint, verbose=getattr(arguments, "verbose", False), instances=instances)
        if projection_lines and projection_lines[0]:
            lines.append("")
        lines.extend(projection_lines)
    if arguments.kind == "all":
        for component in result.get("plugins", {}).get("components", []):
            if component.get("message"):
                lines.extend(["", cell_text(component["component"]) + "：" + cell_text(component["message"])])
    return lines


def _render_watchdog_status(arguments, result, display, instances):
    rows, details = instances
    runtime = result.get("watchdog", result)
    online = "在线" if display.get("online") else "离线"
    if not display.get("online") and runtime.get("phase") == "unavailable":
        online = "不可用"
    return [
        "安装目录：" + cell_text(arguments.prefix),
        "监督器：" + online,
        "项目：" + phase_text(runtime.get("phase")),
        "角色：" + cell_text(runtime.get("role", "未知")),
        "项目期望运行：" + yes_no(runtime.get("desired_running")),
        "启用实例：" + cell_text("、".join(runtime.get("enabled_instances", []))),
        "",
        instance_table(rows, details),
    ]


def _render_plugin_result(arguments, result, instances):
    rows, details = instances
    operation = getattr(arguments, "operation", None)
    if operation == "list":
        components = [[item["component"], "已安装" if item.get("installed") else "未安装",
                       item.get("message")] for item in result.get("components", [])]
        return [render_table(["组件", "安装状态", "说明"], components), "", instance_table(rows, details)]
    if operation == "scan":
        lines = [f"模型扫描完成，新发现并启用 {len(result['instances'])} 个实例。"]
        if result["instances"]:
            lines.append("等待加载注册：" + "、".join(map(cell_text, result["instances"])))
        for name, message in result["errors"].items():
            lines.append("模型发现 " + cell_text(name) + "：" + cell_text(message))
        return lines
    if operation == "export":
        lines = [f"插件导出完成：成功 {len(result['instances'])} 个，失败 {len(result['errors'])} 个。",
                 "导出位置：" + cell_text(result["directory"])]
        for package in result["packages"]:
            if package["status"] == "exported":
                lines.append(cell_text(package["source_instance_name"]) + "：" + cell_text(package["path"]))
        for name, message in result["errors"].items():
            lines.append("导出失败 " + cell_text(name) + "：" + cell_text(message))
        return lines
    if operation == "import" and "instances" in result:
        lines = [f"插件导入完成：成功 {len(result['instances'])} 个，"
                 f"跳过 {len(result.get('skipped', []))} 个，失败 {len(result['errors'])} 个。"]
        if result["instances"]:
            lines.append("已导入（尚未启用）：" + "、".join(map(cell_text, result["instances"])))
        for name, message in result["errors"].items():
            lines.append("导入失败 " + cell_text(name) + "：" + cell_text(message))
        return lines
    name = cell_text(arguments.name)
    messages = {"enable": f"实例 {name} 已启用。", "disable": f"实例 {name} 已禁用。",
                "install": f"组件 {name} 安装完成。", "uninstall": f"组件 {name} 卸载完成；配置和用户数据已保留。",
                "import": f"模型 {name} 导入完成。", "verify": f"实例 {name} 校验通过。"}
    return [messages[operation]]


def _render_role_result(arguments, result):
    if getattr(arguments, "operation", None) != "show":
        return ["当前角色：" + cell_text(result.get("role", result.get("platform_role", "未知"))) + "。"]
    role = result.get("role", result.get("platform_role", "未知"))
    http = "未启用" if role == "execution" else cell_text(result.get("http_port"))
    lines = ["角色：" + cell_text(role), "本机 RPC：" + cell_text(result.get("rpc_endpoint")),
             "控制节点：" + cell_text(result.get("control_endpoint")), "HTTP：" + http]
    if arguments.verbose:
        lines.append("配置：" + str(arguments.prefix / "conf/platform.yaml"))
        for key, value in sorted(result.items()):
            if key not in {"role", "platform_role", "rpc_endpoint", "control_endpoint", "http_port"}:
                lines.append(cell_text(key) + "：" + cell_text(value))
    return lines


def _render_process_result(arguments, result, instances):
    rows, details = instances
    action = arguments.action
    if arguments.kind == "plugins":
        verb = {"start": "启动", "stop": "停止", "restart": "重启"}[action]
        return ["插件" + verb + "操作完成。", "", instance_table(rows, details)]
    label = "项目"
    if arguments.kind == "platform":
        label = "平台"
    elif arguments.kind == "plugin":
        label = "实例 " + cell_text(arguments.name)
    phase = result.get("phase")
    if arguments.kind in {"platform", "plugin"}:
        name = "platform" if arguments.kind == "platform" else arguments.name
        phase = next((child.get("phase") for child in result.get("children", [])
                      if child.get("instance_name") == name), phase)
    prefix = "重启操作完成；当前状态：" if action == "restart" else "当前状态："
    return [label + prefix + phase_text(phase) + "。"]


def render_result(arguments, result, display, instances):
    rows, details = instances
    action = arguments.action
    operation = getattr(arguments, "operation", None)
    if action == "status":
        lines = _render_status(arguments, result, display, instances)
    elif (action, operation) == ("watchdog", "status"):
        lines = _render_watchdog_status(arguments, result, display, instances)
    elif action == "plugin":
        lines = _render_plugin_result(arguments, result, instances)
    elif action == "role":
        lines = _render_role_result(arguments, result)
    elif action == "autostart":
        lines = ["开机自启：" + ("已开启" if result["enabled"] else "未开启") + "。"]
    elif action == "uninstall":
        lines = ["DCP 整套卸载完成。" if result.get("purged") else "DCP 整套程序卸载完成。",
                 ("已清除安装目录：" if result.get("purged") else "安装目录：") + cell_text(result.get("prefix")),
                 "所属系统服务和命令入口已清理。"]
        if not result.get("purged"):
            lines.append("保留内容：" + cell_text("、".join(result.get("preserved", []))))
    elif action == "watchdog":
        if operation == "stop":
            lines = ["项目监督器及全部受管进程已停止。"]
        else:
            label = "项目监督器重启完成" if operation == "restart" else "项目监督器在线"
            lines = [label + "；项目当前状态：" + phase_text(result.get("phase")) + "。"]
    else:
        lines = _render_process_result(arguments, result, instances)
    lines.extend(result_errors(result, rows, details))
    if getattr(arguments, "verbose", False) and rows:
        lines.extend(verbose_instances(rows, details))
    return "\n".join(lines)


def command_error(arguments, error):
    if ((isinstance(error, OSError) and error.errno in {errno.EACCES, errno.EPERM})
            or getattr(error, "code", None) == "permission_denied"):
        location = getattr(error, "filename", None) or "项目文件或管理通道"
        lines = ["错误：权限不足，无法访问 " + cell_text(location) + "。"]
        try:
            root_managed = arguments.prefix.stat().st_uid == 0
        except OSError:
            root_managed = False
        if os.geteuid() != 0 and root_managed:
            remaining = iter(sys.argv[1:])
            command = []
            for word in remaining:
                if word == "--prefix":
                    next(remaining, None)
                elif not word.startswith("--prefix="):
                    command.append(word)
            invocation = ["sudo", str(arguments.prefix / "bin/dcpctl"), *command]
            lines.append("请执行：" + " ".join(shlex.quote(value) for value in invocation))
        else:
            lines.append("请检查该安装目录及管理通道的访问权限。")
        return "\n".join(lines)
    message = "错误：命令执行失败：" + cell_text(error)
    diagnostic = getattr(error, "stderr", None)
    if diagnostic:
        if isinstance(diagnostic, bytes):
            diagnostic = diagnostic.decode(errors="replace")
        message += "\n原因：" + cell_text(diagnostic[-2048:])
    return message
