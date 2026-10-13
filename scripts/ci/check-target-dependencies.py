#!/usr/bin/env python3
"""从配置后的 CMake 依赖图检查生产目标的直接及传递禁链。"""

import argparse
import json
import os
import shlex
from collections import deque
from pathlib import Path
import re
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]
def load_module_roles(root=ROOT):
    """读取 CMake 的显式生产职责声明，目录位置不替代文件归属。"""
    content = (root / "cmake/DcpModules.cmake").read_text(encoding="utf-8")
    records = {}
    for target, module, role, body in re.findall(
            r"dcp_register_module\((\w+)\s+([\w.]+)\s+(\w+)(.*?)\n\)", content, re.S):
        record = {"module": module, "role": role, "sources": [], "headers": [], "private_headers": []}
        kind = None
        for token in body.split():
            if token in {"SOURCES", "HEADERS", "PRIVATE_HEADERS"}:
                kind = token.lower()
            elif kind:
                record[kind].append(token)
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
PLATFORM_PROTOCOL = {"dcp_protocol_node_control_v10", "dcp_protocol_node_execution_v10", "dcp_protocol_task_control_v10"}
SHARED_PROTOCOL = {
    "dcp_protocol_execution_types_v10",
    "dcp_protocol_plugin_registration_messages_v10", "dcp_protocol_plugin_registration_v10",
    "dcp_protocol_task_execution_messages_v10", "dcp_protocol_task_execution_v10",
    "dcp_protocol_task_lifecycle_messages_v10", "dcp_protocol_task_lifecycle_v10",
    "dcp_protocol_workflow_messages_v10", "dcp_protocol_workflow_v10",
}
PLATFORM = PLATFORM_PROTOCOL | {target for target, record in MODULE_ROLES.items() if record["module"].startswith("platform.")}
GENERIC_PLUGIN = {target for target, record in MODULE_ROLES.items() if record["module"] == "plugins.framework"}
PLUGIN = GENERIC_PLUGIN | {"dcp_acoustic", "dcp_acoustic_execution", "dcp_model", "dcp_model_adapter"}
FOUNDATIONS = {"dcp_file", "dcp_crypto", "dcp_storage", "dcp_payload"}
DATA = FOUNDATIONS | {"dcp_payload", "dcp_task_runtime", "dcp_task_stream", "dcp_execution_contract", "dcp_execution_codec", "dcp_execution_client"}
CORES = {"dcp_execution_contract", "dcp_platform_job_values", "dcp_platform_node_values", "dcp_platform_execution_values"}
# 输入/结果字节与编码由完整执行及插件合同消费者覆盖，不再要求已删除的载荷包装测试。
CORE_TESTS = {"dcp_contracts_execution_contract_test", "dcp_contracts_plugin_contract_test",
              "dcp_platform_job_values_test", "dcp_platform_execution_admission_test", "dcp_platform_job_task_tree_test",
              "dcp_platform_node_directory_test", "dcp_platform_node_types_test", "dcp_platform_execution_plugin_release_catalog_test"}
SDK = {"dcp_acoustic_sdk", "dcp_acoustic_sdk_internal"}
PURE_ACOUSTIC = {"dcp_acoustic_types", "dcp_acoustic_contract_test"}
ACOUSTIC_VALUE_CONSUMERS = {"dcp_acoustic_contract_test", "dcp_acoustic_public_header_test"}
ACOUSTIC_CORE = {"dcp_acoustic_core"}
ACOUSTIC_CODEC = {"dcp_acoustic_codec", "dcp_acoustic_section_codec_test", "dcp_acoustic_calculation_codec_test"}
ACOUSTIC = PURE_ACOUSTIC | ACOUSTIC_CORE | ACOUSTIC_CODEC | {
    "dcp_acoustic_solver_test", "dcp_acoustic_field_composition_test", "dcp_acoustic_public_header_test",
    "dcp_acoustic_native_preparation_test", "dcp_acoustic_original_field_test", "dcp_acoustic_sampled_physics_test",
    "dcp_acoustic_direct_physics_consumer"}
ENVIRONMENT = {"dcp_environment", "dcp_environment_reader_test", "dcp_environment_public_header_test",
               "dcp_environment_fixture_tool", "dcp_environment_native_session_test",
               "dcp_acoustic_native_environment_consumer"}
ACOUSTIC_BUSINESS_TESTS = {
    "dcp_acoustic_workflow_test", "dcp_acoustic_section_executor_test",
    "dcp_acoustic_calculation_json_test", "dcp_acoustic_calculation_plan_test",
    "dcp_acoustic_data_catalog_test", "dcp_acoustic_preparation_integration_test",
    "dcp_acoustic_preparation_test", "dcp_acoustic_result_assembler_test",
    "dcp_acoustic_physical_input_consumer",
    # 复用插件原格式测试夹具及其环境选项；只在测试树生成，不属于公开/安装消费者。
    "dcp_acoustic_native_fixture_tool",
    "dcp_acoustic_input_test",
}
HEADER_TARGETS = ACOUSTIC | ENVIRONMENT | SDK | ACOUSTIC_BUSINESS_TESTS | {"dcp_acoustic", "dcp_acoustic_execution"}
REQUIRED = PLATFORM_PROTOCOL | SHARED_PROTOCOL | set(MODULE_ROLES) | CORE_TESTS | ACOUSTIC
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
        or lowered in {"dcp_execution_rpc_codec", "dcp::execution_rpc_codec", "dcp_execution_codec"}
    )


def is_module_link(target, module):
    """识别目标、别名、-l 和直接库路径，不依赖图中其他节点存在。"""
    if module == "acoustic_sdk" and (target in {"dcp::acoustic", "-ldcp_acoustic"} or
            re.search(r"(?:^|/)libdcp_acoustic\.(?:a|so|dylib)(?:\.|$)", target)):
        return True
    return (target.startswith(("dcp_" + module, "dcp::" + module, "-ldcp_" + module))
            or re.search(r"(?:^|/)libdcp_" + module + r"[^/]*\.(?:a|so|dylib)(?:\.|$)", target) is not None)


def is_acoustic_io(target):
    """数值层禁止的文件、传输和准备依赖，覆盖别名、Conan 和直接库路径。"""
    return (is_rpc(target) or target in MASTER | WORKER | PLATFORM | PLUGIN
            or any(is_module_link(target, module) for module in ("environment", "acoustic_codec", "acoustic_preparation", "acoustic_sdk"))
            or re.search(r"(netcdf|hdf5|httplib|http_client|curl|openssl|asio)", target, re.IGNORECASE) is not None)


def is_acoustic_business(target):
    """环境层禁止声场类型与实现，覆盖别名和直接库链接。"""
    return (target.startswith(("dcp_acoustic", "dcp::acoustic", "dcp_protocol_acoustic", "dcp::protocol_acoustic"))
            or re.search(r"(?:^|/)libdcp_(?:protocol_)?acoustic[^/]*\.(?:a|so|dylib)(?:\.|$)", target) is not None
            or target.startswith(("-ldcp_acoustic", "-ldcp_protocol_acoustic")))


def forbidden(source, target):
    if source in FOUNDATIONS and (target in CORES | TRANSPORT | ASSEMBLY or is_rpc(target) or is_sqlite(target)):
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
    if source == "dcp_platform_job" and target == "dcp_platform_execution":
        return True
    if source == "dcp_platform_projection" and target in {"dcp_platform_node", "dcp_platform_execution", "dcp_platform_job"}:
        return True
    if source in PLATFORM and target in GENERIC_PLUGIN:
        return True
    if source in DATA | SHARED_PROTOCOL and (target in PLATFORM | MASTER | WORKER | GENERIC_PLUGIN or is_acoustic_business(target)):
        return True
    if source in ENVIRONMENT and is_acoustic_business(target):
        return True
    if source in PURE_ACOUSTIC:
        if is_acoustic_io(target) or re.search(r"eigen", target, re.IGNORECASE) or is_module_link(target, "acoustic_core"):
            return True
    if source in ACOUSTIC_CODEC and (target in PLATFORM | PLUGIN or
            any(is_module_link(target, module) for module in ("acoustic_core", "environment", "acoustic_execution")) or
            re.search(r"eigen|netcdf|hdf5|httplib|http_client", target, re.IGNORECASE)):
        return True
    if source in {"dcp_acoustic_tl", "dcp_acoustic_tl_executor"} and (
            any(is_module_link(target, module) for module in ("environment", "acoustic_preparation", "acoustic_sdk")) or
            re.search(r"netcdf|hdf5", target, re.IGNORECASE)):
        return True
    if source in {"dcp_acoustic", "dcp_acoustic_execution"} and is_module_link(target, "acoustic_sdk"):
        return True
    if source in ACOUSTIC_CORE and is_acoustic_io(target):
        return True
    if source in SDK and (target in MASTER | WORKER | GENERIC_PLUGIN or any(is_module_link(target, module) for module in ("acoustic_core", "acoustic_solver", "acoustic_engine", "environment"))):
        return True
    if source in MASTER | WORKER | PLATFORM | GENERIC_PLUGIN and (target.startswith("dcp_acoustic_") or target.startswith("dcp_environment") or target.startswith(("dcp_protocol_acoustic_", "dcp_test_protocol_acoustic_"))):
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


def check_graph(graph):
    """按生产目标身份检查；Standalone 和跨模块测试组合本身不受禁链约束。"""
    errors = [f"缺少必需生产目标：{name}" for name in sorted(REQUIRED - graph.keys())]
    legacy = {"dcp_acoustic_tl", "dcp_acoustic_tl_executor", "dcp_execution_rpc_codec",
              "dcp_acoustic_sdk", "dcp_acoustic_sdk_internal", "dcp_master", "dcp_worker", "dcp_standalone",
              "dcp_platform_core", "dcp_platform_runtime", "dcp_platform_rpc", "dcp_platform_app", "dcp_plugin_app",
              "dcp_data_core", "dcp_data_runtime", "dcp_data_rpc", "dcp_protocol_node_v4",
              "dcp_environment_types", "dcp_acoustic_contract", "dcp_acoustic_solver", "dcp_acoustic_preparation",
              "dcp_acoustic_request_codec", "dcp_acoustic_result_codec"}
    errors.extend(f"正式构建包含已移除目标：{name}" for name in sorted(graph)
                  if name in legacy or re.fullmatch(r"dcp_protocol_.*_v[34]", name))
    for source in sorted((MASTER | WORKER | PLATFORM | PLUGIN | SDK | CORE_TESTS | ACOUSTIC | ENVIRONMENT | DATA | SHARED_PROTOCOL | {"dcp_acoustic_tl", "dcp_acoustic_tl_executor"}) & graph.keys()):
        pending = deque([(source, [source])])
        visited = {(source, False)}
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
                visit_key = (target, uses_bthread_provider)
                if visit_key in visited:
                    continue
                visited.add(visit_key)
                # bthread 随上游 brpc 打包链接 protobuf；这不授权运行时代码引用协议类型或自有 RPC。
                bundled_protobuf = uses_bthread_provider and (
                    target.startswith(("protobuf::", "CONAN_LIB::protobuf_", "protobuf_")) or
                    target in {"-lprotobuf", "-lprotobuf-lite"} or
                    re.fullmatch(r"libprotobuf(?:-lite)?\.(?:a|so|dylib)(?:\..*)?", Path(target).name)
                )
                if forbidden(source, target) and not bundled_protobuf:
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
        role = "values" if "/core/" in name else "state" if "/runtime/" in name else None
    errors = source_errors(path, source) if role == "values" else []
    without_comments = re.sub(r"/\*.*?\*/|//[^\n]*", "", source, flags=re.S)
    includes = re.findall(r'^\s*#\s*include\s*[<"]([^>"\n]+)', without_comments, re.M)
    for include in includes:
        candidates = [Path(path).parent / include, ROOT / "src" / include,
                      ROOT / "src/platform" / include, ROOT / "src/modules" / include,
                      ROOT / "src/modules/acoustic/include" / include,
                      ROOT / "src/modules/environment/include" / include,
                      ROOT / "src/modules/acoustic/protocol/include" / include,
                      ROOT / "src/plugins/acoustic/include" / include,
                      ROOT / "src/plugins/acoustic/src" / include]
        dependency = next((header_owner(candidate) for candidate in candidates if header_owner(candidate)), None)
        dep_role = MODULE_ROLES.get(dependency, {}).get("role")
        if owner in FOUNDATIONS and dependency and forbidden(owner, dependency):
            errors.append(f"基础设施禁止包含业务或通信实现：{path}: {include}")
        if role == "values" and dep_role in {"state", "transport", "assembly"}:
            errors.append(f"值规则禁止包含有状态或传输实现：{path}: {include}")
        if role == "state" and (include.endswith(".pb.h") or include.startswith(("brpc/", "google/protobuf/")) or
                                dep_role in {"transport", "assembly"} or re.search(r"(?:^|/)(?:rpc|app|Rpc|App)/", include)):
            errors.append(f"运行时禁止依赖协议或应用实现：{path}: {include}")
        if owner in DATA | GENERIC_PLUGIN and (dependency in PLATFORM or
                Path(include).name in {"node_control_v10.pb.h", "node_execution_v10.pb.h", "task_control_v10.pb.h"}):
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
    for path in sorted((root / "src").rglob("*")):
        if path.suffix in {".h", ".cpp"}:
            relative = path.relative_to(root).as_posix()
            if records and relative not in owners:
                errors.append(f"生产文件未登记职责：{relative}")
            errors.extend(layer_source_errors(path, path.read_text(encoding="utf-8")))
    return errors


def check_configured_roles(build_dir):
    """配置清单必须与现行 CMake 声明一致，缺失或旧配置不能当作通过证据。"""
    records = json.loads((build_dir / "dcp-module-roles.json").read_text(encoding="utf-8"))
    configured = {record["target"]: {key: record[key] for key in ("module", "role", "sources", "headers", "private_headers")}
                  for record in records}
    if configured != MODULE_ROLES or len(configured) != len(records):
        return ["构建职责清单与现行生产声明不一致"]
    return []


def run_tool(command, directory):
    result = subprocess.run(command, cwd=directory, capture_output=True, text=True, timeout=120)
    if result.returncode:
        raise ValueError("验证命令失败：" + " ".join(map(str, command)) + "\n" + result.stdout + result.stderr)
    return result.stdout


def acoustic_header_errors(target, headers, source_file=None):
    """检查实际头闭包：值头纯 STL，核心仅借环境值，协议和 SDK 不借用科学实现。"""
    errors = []
    for header in headers:
        # Ninja 同时列出当前 TU 和借用头；TU 的测试目录不能被误当成依赖所属业务。
        # 仍在调用边界要求该源出现在真实闭包中，排除仅适用于实际编译记录自己的源。
        if source_file is not None and Path(header).resolve() == Path(source_file).resolve():
            continue
        path = str(header).replace("\\", "/")
        # Eigen等第三方也有src/plugins目录；插件归属只按本仓库路径判断。
        repository_plugin = Path(header).resolve().is_relative_to(ROOT / "src/plugins")
        acoustic_plugin_private = Path(header).resolve().is_relative_to(ROOT / "src/plugins/acoustic/src")
        if target in ENVIRONMENT and (re.search(r"/(?:acoustic|Acoustic)/", path)
                                      or is_rpc(path) or path.endswith(".pb.h")):
            errors.append(f"环境目标包含声场或协议依赖：{target} -> {path}")
        numerical_private = "/acoustic/Internal/" in path or "/modules/acoustic/src/" in path
        if numerical_private and target not in ACOUSTIC_CORE:
            errors.append(f"声学消费者包含私有实现：{target} -> {path}")
        if "/acoustic/protocol/src/" in path and target != "dcp_acoustic_codec":
            errors.append(f"声学协议私有实现归属错误：{target} -> {path}")
        if (acoustic_plugin_private and header.suffix in {".h", ".hpp"} and
                target not in ACOUSTIC_BUSINESS_TESTS | {"dcp_acoustic_execution"}):
            errors.append(f"声学插件私有头归属错误：{target} -> {path}")
        if target in PURE_ACOUSTIC | ACOUSTIC_CORE:
            invalid = (repository_plugin or is_rpc(path) or path.endswith(".pb.h") or
                       re.search(r"/(environment|Protocol|runtime|rpc|Preparation|sdk)/|/acoustic/protocol/|(?:netcdf|hdf5|httplib|curl|openssl|asio)", path))
            if target in ACOUSTIC_CORE and path.endswith("/environment/include/environment/Environment.h"):
                # 核心只消费该头内的环境值；实际实现及 NetCDF 仍禁止进入头闭包/链接图。
                invalid = False
            if target in PURE_ACOUSTIC:
                invalid = invalid or re.search(r"dcp/acoustic/(?:AcousticClient|ClientOptions|CalculationError|EnvironmentOptions|TlRequest|TlResult)\.h$", path)
            if target not in ACOUSTIC_CORE:
                invalid = invalid or re.search(r"/(?:Eigen|eigen3)/", path)
            if invalid:
                errors.append(f"声学数值目标包含外围依赖：{target} -> {path}")
        if target in ACOUSTIC_CODEC and (repository_plugin or re.search(
                r"/environment/|/(?:Eigen|eigen3)/|netcdf|hdf5|/acoustic/include/acoustic/Acoustic\.h$", path)):
            errors.append(f"声学协议包含数值或插件实现依赖：{target} -> {path}")
        if target in SDK and (repository_plugin or numerical_private or re.search(
                r"/environment/|/acoustic/include/acoustic/Acoustic\.h$|/acoustic/TlSolver\.h$", path)):
            errors.append(f"SDK 包含本地求解器：{target} -> {path}")
        if target in {"dcp_acoustic_tl", "dcp_acoustic_tl_executor"} and re.search(
                r"/environment/|/Preparation/|/sdk/|dcp/acoustic/(?:AcousticClient|TlRequest|EnvironmentOptions)\.h|netcdf|hdf5", path):
            errors.append(f"声场插件包含环境读取或 SDK：{target} -> {path}")
    return errors


def check_acoustic_headers(entries, build_dir, configured_targets=()):
    """已编译消费者按实际依赖检查，所有源码再检查显式私有路径，防止转接头绕过。"""
    errors = []
    recorded = set()
    value_consumers = set()
    for entry in entries:
        arguments = shlex.split(entry["command"])
        output = Path(entry.get("output") or arguments[arguments.index("-o") + 1])
        match = re.search(r"CMakeFiles/([^/]+)\.dir/", str(output))
        if not match:
            continue
        target = match[1]
        recorded.add(target)
        if not output.is_absolute():
            output = Path(entry["directory"]) / output
        if not output.is_file():
            if target in HEADER_TARGETS:
                domain = "环境" if target in ENVIRONMENT else "声学"
                errors.append(f"缺少{domain}已编译对象：{output}")
            continue
        dependencies = run_tool(["ninja", "-t", "deps", str(output.relative_to(build_dir))], build_dir)
        headers = [Path(line.strip()) for line in dependencies.splitlines() if line.startswith("    ")]
        if target in HEADER_TARGETS and ("(VALID)" not in dependencies or not headers):
            domain = "环境" if target in ENVIRONMENT else "声学"
            errors.append(f"缺少{domain}实际编译依赖：{output}")
        if target in HEADER_TARGETS and Path(entry["file"]).resolve() not in {header.resolve() for header in headers}:
            domain = "环境" if target in ENVIRONMENT else "声学"
            errors.append(f"{domain}实际编译依赖未包含源文件：{entry['file']}")
        if (target in ACOUSTIC_VALUE_CONSUMERS and "(VALID)" in dependencies and
                Path(entry["file"]).resolve() in {header.resolve() for header in headers} and
                (ROOT / "src/modules/acoustic/include/acoustic/AcousticTypes.h").resolve() in
                {header.resolve() for header in headers}):
            value_consumers.add(target)
        errors.extend(acoustic_header_errors(target, headers, source_file=entry["file"]))
    # INTERFACE 值目标没有自己的 TU；必须通过两个已编译消费者的真实头闭包证明使用。
    required = (ACOUSTIC - {"dcp_acoustic_types"}) | {"dcp_acoustic", "dcp_acoustic_execution", "dcp_environment"}
    required |= (ENVIRONMENT | ACOUSTIC_BUSINESS_TESTS) & set(configured_targets)
    for target in sorted(required - recorded):
        domain = "环境" if target in ENVIRONMENT else "声学"
        errors.append(f"缺少{domain}实际编译记录：{target}")
    for target in sorted(ACOUSTIC_VALUE_CONSUMERS - value_consumers):
        errors.append(f"缺少声学值头实际消费者证据：dcp_acoustic_types -> {target}")
    for directory in (ROOT / "src", ROOT / "test"):
        for source in directory.rglob("*"):
            if source.suffix not in {".h", ".cpp"} or source.is_relative_to(ROOT / "src/modules/acoustic"):
                continue
            text = source.read_text(encoding="utf-8")
            if re.search(r'^\s*#\s*include\s*[<"][^>"\n]*acoustic/(?:Internal|Solver|src)/', text, re.MULTILINE):
                errors.append(f"声学消费者显式包含私有路径：{source}")
    return errors


def runtime_header_errors(target, headers):
    """检查运行时实际头闭包，允许 bthread/butil 同步设施，拒绝传输类型和上层实现。"""
    if target not in STATE:
        return []
    errors = []
    for header in headers:
        name = str(header).replace("\\", "/")
        if (name.endswith(".pb.h") or "/google/protobuf/" in name or "/brpc/" in name or
                re.search(r"/src/platform/(?:rpc|app)/|/common/(?:Data/rpc|Protocol)/|/plugin/(?:Rpc|App)/", name) or
                header_owner(Path(header)) in TRANSPORT | ASSEMBLY):
            errors.append(f"运行时实际头闭包含协议或上层实现：{target} -> {name}")
    return errors


def check_runtime_headers(entries, build_dir):
    """以已编译对象验证运行时，不能用空选择或只有源码规则证明分层。"""
    errors = []
    for entry in entries:
        match = re.search(r"CMakeFiles/([^/]+)\.dir/", entry.get("output", entry.get("command", "")))
        if not match or match[1] not in STATE:
            continue
        arguments = shlex.split(entry["command"])
        output = Path(entry.get("output") or arguments[arguments.index("-o") + 1])
        if not output.is_absolute():
            output = Path(entry["directory"]) / output
        if not output.is_file():
            errors.append(f"缺少运行时已编译对象：{output}")
            continue
        dependencies = run_tool(["ninja", "-t", "deps", str(output.relative_to(build_dir))], build_dir)
        if "(VALID)" not in dependencies or "#deps 0," in dependencies:
            errors.append(f"缺少运行时有效实际头依赖：{output}")
            continue
        headers = [Path(line.strip()) for line in dependencies.splitlines() if line.startswith("    ")]
        errors.extend(runtime_header_errors(match[1], headers))
    return errors


def check_build(build_dir, configured_targets=()):
    """验证实际编译头依赖、独立测试链接命令和动态加载库；任何缺失均失败。"""
    build_dir = build_dir.resolve()
    entries = json.loads((build_dir / "compile_commands.json").read_text(encoding="utf-8"))
    errors = check_acoustic_headers(entries, build_dir, configured_targets)
    errors.extend(check_runtime_headers(entries, build_dir))
    errors.extend(check_declared_build(entries, build_dir))
    scanned = set()
    owners = {}
    production = set(MODULE_ROLES)
    for entry in entries:
        match = re.search(r"CMakeFiles/([^/]+)\.dir/", entry.get("output", entry.get("command", "")))
        if match and match[1] in production:
            owners.setdefault(entry["file"], set()).add(match[1])
    for source, targets in owners.items():
        if len(targets) > 1:
            errors.append(f"生产实现重复归属：{source} -> {', '.join(sorted(targets))}")
    for target in sorted(CORES | CORE_TESTS):
        commands = [entry for entry in entries if f"CMakeFiles/{target}.dir/" in entry.get("output", entry.get("command", ""))]
        if not commands:
            errors.append(f"缺少核心实际编译记录：{target}")
            continue
        for entry in commands:
            arguments = shlex.split(entry["command"])
            if any(is_rpc(argument) for argument in arguments):
                errors.append(f"核心编译命令含 RPC/Proto 依赖：{target}")
            output = Path(entry.get("output") or arguments[arguments.index("-o") + 1])
            if not output.is_absolute():
                output = Path(entry["directory"]) / output
            if not output.is_file():
                errors.append(f"缺少已编译对象：{output}")
                continue
            dependencies = run_tool(["ninja", "-t", "deps", str(output.relative_to(build_dir))], build_dir)
            if "(VALID)" not in dependencies or "#deps 0," in dependencies:
                errors.append(f"缺少有效的实际编译依赖：{output}")
                continue
            headers = [Path(line.strip()) for line in dependencies.splitlines() if line.startswith("    ")]
            if Path(entry["file"]) not in headers:
                errors.append(f"实际编译依赖未包含源文件：{entry['file']}")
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


def check_declared_build(entries, build_dir):
    """所有生产编译单元都有真实对象和头闭包，私有头不能经转接跨目标传播。"""
    errors = []
    seen = set()
    private = {file: target for target, record in MODULE_ROLES.items() for file in record["private_headers"]}
    for entry in entries:
        match = re.search(r"CMakeFiles/([^/]+)\.dir/", entry.get("output", entry.get("command", "")))
        if not match or match[1] not in MODULE_ROLES:
            continue
        target = match[1]
        source = Path(entry["file"]).resolve()
        if not source.is_relative_to(ROOT):
            errors.append(f"生产编译单元不在仓库内：{target} -> {source}")
            continue
        relative = source.relative_to(ROOT).as_posix()
        if relative not in MODULE_ROLES[target]["sources"]:
            errors.append(f"编译单元与声明归属不一致：{target} -> {relative}")
        seen.add((target, relative))
        arguments = shlex.split(entry["command"])
        output = Path(entry.get("output") or arguments[arguments.index("-o") + 1])
        if not output.is_absolute():
            output = Path(entry["directory"]) / output
        if not output.is_file():
            errors.append(f"缺少生产已编译对象：{output}")
            continue
        dependencies = run_tool(["ninja", "-t", "deps", str(output.relative_to(build_dir))], build_dir)
        headers = [Path(line.strip()) for line in dependencies.splitlines() if line.startswith("    ")]
        if "(VALID)" not in dependencies or source not in {header.resolve() for header in headers}:
            errors.append(f"缺少生产有效头闭包：{output}")
            continue
        for header in headers:
            dependency = header_owner(header)
            try:
                relative_header = header.resolve().relative_to(ROOT).as_posix()
            except ValueError:
                relative_header = ""
            if relative_header in private and private[relative_header] != target:
                errors.append(f"生产目标包含另一目标私有头：{target} -> {relative_header}")
            if MODULE_ROLES[target]["role"] == "values" and (
                    is_rpc(str(header)) or header.name.endswith(".pb.h") or
                    dependency in STATE | TRANSPORT | ASSEMBLY):
                errors.append(f"值目标实际头闭包含同步或协议实现：{target} -> {header}")
    for target, record in MODULE_ROLES.items():
        for source in record["sources"]:
            if (target, source) not in seen:
                errors.append(f"缺少生产实际编译记录：{target} -> {source}")
    return errors

def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build-dir", type=Path, default=ROOT / "build" / "debug", help="已配置的 CMake 构建目录")
    arguments = parser.parse_args(argv)
    try:
        graph = load_configured_graph(arguments.build_dir)
        errors = check_graph(graph)
        errors.extend(check_configured_roles(arguments.build_dir))
        errors.extend(check_layer_sources())
        errors.extend(check_build(arguments.build_dir, graph))
    except (OSError, ValueError, KeyError, subprocess.TimeoutExpired) as error:
        errors = [str(error)]
    if errors:
        for error in errors:
            print(f"[失败] {error}", file=sys.stderr)
        return 1
    print(f"[通过] 生产禁链、核心源码、实际头依赖、独立测试链接及动态库检查：{arguments.build_dir}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
