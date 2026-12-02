#!/usr/bin/env python3
"""从配置后的 CMake 依赖图检查生产目标的直接及传递禁链。"""

import argparse
import json
import os
import shlex
from collections import deque
from dataclasses import dataclass
from pathlib import Path
import re
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts"))
from build.cache_lease import build_cache_lease

def load_module_roles(root=ROOT):
    """读取 CMake 的显式生产职责声明，目录位置不替代文件归属。"""
    manifests = [root / "cmake/DcpModules.cmake", *sorted((root / "plugins").glob("*/cmake/Modules.cmake"))]
    content = "\n".join(path.read_text(encoding="utf-8") for path in manifests)
    records = {}
    for target, module, role, body in re.findall(
            r"dcp_register_module\((\w+)\s+([\w.]+)\s+(\w+)(.*?)\n[ \t]*\)", content, re.S):
        record = {"module": module, "role": role, "sources": [], "headers": [], "private_headers": []}
        kind = None
        for token in body.split():
            if token in {"SOURCES", "HEADERS", "PRIVATE_HEADERS"}:
                kind = token.lower()
            elif kind:
                record[kind].append(token)
        # CMake 职责清单按源码集合排序，声明中的业务分组顺序不改变文件归属。
        record["sources"].sort()
        if target in records:
            raise ValueError(f"重复目标职责声明：{target}")
        records[target] = record
    if not records:
        raise ValueError("生产职责清单为空")
    return records


MODULE_ROLES = load_module_roles()
FILE_OWNERS = {file: target for target, record in MODULE_ROLES.items()
               for kind in ("sources", "headers", "private_headers") for file in record[kind]}
STATE = {target for target, record in MODULE_ROLES.items() if record["role"] == "state"}
TRANSPORT = {target for target, record in MODULE_ROLES.items() if record["role"] == "transport"}
ASSEMBLY = {target for target, record in MODULE_ROLES.items() if record["role"] == "assembly"}
MASTER = {"dcp_master", "dcp_master_app"}
WORKER = {"dcp_worker", "dcp_worker_app"}
PLATFORM_PROTOCOL = {"dcp_protocol_node_control", "dcp_protocol_node_execution", "dcp_protocol_task_control",
                     "dcp_protocol_platform_http"}
SHARED_PROTOCOL = {
    "dcp_protocol_execution_types",
    "dcp_protocol_plugin_registration_messages", "dcp_protocol_plugin_registration_service",
    "dcp_protocol_task_execution", "dcp_protocol_task_lifecycle", "dcp_protocol_workflow",
}
PLATFORM = PLATFORM_PROTOCOL | {target for target, record in MODULE_ROLES.items() if record["module"].startswith("platform.")}
GENERIC_PLUGIN = {target for target, record in MODULE_ROLES.items() if record["module"].startswith("plugins.framework")}
ABI_PLUGIN_TARGETS = {"dcp_acoustic_abi", "dcp_model_abi", "dcp_model_native"}
PLUGIN_IMPLEMENTATIONS = {"dcp_fast_acoustic_plugin", "dcp_model", "dcp_model_adapter"} | ABI_PLUGIN_TARGETS
PLUGIN = GENERIC_PLUGIN | PLUGIN_IMPLEMENTATIONS
SDK_MANIFEST = (ROOT / "sdk/CMakeLists.txt").read_text(encoding="utf-8")
SDK_AUTHOR_TARGETS = set(re.search(
    r"set\(DCP_PLUGIN_SDK_AUTHOR_TARGETS\s+([^)]*)\)", SDK_MANIFEST,
).group(1).split())
SDK_AUTHOR_HEADERS = set(re.search(r"set\(DCP_PLUGIN_SDK_HEADERS\s+([^)]*)\)", SDK_MANIFEST).group(1).split())
ABI_AUTHOR_HEADERS = {"dcp/plugin/Abi.h"}
SDK_INTERNAL_TARGETS = (set(MODULE_ROLES) | SHARED_PROTOCOL) - SDK_AUTHOR_TARGETS - PLUGIN_IMPLEMENTATIONS
JOB = {target for target, record in MODULE_ROLES.items() if record["module"] == "platform.job"}
TASK = {target for target, record in MODULE_ROLES.items() if record["module"] == "platform.task"}
NODE_SESSION = {"dcp_platform_node_session", "dcp_platform_node_client"}
PLUGIN_INPUT = {"dcp_plugin_json_input", "dcp_plugin_input_snapshot"}
FOUNDATIONS = {"dcp_file", "dcp_crypto", "dcp_storage", "dcp_payload"}
DATA = FOUNDATIONS | { "dcp_task_runtime", "dcp_task_stream", "dcp_execution_contract", "dcp_execution_codec", "dcp_execution_client"}
CORES = {"dcp_execution_contract", "dcp_platform_job_values", "dcp_platform_task_values", "dcp_platform_node_values", "dcp_platform_execution_values"}
# 输入/结果字节与编码由完整执行及插件合同消费者覆盖，不再要求已删除的载荷包装测试。
CORE_TESTS = {
    "dcp_contracts_execution_contract_test", "dcp_contracts_plugin_contract_test", "dcp_contracts_plugin_version_test",
    "dcp_platform_job_values_test", "dcp_platform_execution_admission_test", "dcp_platform_task_tree_test",
    "dcp_platform_node_directory_test", "dcp_platform_node_types_test",
    "dcp_platform_execution_plugin_release_catalog_test",
}
FAST_ACOUSTIC_CORE = {"dcp_fast_acoustic_core"}
FAST_ACOUSTIC_OUTPUT = {"dcp_fast_acoustic_output"}
FAST_ACOUSTIC_READER = {"dcp_fast_acoustic_cbor_reader"}
FAST_ACOUSTIC_CONTRACT_HEADER = (ROOT / "plugins/acoustic/algorithm/AcousticResult.h").resolve()
FAST_ACOUSTIC_OUTPUT_HEADER = (ROOT / "plugins/acoustic/algorithm/FastAcousticOutput.h").resolve()
FAST_ACOUSTIC_PLUGIN_CONSUMERS = {"dcp_fast_acoustic_plugin", "dcp_fast_acoustic_executor_test"}
FAST_ACOUSTIC_READER_CONSUMERS = FAST_ACOUSTIC_READER | FAST_ACOUSTIC_PLUGIN_CONSUMERS | {
    "dcp_fast_acoustic_core_test", "dcp_fast_acoustic_full_result_test", "dcp_fast_acoustic_full_result_example",
    "dcp_fast_acoustic_full_reference", "dcp_fast_acoustic_result_codec_test"}
HEADER_TARGETS = FAST_ACOUSTIC_CORE | FAST_ACOUSTIC_OUTPUT | FAST_ACOUSTIC_READER | FAST_ACOUSTIC_PLUGIN_CONSUMERS | {
    "dcp_fast_acoustic_core_test", "dcp_fast_acoustic_full_result_test", "dcp_fast_acoustic_full_reference"}
CXX17_TARGETS = FAST_ACOUSTIC_CORE | FAST_ACOUSTIC_OUTPUT | {"dcp_test_algo"}
JSON_DEFINITIONS = {
    "JSON_HAS_CPP_11": "1", "JSON_HAS_CPP_14": "1", "JSON_HAS_CPP_17": "1",
    "JSON_HAS_THREE_WAY_COMPARISON": "0", "JSON_HAS_RANGES": "0",
}
REQUIRED = PLATFORM_PROTOCOL | SHARED_PROTOCOL | set(MODULE_ROLES) | CORE_TESTS | FAST_ACOUSTIC_CORE | FAST_ACOUSTIC_OUTPUT | FAST_ACOUSTIC_READER
NODE = re.compile(r'"([^"\n]+)"\s*\[\s*label\s*=\s*"((?:\\.|[^"\\])*)"')
EDGE = re.compile(r'"([^"\n]+)"\s*->\s*"([^"\n]+)"')


def parse_graph(content):
    """读取 CMake Graphviz 输出，保留完整依赖边并展开目标别名。"""
    if not content.lstrip().startswith("digraph "):
        raise ValueError("不是有效的 CMake 有向依赖图")
    labels = {}
    aliases = {}
    for node_id, label in NODE.findall(content):
        name = label.split(r"\n", 1)[0]
        if node_id in labels:
            raise ValueError(f"依赖图重复节点：{node_id}")
        labels[node_id] = name
        suffix = label.split(r"\n", 1)[1] if r"\n" in label else ""
        aliases[name] = set(re.findall(r"[\w:+.-]+", suffix.replace(r"\n", " ")))
    if not labels:
        raise ValueError("依赖图未包含目标")
    graph = {name: set() for name in labels.values()}
    for source, target in EDGE.findall(content):
        if source not in labels or target not in labels:
            raise ValueError(f"依赖边引用未知节点：{source} -> {target}")
        graph[labels[source]].add(labels[target])
    for name, names in aliases.items():
        for alias in names - {name}:
            graph.setdefault(alias, set()).add(name)
            graph[name].add(alias)
    return graph


def is_sqlite(target):
    """识别 Conan/CMake SQLite 目标及直接库链接，不把业务目标名称当依赖。"""
    return (
        target in {"SQLite::SQLite3", "sqlite3", "sqlite3::sqlite3"}
        or target.startswith("CONAN_LIB::sqlite3_")
        or re.fullmatch(r"libsqlite3\.(?:a|so(?:\.\d+)*)", Path(target).name) is not None
    )


def is_rpc(target):
    """识别别名、Conan 目标、协议目标及直接库路径。"""
    lowered = target.lower()
    return (
        re.search(r"(^|[^a-z0-9])(brpc|bthread|butil|protobuf|protoc)([^a-z0-9]|$)", lowered) is not None
        or re.fullmatch(r"-l(?:brpc|bthread|butil|protobuf|protobuf-lite)", lowered) is not None
        or re.search(r"(^|/)lib(brpc|bthread|butil|protobuf|protobuf-lite)\.(a|so|dylib)(\.|$)", lowered) is not None
        or re.fullmatch(r"dcp_protocol_[a-z0-9_]+_v[0-9]+", lowered) is not None
        or any(is_module_link(lowered, target.removeprefix("dcp_")) for target in SHARED_PROTOCOL)
        or is_module_link(lowered, "protocol_platform_http")
        or lowered in {"dcp_execution_rpc_codec", "dcp::execution_rpc_codec", "dcp_execution_codec"}
    )


def is_module_link(target, module):
    """识别目标、别名、-l 和直接库路径，不依赖图中其他节点存在。"""
    return (target.startswith(("dcp_" + module, "dcp::" + module, "-ldcp_" + module))
            or re.search(r"(?:^|/)libdcp_" + module + r"[^/]*\.(?:a|so|dylib)(?:\.|$)", target) is not None)


def is_target_link(target, names):
    """识别明确目标及其别名、链接参数和库文件，不误伤相同前缀的窄目标。"""
    for name in names:
        module = name.removeprefix("dcp_")
        if target in {name, "dcp::" + module, "-l" + name}:
            return True
        if re.fullmatch(r"lib" + re.escape(name) + r"\.(?:a|so|dylib)(?:\..*)?", Path(target).name):
            return True
    return False


def is_tinycbor(target):
    """识别包目标、Conan组件和直接静态/共享库链接。"""
    return "tinycbor" in target.lower()


def is_acoustic_io(target):
    """数值层禁止的文件、传输和准备依赖，覆盖别名、Conan 和直接库路径。"""
    return (is_rpc(target) or target in MASTER | WORKER | PLATFORM | PLUGIN
            or any(is_module_link(target, module) for module in ("environment",))
            or re.search(r"(netcdf|hdf5|httplib|http_client|curl|openssl|asio)", target, re.IGNORECASE) is not None)


def is_acoustic_business(target):
    """环境与公共层禁止声场业务，覆盖当前目标、已退役名称、别名和直接库路径。"""
    return (any(is_module_link(target, module) for module in
                ("acoustic", "protocol_acoustic", "fast_acoustic", "fastaf")))


def forbidden(source, target):
    # 当前目标自己的源码和公共头不是跨模块依赖；职责改为 state 后也应成立。
    if source == target or target == "dcp::" + source.removeprefix("dcp_"):
        return False
    if source == "dcp_platform_node_client" and is_target_link(target, {"dcp_platform_node_session"}):
        return True
    if source == "dcp_platform_role_rpc" and is_target_link(
            target, PLATFORM - PLATFORM_PROTOCOL - {"dcp_platform_role_rpc"}):
        return True
    if source in TASK and is_target_link(target, JOB):
        return True
    if source in JOB and is_target_link(target, {"dcp_platform_task_transport", "dcp_platform_task_rpc_binding"}):
        return True
    if source in NODE_SESSION and is_target_link(target, {"dcp_platform_node"}):
        return True
    if source == "dcp_plugin_api" and (is_rpc(target) or is_sqlite(target) or
            is_target_link(target, STATE | TRANSPORT | ASSEMBLY |
                           (GENERIC_PLUGIN - {"dcp_plugin_api"}))):
        return True
    if source == "dcp_plugin_runtime" and is_target_link(target, PLUGIN_INPUT):
        return True
    if source in PLUGIN_INPUT and is_target_link(target, {"dcp_plugin_runtime"}):
        return True
    # 独立CBOR读取器仅依赖标准库、TinyCBOR及其声明的libm，不拉回业务或原核。
    if source in FAST_ACOUSTIC_READER and not (
            is_target_link(target, FAST_ACOUSTIC_READER | {"dcp_warnings"}) or is_tinycbor(target) or target == "m"):
        return True
    if source in PLATFORM | GENERIC_PLUGIN and is_target_link(target, FAST_ACOUSTIC_READER):
        return True
    if source in FAST_ACOUSTIC_CORE and (is_acoustic_io(target) or is_tinycbor(target) or
            is_target_link(target, FAST_ACOUSTIC_OUTPUT | FAST_ACOUSTIC_READER)):
        return True
    if source in FAST_ACOUSTIC_OUTPUT and (is_acoustic_io(target) or is_target_link(target, FAST_ACOUSTIC_READER)):
        return True
    if source in PLATFORM | GENERIC_PLUGIN and is_target_link(target, FAST_ACOUSTIC_CORE | FAST_ACOUSTIC_OUTPUT):
        return True
    if source in FOUNDATIONS and (target in CORES | TRANSPORT | ASSEMBLY or is_rpc(target) or
                                 (is_sqlite(target) and source != "dcp_storage")):
        return True
    if source in {"dcp_file", "dcp_crypto"} and target in STATE:
        return True
    if source in STATE and (
            target in TRANSPORT | ASSEMBLY or target.startswith("dcp_protocol_") or
            target in {"dcp_execution_client", "dcp_execution_codec", "dcp_plugin_identity_resolver"} or
            re.search(r"protobuf|protoc", target, re.IGNORECASE)):
        return True
    if source == "dcp_platform_node" and target in {"dcp_platform_execution", "dcp_platform_projection"}:
        return True
    if source in {"dcp_platform_job", "dcp_platform_task"} and target == "dcp_platform_execution":
        return True
    if source == "dcp_platform_projection" and target in {"dcp_platform_node", "dcp_platform_execution", "dcp_platform_job", "dcp_platform_task"}:
        return True
    if source in PLATFORM and target in GENERIC_PLUGIN:
        return True
    if source in DATA | SHARED_PROTOCOL and (target in PLATFORM | MASTER | WORKER | GENERIC_PLUGIN or is_acoustic_business(target)):
        return True
    if source in MASTER | WORKER | PLATFORM | GENERIC_PLUGIN and (is_acoustic_business(target) or is_module_link(target, "environment")):
        return True
    if source in PLATFORM and target in MASTER | WORKER | {"dcp_standalone_core", "dcp_standalone"}:
        return True
    if source in CORES | CORE_TESTS:
        if is_rpc(target) or is_sqlite(target) or target in STATE | TRANSPORT | ASSEMBLY or target.endswith(("_runtime", "_rpc", "_app")):
            return True
        if source in CORES and target.endswith("_test"):
            return True
    if source in MASTER:
        return target in WORKER
    if source in WORKER:
        return target in MASTER
    if source in PLUGIN:
        return target in MASTER | WORKER | PLATFORM
    return False


def check_graph(graph, required=None):
    """按生产目标身份检查；Standalone 和跨模块测试组合本身不受禁链约束。"""
    errors = [f"缺少必需生产目标：{name}" for name in sorted((REQUIRED if required is None else required) - graph.keys())]
    legacy = {"dcp_acoustic_tl", "dcp_acoustic_tl_executor", "dcp_execution_rpc_codec",
              "dcp_acoustic_sdk", "dcp_acoustic_sdk_internal", "dcp_master", "dcp_worker", "dcp_standalone",
              "dcp_platform_core", "dcp_platform_runtime", "dcp_platform_rpc", "dcp_platform_app", "dcp_plugin_app",
              "dcp_data_core", "dcp_data_runtime", "dcp_data_rpc", "dcp_protocol_node_v4",
              "dcp_environment_types", "dcp_environment", "dcp_prepared_field",
              "dcp_fastaf_bellhop_core", "dcp_platform_job_transport",
              "dcp_fast_acoustic_format", "dcp_fast_acoustic_result_codec"}
    # FastAcoustic 是唯一声场实现；环境、旧库和对照目标均不得重新进入构建。
    retired_acoustic_prefixes = ("dcp_acoustic_", "dcp_reference_acoustic_", "dcp_protocol_acoustic_", "dcp_test_protocol_acoustic_", "dcp_environment_", "dcp_prepared_field_")
    errors.extend(f"正式构建包含已移除目标：{name}" for name in sorted(graph)
                  if name in legacy or (name.startswith(retired_acoustic_prefixes) and name not in ABI_PLUGIN_TARGETS)
                  or re.fullmatch(r"dcp_protocol_.*_v[34]", name))
    for source in sorted(PLUGIN_IMPLEMENTATIONS & graph.keys()):
        if source == "dcp_acoustic_abi":
            local_targets = FAST_ACOUSTIC_OUTPUT | {source, "dcp_plugin_abi"}
        elif source in ABI_PLUGIN_TARGETS:
            local_targets = {"dcp_model_native", source, "dcp_plugin_abi"}
        elif source == "dcp_fast_acoustic_plugin":
            local_targets = FAST_ACOUSTIC_READER | {source}
        else:
            local_targets = {"dcp_model", "dcp_model_adapter", "dcp_model_native"}
        internal_targets = (SDK_INTERNAL_TARGETS | PLUGIN_IMPLEMENTATIONS) - local_targets
        if source in ABI_PLUGIN_TARGETS:
            internal_targets |= SDK_AUTHOR_TARGETS - {"dcp_warnings"}
        for target in sorted(graph[source]):
            if (is_target_link(target, internal_targets) or target.startswith("dcp::_sdk_")
                    or is_rpc(target) or is_sqlite(target)):
                errors.append(f"插件必须通过公开 SDK 目标消费 DCP：{source} -> {target}")
    for source in sorted((MASTER | WORKER | PLATFORM | PLUGIN | CORE_TESTS | DATA | SHARED_PROTOCOL |
                          FAST_ACOUSTIC_CORE | FAST_ACOUSTIC_OUTPUT | FAST_ACOUSTIC_READER) & graph.keys()):
        pending = deque([(source, [source])])
        visited = {(source, False, source == "dcp_storage")}
        while pending:
            current, path = pending.popleft()
            for target in sorted(graph[current]):
                if target not in graph:
                    errors.append(f"依赖图缺少目标定义：{target}")
                    continue
                target_path = path + [target]
                uses_bthread_provider = source in STATE and any(
                    re.search(r"(?:^|::)brpc(?:$|::)", step) for step in target_path
                )
                uses_storage_provider = source in FOUNDATIONS and any(
                    is_target_link(step, {"dcp_storage"}) for step in target_path
                )
                visit_key = (target, uses_bthread_provider, uses_storage_provider)
                if visit_key in visited:
                    continue
                visited.add(visit_key)
                # bthread 随上游 brpc 打包链接 protobuf；这不授权运行时代码引用协议类型或自有 RPC。
                bundled_protobuf = uses_bthread_provider and (
                    target.startswith(("protobuf::", "CONAN_LIB::protobuf_", "protobuf_")) or
                    target in {"-lprotobuf", "-lprotobuf-lite"} or
                    re.fullmatch(r"libprotobuf(?:-lite)?\.(?:a|so|dylib)(?:\..*)?", Path(target).name)
                )
                # FileStore 的持久索引是 storage 私有实现；只允许经该实现到 SQLite 的链接闭包。
                storage_sqlite = uses_storage_provider and is_sqlite(target)
                if forbidden(source, target) and not bundled_protobuf and not storage_sqlite:
                    errors.append("禁止的依赖链：" + " -> ".join(target_path))
                pending.append((target, target_path))
    return errors


def load_configured_graph(build_dir):
    """由现有构建配置生成图；生成或读取失败时不回退到源码文本猜测。"""
    build_dir = build_dir.resolve()
    if not (build_dir / "CMakeCache.txt").is_file():
        raise ValueError(f"构建目录尚未配置：{build_dir}")
    with tempfile.TemporaryDirectory(prefix="dcp-dependencies-", dir=build_dir) as temporary:
        graph_path = Path(temporary) / "targets.dot"
        result = subprocess.run(
            ["cmake", f"--graphviz={graph_path}", str(build_dir)],
            cwd=build_dir, capture_output=True, text=True, timeout=120,
        )
        if result.returncode:
            raise ValueError("CMake 依赖图生成失败：\n" + result.stdout + result.stderr)
        return parse_graph(graph_path.read_text(encoding="utf-8"))


def source_errors(path, source):
    """检查手写核心显式使用，不检查标准库或第三方内部实现。"""
    without_comments = re.sub(r"/\*.*?\*/|//[^\n]*", "", source, flags=re.S)
    includes = re.findall(r'^\s*#\s*include\s*[<"]([^>"\n]+)', without_comments, re.M)
    errors = []
    for include in includes:
        if (is_rpc(include) or include.endswith(".pb.h") or include.startswith("google/protobuf/")
                or re.search(r"(?:^|/)(?:runtime|rpc|app)/|^plugin/", include)
                or include in {"mutex", "shared_mutex", "condition_variable", "thread", "atomic", "pthread.h"}):
            errors.append(f"核心禁止包含：{path}: {include}")
    code = re.sub(r"\"(?:\\.|[^\"\\])*\"|'(?:\\.|[^'\\])*'", '""', without_comments)
    pattern = (r"\b(?:brpc|bthread|butil)\s*::|\bgoogle\s*::\s*protobuf\s*::|"
               r"\bstd\s*::\s*(?:mutex|recursive_mutex|timed_mutex|shared_mutex|condition_variable(?:_any)?|"
               r"thread|jthread|atomic(?:_flag)?|async|packaged_task|lock_guard|unique_lock|scoped_lock)\b|"
               r"\b(?:pthread_|bthread_)[a-zA-Z_]+\b")
    if re.search(pattern, code):
        errors.append(f"核心禁止自行同步、调度或引用 RPC 类型：{path}")
    return errors


def header_owner(path):
    try:
        relative = Path(path).resolve().relative_to(ROOT).as_posix()
    except ValueError:
        return None
    return FILE_OWNERS.get(relative)


def layer_source_errors(path, source):
    """按声明职责检查所有手写文件，包括未编译头。"""
    owner = header_owner(path)
    role = MODULE_ROLES.get(owner, {}).get("role")
    # 历史路径也保留失败检查，不能用重新引入旧目录规避职责声明。
    name = str(path).replace("\\", "/")
    if not role:
        if "/core/" in name:
            role = "values"
        elif "/runtime/" in name:
            role = "state"
    errors = source_errors(path, source) if role == "values" else []
    without_comments = re.sub(r"/\*.*?\*/|//[^\n]*", "", source, flags=re.S)
    # 已删除的作者拼装契约不能通过新增声明或别名重新回到生产代码。
    code = re.sub(r'"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'', "", without_comments)
    retired_types = {"PluginDefinition", "PluginCapabilities", "PluginCapacity",
                     "PluginOperationCapability", "LoadedPlugin", "PluginLoader"}
    for retired in sorted(retired_types):
        if re.search(r"\b" + retired + r"\b", code):
            errors.append(f"生产代码禁止重新引入旧插件契约：{path}: {retired}")
    includes = re.findall(r'^\s*#\s*include\s*[<"]([^>"\n]+)', without_comments, re.M)
    generation = role == "assembly" and Path(name).stem.endswith("Generation")
    local_ports = name.endswith("/src/platform/application/ExecutionPorts.h")
    # 只限制整代装配的协议解释，普通业务身份值及传输 Publication 仍可通过端口组合。
    if generation:
        code = re.sub(r'"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'', "", without_comments)
        if (re.search(r"\b(?:common|execution|workflow|task|node)\s*::", code)
                or re.search(r"\bprotocol\s*::", code)
                or re.search(r"(?:\.|->)\s*(?:set_)?(?:expected|requester|reporter|caller_node|caller_plugin|plugin|node|control)_instance_id\s*\(", code)):
            errors.append(f"整代装配禁止解释协议身份：{path}")
    for include in includes:
        sdk_root = ROOT / "sdk/include"
        candidates = [Path(path).parent / include, sdk_root / include, ROOT / "sdk/legacy/include" / include,
                      ROOT / "src" / include,
                      ROOT / "src/platform" / include, ROOT / "src/modules" / include,
                      ROOT / "plugins/acoustic/src" / include]
        dependency = next((header_owner(candidate) for candidate in candidates if header_owner(candidate)), None)
        dep_role = MODULE_ROLES.get(dependency, {}).get("role")
        if owner in PLUGIN_IMPLEMENTATIONS:
            source_root = ROOT / "src"
            internal_header = any(
                candidate.is_file() and candidate.resolve().is_relative_to(source_root)
                for candidate in candidates
            )
            allowed_headers = ABI_AUTHOR_HEADERS if owner in ABI_PLUGIN_TARGETS else SDK_AUTHOR_HEADERS
            if (internal_header or (include.startswith("dcp/plugin/") and include not in allowed_headers)
                    or include.endswith(".pb.h") or include.startswith(("brpc/", "google/protobuf/", "yaml-cpp/"))):
                errors.append(f"插件只能包含公开 SDK 头：{path}: {include}")
        if generation and (include.endswith(".pb.h") or include.startswith("google/protobuf/")
                           or include == "dcp/ProtocolVersion.h"):
            errors.append(f"整代装配禁止包含生成协议：{path}: {include}")
        if local_ports and re.search(r"(?:Runtime|Rpc)\.(?:h|hpp)$", Path(include).name):
            errors.append(f"本地执行端口禁止包含角色或RPC实现：{path}: {include}")
        if owner and dependency and forbidden(owner, dependency):
            errors.append(f"文件职责禁止依赖：{path}: {include}")
        if role == "values" and dep_role in {"state", "transport", "assembly"}:
            errors.append(f"值规则禁止包含有状态或传输实现：{path}: {include}")
        if role == "state" and (include.endswith(".pb.h") or include.startswith(("brpc/", "google/protobuf/")) or
                                dep_role in {"transport", "assembly"} or re.search(r"(?:^|/)(?:rpc|app|Rpc|App)/", include)):
            errors.append(f"运行时禁止依赖协议或应用实现：{path}: {include}")
        if owner in DATA | GENERIC_PLUGIN and (dependency in PLATFORM or
                Path(include).name in {"node_control.pb.h", "node_execution.pb.h", "task_control.pb.h",
                                       "http_gateway.pb.h"}):
            errors.append(f"公共能力/插件禁止包含平台内部实现或协议：{path}: {include}")
        if owner in PLATFORM and dependency in GENERIC_PLUGIN:
            errors.append(f"平台禁止包含插件宿主实现：{path}: {include}")
    return errors


def check_layer_sources(root=ROOT):
    """全生产文件必须唯一登记；未编译头和新增文件不能静默退出检查范围。"""
    records = load_module_roles(root) if (root / "cmake/DcpModules.cmake").exists() else None
    owners = {}
    errors = []
    if records:
        for target, record in records.items():
            for kind in ("sources", "headers", "private_headers"):
                for relative in record[kind]:
                    if relative in owners:
                        errors.append(f"生产文件重复职责声明：{relative}")
                    owners[relative] = target
                    if not (root / relative).is_file():
                        errors.append(f"职责声明文件不存在：{relative}")
    paths = list((root / "src").rglob("*"))
    paths.extend((root / "sdk/include").rglob("*"))
    paths.extend((root / "sdk/legacy/include").rglob("*"))
    for directory in (root / "plugins").glob("*/src"):
        paths.extend(directory.rglob("*"))
    for path in sorted(paths):
        if path.suffix in {".h", ".cpp"}:
            relative = path.relative_to(root).as_posix()
            if records and relative not in owners:
                errors.append(f"生产文件未登记职责：{relative}")
            errors.extend(layer_source_errors(path, path.read_text(encoding="utf-8")))
    return errors


def configured_module_roles(build_dir):
    """按显式构建选择取得应有清单，不用已生成清单掩盖缺失目标。"""
    cache = (build_dir / "CMakeCache.txt").read_text()
    selected = re.search(r"^DCP_PLUGINS:STRING=(.*)$", cache, re.M)
    plugins = set(selected.group(1).split(";")) if selected else set()
    platform = re.search(r"^DCP_BUILD_PLATFORM:BOOL=ON$", cache, re.M) is not None
    records = {}
    for target, record in MODULE_ROLES.items():
        if not platform and (target.startswith("dcp_platform") or target == "dcp_process_signal"):
            continue
        files = record["sources"] + record["headers"]
        owners = {file.split("/")[1] for file in files if file.startswith("plugins/")}
        if owners and not owners <= plugins:
            continue
        records[target] = record
    return records


def check_configured_roles(build_dir):
    """配置清单必须与现行 CMake 声明一致，缺失或旧配置不能当作通过证据。"""
    records = json.loads((build_dir / "dcp-module-roles.json").read_text(encoding="utf-8"))
    configured = {record["target"]: {key: record[key] for key in ("module", "role", "sources", "headers", "private_headers")}
                  for record in records}
    if configured != configured_module_roles(build_dir) or len(configured) != len(records):
        return ["构建职责清单与现行生产声明不一致"]
    return []


def run_tool(command, directory):
    result = subprocess.run(command, cwd=directory, capture_output=True, text=True, timeout=120)
    if result.returncode:
        raise ValueError("验证命令失败：" + " ".join(map(str, command)) + "\n" + result.stdout + result.stderr)
    return result.stdout


@dataclass(frozen=True)
class CompileRecord:
    """编译数据库的机械解析结果；是否必须存在对象由各检查政策决定。"""

    target: str
    source_path: Path
    object_path: Path
    arguments: list[str]


@dataclass(frozen=True)
class ObjectDependencies:
    """Ninja 依赖输出与其中的头列表；有效性和源文件覆盖由调用方判断。"""

    text: str
    headers: list[Path]


def compile_record(entry):
    target_text = entry.get("output", entry.get("command", ""))
    target_match = re.search(r"CMakeFiles/([^/]+)\.dir/", target_text)
    if target_match is None:
        return None
    arguments = shlex.split(entry["command"])
    object_path = Path(entry.get("output") or arguments[arguments.index("-o") + 1])
    if not object_path.is_absolute():
        object_path = Path(entry["directory"]) / object_path
    return CompileRecord(target=target_match[1], source_path=Path(entry["file"]),
                         object_path=object_path, arguments=arguments)


def read_object_dependencies(record, build_dir):
    object_name = str(record.object_path.relative_to(build_dir))
    text = run_tool(["ninja", "-t", "deps", object_name], build_dir)
    headers = [Path(line.strip()) for line in text.splitlines() if line.startswith("    ")]
    return ObjectDependencies(text=text, headers=headers)


def configured_compile_objects(build_dir):
    """从 Ninja 当前编译规则取得项目对象，发现编译数据库遗漏，不维护另一份目标清单。"""
    text = run_tool(["ninja", "-t", "targets", "all"], build_dir)
    objects = set()
    for line in text.splitlines():
        output, separator, rule = line.rpartition(": ")
        target = re.search(r"(?:^|/)CMakeFiles/(dcp_[^/]+)\.dir/", output)
        if separator and rule.startswith("CXX_COMPILER__") and target:
            objects.add((target[1], (build_dir / output).resolve()))
    return objects


def compile_option_errors(record):
    """核对编译器实际生效的标准选项；严格模式同时排除 GNU 扩展。"""
    if not record.target.startswith("dcp_"):
        return []
    expected = "c++17" if record.target in CXX17_TARGETS else "c++20"
    standards = [argument.removeprefix("-std=") for argument in record.arguments if argument.startswith("-std=")]
    actual = standards[-1] if standards else "未显式指定"
    # 最低支持的 CMake 3.16 使用 c++2a 选择 C++20；GNU 扩展别名仍不能通过。
    normalized = {"c++2a": "c++20"}.get(actual, actual)
    if normalized != expected:
        return [f"编译标准不符合目标合同：{record.target} -> {record.source_path}，要求 {expected}，实际 {actual}"]
    return []


def json_definition_errors(record, headers):
    """按实际头闭包选择 JSON 消费者，核对统一的跨标准功能面。"""
    if not any(re.search(r"(?:^|/)nlohmann/(?:json(?:_fwd)?\.hpp|detail/)",
                         str(header).replace("\\", "/")) for header in headers):
        return []
    definitions = {}
    arguments = iter(record.arguments)
    for argument in arguments:
        if argument in {"-D", "-U"}:
            action, definition = argument, next(arguments, "")
        elif argument.startswith(("-D", "-U")):
            action, definition = argument[:2], argument[2:]
        else:
            continue
        name, separator, value = definition.partition("=")
        if action == "-D":
            definitions[name] = value if separator else "1"
        else:
            definitions.pop(name, None)
    errors = []
    for name, value in JSON_DEFINITIONS.items():
        if definitions.get(name) != value:
            errors.append(f"JSON 功能面不一致：{record.target} -> {record.source_path}，要求 {name}={value}")
    for name in sorted(definitions):
        standard = re.fullmatch(r"JSON_HAS_CPP_(\d+)", name)
        if standard and int(standard[1]) > 17:
            errors.append(f"JSON 功能面禁止启用较高标准：{record.target} -> {record.source_path}，{name}")
    return errors


def plugin_header_errors(record, headers, build_dir):
    """具体插件的搜索路径和实际头闭包都必须停在作者边界。"""
    if record.target not in PLUGIN_IMPLEMENTATIONS:
        return []
    source_root = ROOT / "src"
    sdk_root = ROOT / "sdk/include"
    legacy_root = ROOT / "sdk/legacy/include"
    errors = []
    arguments = iter(record.arguments)
    for argument in arguments:
        option = re.fullmatch(r"(-I|-isystem|-iquote|-idirafter)(.*)", argument)
        if option:
            directory = option[2] or next(arguments, "")
            if directory and (build_dir / directory).resolve().is_relative_to(source_root):
                errors.append(f"插件编译命令暴露 DCP 内部头路径：{record.target} -> {directory}")
    for header in headers:
        resolved = (build_dir / header).resolve()
        name = resolved.as_posix()
        outside_manifest = any(
            resolved.is_relative_to(directory)
            and (allowed_for_abi != (record.target in ABI_PLUGIN_TARGETS)
                 or resolved.relative_to(directory).as_posix() not in names)
            for directory, allowed_for_abi, names in (
                (sdk_root, True, ABI_AUTHOR_HEADERS), (legacy_root, False, SDK_AUTHOR_HEADERS))
        )
        if (resolved.is_relative_to(source_root) or outside_manifest or name.endswith(".pb.h") or
                re.search(r"/(?:brpc|google/protobuf|yaml-cpp|spdlog|fmt)/", name)):
            errors.append(f"插件实际包含非作者头：{record.target} -> {header}")
    return errors


def check_compilation_policy(records, build_dir):
    """所有项目编译单元遵守标准分区，已编译 JSON 消费者遵守同一宏配置。"""
    if not (build_dir / "build.ninja").is_file():
        return [f"缺少编译标准检查所需的 Ninja 配置：{build_dir}"]
    configured = configured_compile_objects(build_dir)
    recorded = {(record.target, record.object_path.resolve()) for record in records
                if record.target.startswith("dcp_")}
    errors = []
    if not configured:
        errors.append("Ninja 配置没有项目 C++ 编译对象")
    for target, output in sorted(configured - recorded):
        errors.append(f"缺少标准分区实际编译记录：{target} -> {output}")
    for target, output in sorted(recorded - configured):
        errors.append(f"编译记录不属于当前 Ninja 配置：{target} -> {output}")
    for record in records:
        if not record.target.startswith("dcp_"):
            continue
        errors.extend(compile_option_errors(record))
        if not record.object_path.is_file():
            if record.target in CXX17_TARGETS:
                errors.append(f"缺少 C++17 兼容边界已编译对象：{record.object_path}")
            if record.target in PLUGIN_IMPLEMENTATIONS:
                errors.append(f"缺少插件 SDK 边界检查所需的已编译对象：{record.object_path}")
            continue
        dependencies = read_object_dependencies(record, build_dir)
        if "(VALID)" not in dependencies.text or not dependencies.headers:
            errors.append(f"缺少 JSON 功能面检查所需的有效头闭包：{record.object_path}")
            continue
        errors.extend(json_definition_errors(record, dependencies.headers))
        errors.extend(plugin_header_errors(record, dependencies.headers, build_dir))
    return errors


def acoustic_header_errors(target, headers, source_file=None):
    """检查原核、输出、独立CBOR读取器与具体插件的实际头闭包。"""
    errors = []
    for header in headers:
        if source_file is not None and Path(header).resolve() == Path(source_file).resolve():
            continue
        path = str(header).replace("\\", "/")
        resolved = Path(header).resolve()
        repository_plugin = resolved.is_relative_to(ROOT / "src/plugins")
        acoustic_plugin_private = resolved.is_relative_to(ROOT / "plugins/acoustic/src")
        owner = header_owner(Path(header))
        native_implementation = (resolved.is_relative_to(ROOT / "plugins/acoustic/algorithm") and
                                 resolved != FAST_ACOUSTIC_CONTRACT_HEADER)
        if target in FAST_ACOUSTIC_READER and (
                native_implementation or re.search(r"/nlohmann/|/Eigen/|/eigen3/", path) or
                is_rpc(path) or path.endswith(".pb.h") or
                (resolved.is_relative_to(ROOT / "src") and owner not in FAST_ACOUSTIC_READER)):
            errors.append(f"独立CBOR读取器包含原核、JSON、Eigen或DCP实现依赖：{target} -> {path}")
        peripheral = (repository_plugin or is_rpc(path) or path.endswith(".pb.h") or
                      re.search(r"/environment/|/modules/FastAcoustic/|netcdf|hdf5|httplib|curl|openssl|asio", path))
        if target in FAST_ACOUSTIC_CORE and (peripheral or is_tinycbor(path) or
                resolved in {FAST_ACOUSTIC_OUTPUT_HEADER, FAST_ACOUSTIC_CONTRACT_HEADER}):
            errors.append(f"Bellhop 原核包含外围或CBOR输出依赖：{target} -> {path}")
        if target in FAST_ACOUSTIC_OUTPUT and peripheral:
            errors.append(f"声学输出包含插件、框架或传输依赖：{target} -> {path}")
        plugin_consumer = owner == "dcp_fast_acoustic_plugin" and target in FAST_ACOUSTIC_PLUGIN_CONSUMERS
        reader_consumer = owner in FAST_ACOUSTIC_READER and target in FAST_ACOUSTIC_READER_CONSUMERS
        if acoustic_plugin_private and header.suffix in {".h", ".hpp"} and not (plugin_consumer or reader_consumer):
            errors.append(f"声学插件私有头归属错误：{target} -> {path}")
    return errors


def acoustic_source_errors(target, source_file):
    """原核直接编译维护源码，且不将CBOR输出重新编回求解目标。"""
    source = Path(source_file).resolve()
    if target not in FAST_ACOUSTIC_CORE:
        return []
    if (not source.is_relative_to((ROOT / "plugins/acoustic/algorithm").resolve()) or
            source == (ROOT / "plugins/acoustic/algorithm/FastAcousticOutput.cpp").resolve()):
        return [f"原核未直接编译纯求解维护源码：{target} -> {source}"]
    return []


def check_acoustic_headers(records, build_dir, configured_targets=None):
    """已编译消费者按实际依赖检查，所有源码再检查显式私有路径，防止转接头绕过。"""
    errors = []
    recorded = set()
    for record in records:
        target = record.target
        output = record.object_path
        recorded.add(target)
        errors.extend(acoustic_source_errors(target, record.source_path))
        if not output.is_file():
            if target in HEADER_TARGETS:
                domain = "FastAcoustic"
                errors.append(f"缺少{domain}已编译对象：{output}")
            continue
        dependencies = read_object_dependencies(record, build_dir)
        headers = dependencies.headers
        if target in HEADER_TARGETS and ("(VALID)" not in dependencies.text or not headers):
            domain = "FastAcoustic"
            errors.append(f"缺少{domain}实际编译依赖：{output}")
        if target in HEADER_TARGETS and record.source_path.resolve() not in {header.resolve() for header in headers}:
            domain = "FastAcoustic"
            errors.append(f"{domain}实际编译依赖未包含源文件：{record.source_path}")
        errors.extend(acoustic_header_errors(target, headers, source_file=record.source_path))
    required = FAST_ACOUSTIC_CORE | FAST_ACOUSTIC_OUTPUT | FAST_ACOUSTIC_READER | {"dcp_fast_acoustic_plugin"}
    if configured_targets is not None:
        required &= set(configured_targets)
        required |= HEADER_TARGETS & set(configured_targets)
    for target in sorted(required - recorded):
        domain = "FastAcoustic"
        errors.append(f"缺少{domain}实际编译记录：{target}")
    return errors


def runtime_header_errors(target, headers):
    """检查运行时实际头闭包，允许 bthread/butil 同步设施，拒绝传输类型和上层实现。"""
    guarded_transport = {"dcp_platform_node_client", "dcp_platform_role_rpc"}
    if target not in STATE | guarded_transport:
        return []
    errors = []
    for header in headers:
        name = str(header).replace("\\", "/")
        dependency = header_owner(Path(header))
        if dependency and forbidden(target, dependency):
            errors.append(f"运行时实际头闭包违反模块依赖：{target} -> {name}")
        if target in STATE and (name.endswith(".pb.h") or "/google/protobuf/" in name or "/brpc/" in name or
                re.search(r"/src/platform/(?:rpc|app)/|/common/(?:Data/rpc|Protocol)/|/plugin/(?:Rpc|App)/", name) or
                header_owner(Path(header)) in TRANSPORT | ASSEMBLY):
            errors.append(f"运行时实际头闭包含协议或上层实现：{target} -> {name}")
    return errors


def check_runtime_headers(records, build_dir):
    """以已编译对象验证运行时，不能用空选择或只有源码规则证明分层。"""
    errors = []
    for record in records:
        if record.target not in STATE | {"dcp_platform_node_client", "dcp_platform_role_rpc"}:
            continue
        output = record.object_path
        if not output.is_file():
            errors.append(f"缺少运行时已编译对象：{output}")
            continue
        dependencies = read_object_dependencies(record, build_dir)
        if "(VALID)" not in dependencies.text or "#deps 0," in dependencies.text:
            errors.append(f"缺少运行时有效实际头依赖：{output}")
            continue
        errors.extend(runtime_header_errors(record.target, dependencies.headers))
    return errors


def check_build(build_dir, configured_targets=None, module_roles=None):
    """验证实际编译头依赖、独立测试链接命令和动态加载库；任何缺失均失败。"""
    build_dir = build_dir.resolve()
    entries = json.loads((build_dir / "compile_commands.json").read_text(encoding="utf-8"))
    records = []
    for entry in entries:
        record = compile_record(entry)
        if record is not None:
            records.append(record)
    errors = check_compilation_policy(records, build_dir)
    errors.extend(check_acoustic_headers(records, build_dir, configured_targets))
    errors.extend(check_runtime_headers(records, build_dir))
    errors.extend(check_declared_build(records, build_dir, module_roles))
    scanned = set()
    owners = {}
    production = set(MODULE_ROLES)
    for record in records:
        if record.target in production:
            owners.setdefault(str(record.source_path), set()).add(record.target)
    for source, targets in owners.items():
        if len(targets) > 1:
            errors.append(f"生产实现重复归属：{source} -> {', '.join(sorted(targets))}")
    for target in sorted((CORES | CORE_TESTS) if configured_targets is None else (CORES | CORE_TESTS) & set(configured_targets)):
        target_records = [record for record in records if record.target == target]
        if not target_records:
            errors.append(f"缺少核心实际编译记录：{target}")
            continue
        for record in target_records:
            arguments = record.arguments
            if any(is_rpc(argument) for argument in arguments):
                errors.append(f"核心编译命令含 RPC/Proto 依赖：{target}")
            output = record.object_path
            if not output.is_file():
                errors.append(f"缺少已编译对象：{output}")
                continue
            dependencies = read_object_dependencies(record, build_dir)
            if "(VALID)" not in dependencies.text or "#deps 0," in dependencies.text:
                errors.append(f"缺少有效的实际编译依赖：{output}")
                continue
            headers = dependencies.headers
            if record.source_path not in headers:
                errors.append(f"实际编译依赖未包含源文件：{record.source_path}")
            for header in headers:
                if is_rpc(str(header)) or header.name.endswith(".pb.h"):
                    errors.append(f"核心编译依赖含 RPC/Proto：{target} -> {header}")
                if target in CORES and header.is_relative_to(ROOT / "src") and header not in scanned:
                    scanned.add(header)
                    errors.extend(source_errors(header, header.read_text(encoding="utf-8")))
        if target not in CORE_TESTS:
            continue
        binaries = [path for path in build_dir.rglob(target) if path.is_file() and os.access(path, os.X_OK)]
        if len(binaries) != 1:
            errors.append(f"独立核心测试产物缺失或不唯一：{target}")
            continue
        binary = binaries[0]
        commands_text = run_tool(["ninja", "-t", "commands", str(binary.relative_to(build_dir))], build_dir)
        link_lines = [line for line in commands_text.splitlines() if " -o " + str(binary.relative_to(build_dir)) + " " in line]
        if len(link_lines) != 1:
            errors.append(f"缺少唯一的核心测试链接命令：{target}")
        elif any(is_rpc(argument) for argument in shlex.split(link_lines[0])):
            errors.append(f"核心测试实际链接含 RPC/Proto：{target}")
        loaded = run_tool(["ldd", str(binary)], build_dir)
        if "not found" in loaded or any(is_rpc(word) for word in loaded.split()):
            errors.append(f"核心测试动态加载依赖无效：{target}\n{loaded}")
    return errors


def check_declared_build(records, build_dir, module_roles=None):
    """所有生产编译单元都有真实对象和头闭包，私有头不能经转接跨目标传播。"""
    module_roles = MODULE_ROLES if module_roles is None else module_roles
    errors = []
    seen = set()
    private = {file: target for target, record in module_roles.items() for file in record["private_headers"]}
    for record in records:
        target = record.target
        if target not in module_roles:
            continue
        source = record.source_path.resolve()
        if not source.is_relative_to(ROOT):
            errors.append(f"生产编译单元不在仓库内：{target} -> {source}")
            continue
        relative = source.relative_to(ROOT).as_posix()
        if relative not in module_roles[target]["sources"]:
            errors.append(f"编译单元与声明归属不一致：{target} -> {relative}")
        seen.add((target, relative))
        output = record.object_path
        if not output.is_file():
            errors.append(f"缺少生产已编译对象：{output}")
            continue
        dependencies = read_object_dependencies(record, build_dir)
        headers = dependencies.headers
        if "(VALID)" not in dependencies.text or source not in {header.resolve() for header in headers}:
            errors.append(f"缺少生产有效头闭包：{output}")
            continue
        for header in headers:
            dependency = header_owner(header)
            try:
                relative_header = header.resolve().relative_to(ROOT).as_posix()
            except ValueError:
                relative_header = ""
            if dependency and forbidden(target, dependency):
                errors.append(f"生产实际头闭包违反模块依赖：{target} -> {relative_header}")
            if relative_header in private and private[relative_header] != target:
                errors.append(f"生产目标包含另一目标私有头：{target} -> {relative_header}")
            if module_roles[target]["role"] == "values" and (
                    is_rpc(str(header)) or header.name.endswith(".pb.h") or
                    dependency in STATE | TRANSPORT | ASSEMBLY):
                errors.append(f"值目标实际头闭包含同步或协议实现：{target} -> {header}")
    for target, record in module_roles.items():
        for source in record["sources"]:
            if (target, source) not in seen:
                errors.append(f"缺少生产实际编译记录：{target} -> {source}")
    return errors

def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build-dir", type=Path, default=ROOT / "build" / "debug", help="已配置的 CMake 构建目录")
    arguments = parser.parse_args(argv)
    try:
        with build_cache_lease(arguments.build_dir):
            graph = load_configured_graph(arguments.build_dir)
            roles = configured_module_roles(arguments.build_dir)
            required = SHARED_PROTOCOL | set(roles)
            if "dcp_platform" in roles:
                required |= PLATFORM_PROTOCOL
            if any(name in graph for name in CORE_TESTS):
                required |= {name for name in CORE_TESTS if "dcp_platform" in roles or not name.startswith("dcp_platform")}
            if "dcp_fast_acoustic_plugin" in roles:
                required |= FAST_ACOUSTIC_CORE | FAST_ACOUSTIC_OUTPUT | FAST_ACOUSTIC_READER
            errors = check_graph(graph, required)
            errors.extend(check_configured_roles(arguments.build_dir))
            errors.extend(check_layer_sources())
            errors.extend(check_build(arguments.build_dir, graph, roles))
    except (OSError, ValueError, KeyError, subprocess.TimeoutExpired) as error:
        errors = [str(error)]
    if errors:
        for error in errors:
            print(f"[失败] {error}", file=sys.stderr)
        return 1
    print(f"[通过] 标准分区、JSON 功能面、生产禁链、实际头依赖、独立测试链接及动态库检查：{arguments.build_dir}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
