#!/usr/bin/env python3
"""验证 SDK 安装消费、显式插件选择及现有全量包的组件前置条件。"""
import argparse
import importlib.util
import json
import os
import re
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parents[2]
PARSER = argparse.ArgumentParser()
PARSER.add_argument("--build-dir", required=True, type=Path)
PARSER.add_argument("--isolate-sources", action="store_true")
PARSER.add_argument("--verify-plugins", action="store_true", help="用安装后的 SDK 构建并运行两个独立插件")
OPTIONS, REST = PARSER.parse_known_args()


def isolated_command(temporary):
    """在当前命令的私有挂载命名空间隐藏 DCP 源码，保留依赖工具链。"""
    executable = shutil.which("unshare")
    if executable is None:
        raise RuntimeError("源目录隔离验证需要 unshare")
    empty = temporary / "empty"
    empty.mkdir()
    isolation = temporary / "isolate.py"
    isolation.write_text(
        "import os, subprocess, sys\n"
        "subprocess.run(['mount', '--make-rprivate', '/'], check=True)\n" +
        "".join("subprocess.run(['mount', '--bind', " + repr(str(empty)) + ", " +
                repr(str(ROOT / folder)) + "], check=True)\n" for folder in ("src", "test", "plugins", "sdk")) +
        "os.execvp(sys.argv[1], sys.argv[1:])\n",
        encoding="utf-8",
    )
    return [executable, "--map-current-user", "--mount", "--keep-caps", os.sys.executable, str(isolation)]


def dependency_toolchain():
    build = OPTIONS.build_dir.resolve()
    cache = (build / "CMakeCache.txt").read_text(encoding="utf-8")
    toolchain = re.search(r"^CMAKE_TOOLCHAIN_FILE:[^=]+=(.*)$", cache, re.M)
    if toolchain is not None:
        for directory in (build, ROOT):
            candidate = directory / toolchain.group(1)
            if candidate.is_file():
                return str(candidate.resolve())
    raise ValueError("消费验证需要构建时使用的 Conan 工具链")


def verify_installed_plugins():
    toolchain = dependency_toolchain()
    cache = (OPTIONS.build_dir.resolve() / "CMakeCache.txt").read_text(encoding="utf-8")
    build_type = re.search(r"^CMAKE_BUILD_TYPE:[^=]+=(\w+)$", cache, re.M)
    if build_type is None:
        raise ValueError("消费验证需要单配置构建的 CMAKE_BUILD_TYPE")
    with tempfile.TemporaryDirectory(prefix="dcp-sdk-plugins-") as temporary:
        path = Path(temporary)
        sdk = path / "sdk"
        subprocess.run(["cmake", "--install", str(OPTIONS.build_dir.resolve()), "--prefix", str(sdk),
                        "--component", "plugin_sdk"], check=True)
        (package_config,) = sdk.rglob("DcpPluginSdkConfig.cmake")
        wrapper = isolated_command(path)
        jobs = os.environ.get("DCP_BUILD_JOBS", "2")
        for name in ("acoustic", "model"):
            source = path / name
            shutil.copytree(ROOT / "plugins" / name, source,
                            ignore=shutil.ignore_patterns(".git", "build", "__pycache__"))
            build = path / (name + "-build")
            subprocess.run([*wrapper, "cmake", "-S", str(source), "-B", str(build), "-G", "Ninja",
                            "-DCMAKE_BUILD_TYPE=" + build_type.group(1), "-DCMAKE_TOOLCHAIN_FILE=" + toolchain,
                            "-DDcpPluginSdk_DIR=" + str(package_config.parent)], check=True)
            subprocess.run([*wrapper, "cmake", "--build", str(build), "--parallel", jobs], check=True)
            subprocess.run([*wrapper, "ctest", "--test-dir", str(build), "--no-tests=error",
                            "--output-on-failure", "--parallel", jobs], check=True)
            if name == "acoustic":
                subprocess.run([*wrapper, str(build / "bin/dcp_plugin_acoustic"), "--inspect"], check=True)


class PluginSdkTest(unittest.TestCase):
    def test_uninitialized_selection_fails_before_dependency_preparation(self):
        result = subprocess.run(
            ["bash", str(ROOT / "scripts/build.sh"), "release", "--plugins", "__missing_plugin__"],
            capture_output=True, text=True, timeout=10)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("git submodule update --init plugins/__missing_plugin__", result.stderr)

    def test_full_package_requires_the_current_configuration(self):
        spec = importlib.util.spec_from_file_location("plugin_sdk_package", ROOT / "scripts/build/package.py")
        package = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(package)
        with tempfile.TemporaryDirectory(prefix="dcp-sdk-package-") as temporary:
            path = Path(temporary)
            build = path / "build/release"
            build.mkdir(parents=True)
            (build / "CMakeCache.txt").write_text("DCP_BUILD_PLATFORM:BOOL=ON\nDCP_PLUGINS:STRING=model\n")
            with mock.patch.object(package, "ROOT", path), self.assertRaisesRegex(ValueError, "acoustic"):
                package._package("release")

    def test_dependency_preparation_reports_missing_plugin(self):
        with tempfile.TemporaryDirectory(prefix="dcp-sdk-missing-") as temporary:
            path = Path(temporary)
            result = subprocess.run(
                [os.sys.executable, str(ROOT / "sdk/prepare.py"), "--plugin", str(path / "missing"),
                 "--output", str(path / "build")], capture_output=True, text=True, timeout=10)
            self.assertEqual(result.returncode, 2)
            self.assertIn("缺少 conanfile.py", result.stderr)
            self.assertFalse((path / "build").exists())

    def test_dependency_preparation_preserves_conan_failure(self):
        with tempfile.TemporaryDirectory(prefix="dcp-sdk-conan-failure-") as temporary:
            path = Path(temporary)
            plugin = path / "plugin"
            plugin.mkdir()
            (plugin / "conanfile.py").write_text("class PluginConan: requires = ()\n")
            conan = path / "conan"
            conan.write_text("#!/usr/bin/env python3\nraise SystemExit(7)\n")
            conan.chmod(0o755)
            result = subprocess.run(
                [os.sys.executable, str(ROOT / "sdk/prepare.py"), "--plugin", str(plugin),
                 "--output", str(path / "build"), "--conan", str(conan), "--", "--no-remote"],
                capture_output=True, text=True, timeout=10)
            self.assertEqual(result.returncode, 7)

    def test_abi_package_builds_a_c_plugin_without_host_dependencies(self):
        with tempfile.TemporaryDirectory(prefix="dcp-abi-consumer-") as temporary:
            path = Path(temporary)
            sdk = path / "sdk"
            subprocess.run(["cmake", "--install", str(OPTIONS.build_dir.resolve()), "--prefix", str(sdk),
                            "--component", "plugin_abi"], check=True, capture_output=True, text=True, timeout=30)
            headers = [entry.relative_to(sdk / "include").as_posix() for entry in (sdk / "include").rglob("*.h")]
            self.assertEqual(headers, ["dcp/plugin/Abi.h"])
            consumer = path / "consumer"
            consumer.mkdir()
            (consumer / "CMakeLists.txt").write_text("""cmake_minimum_required(VERSION 3.16)
project(abi_consumer C)
find_package(DcpPluginAbi CONFIG REQUIRED)
add_library(plugin MODULE Entry.c)
target_compile_features(plugin PRIVATE c_std_11)
target_link_libraries(plugin PRIVATE dcp::plugin_abi)
""", encoding="utf-8")
            (consumer / "Entry.c").write_text("""#include <dcp/plugin/Abi.h>
int32_t dcp_plugin_entry_v1(dcp_plugin_api* api)
{
    return api && api->struct_size >= sizeof(*api) ? DCP_PLUGIN_OK : DCP_PLUGIN_INVALID_INPUT;
}
""", encoding="utf-8")
            wrapper = isolated_command(path) if OPTIONS.isolate_sources else []
            for command in (
                    ["cmake", "-S", str(consumer), "-B", str(path / "build"), "-G", "Ninja",
                     "-DCMAKE_PREFIX_PATH=" + str(sdk)],
                    ["cmake", "--build", str(path / "build")]):
                result = subprocess.run([*wrapper, *command], capture_output=True, text=True, timeout=30)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_installed_sdk_is_relocatable(self):
        with tempfile.TemporaryDirectory(prefix="dcp-sdk-consumer-") as temporary:
            path = Path(temporary)
            original, sdk = path / "original", path / "relocated"
            subprocess.run(["cmake", "--install", str(OPTIONS.build_dir.resolve()), "--prefix", str(original),
                            "--component", "plugin_sdk"], check=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
            original.rename(sdk)
            source = path / "consumer"
            source.mkdir()
            (source / "CMakeLists.txt").write_text("""cmake_minimum_required(VERSION 3.16)
project(sdk_consumer LANGUAGES CXX)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
find_package(DcpPluginSdk CONFIG REQUIRED COMPONENTS author_api_v4)
if(TARGET dcp::plugin_runtime OR TARGET dcp::plugin_rpc OR TARGET dcp::protocol_task_execution OR TARGET dcp::log
        OR TARGET dcp::config OR TARGET dcp::plugin_identity_resolver OR TARGET dcp::execution_contract)
    message(FATAL_ERROR "内部链接目标使用了公开目标名")
endif()
add_executable(sdk_consumer Main.cpp)
add_library(compute_adapter STATIC Api.cpp)
add_executable(api_consumer ApiMain.cpp)
add_executable(workflow_consumer Workflow.cpp)
target_link_libraries(compute_adapter PRIVATE dcp::plugin_api dcp::plugin_log dcp::warnings)
target_link_libraries(api_consumer PRIVATE compute_adapter)
target_link_libraries(workflow_consumer PRIVATE dcp::plugin_api dcp::warnings)
target_link_libraries(sdk_consumer PRIVATE dcp::plugin_application dcp::plugin_json_input
    dcp::plugin_input_snapshot dcp::plugin_log dcp::warnings)
""")
            (source / "Api.cpp").write_text(r"""#include <string>
#include <utility>
#include <dcp/plugin/Plugin.h>
#if defined(DCP_PLUGIN_WORKFLOW_H) || defined(DCP_PLUGIN_PROCESS_H) || defined(DCP_PLUGIN_INPUT_H) || \
    defined(DCP_CONTRACTS_EXECUTION_CALL_H) || defined(DCP_CONTRACTS_PLUGIN_REGISTRATION_H)
#error 普通计算依赖了工作流或平台装配的头
#endif
template <typename TContext>
concept ExposesStopPort = requires(TContext context) { context.stopRequested; };
static_assert(!ExposesStopPort<dcp::plugin::PluginExecutionContext>);
int RunCompute()
{
    dcp::plugin::LogPlugin(dcp::plugin::PluginLogLevel::kInfo, [] { return "计算 SDK 消费测试"; });
    dcp::plugin::ExecutionRequest request("id", "compute", std::string("a\0b", 3));
    auto moved = std::move(request);
    if (moved.Input() != std::string("a\0b", 3)) return 1;
    dcp::plugin::ExecutionRequest assigned("old", "other", std::string(10000, 'x'));
    assigned = std::move(moved);
    moved.ReleaseInput();
    if (assigned.requestId != "id" || assigned.operation != "compute"
        || assigned.Input() != std::string("a\0b", 3)) return 2;
    assigned.ReleaseInput();
    assigned.ReleaseInput();
    return assigned.Input().empty() ? 0 : 3;
}
""")
            (source / "ApiMain.cpp").write_text("int RunCompute();\nint main() { return RunCompute(); }\n", encoding="utf-8")
            (source / "Workflow.cpp").write_text("""#include <dcp/plugin/Plugin.h>
#include <dcp/plugin/Workflow.h>
int main()
{
    dcp::plugin::PluginExecutionContext context;
    const auto result = context.ForPlugin("test.child").Call("compute", std::string{});
    return result.Code() == dcp::execution_contract::ExecutionCode::kInternal ? 0 : 1;
}
""", encoding="utf-8")
            headers = sorted(path.relative_to(sdk / "include").as_posix()
                             for path in (sdk / "include").rglob("*") if path.is_file())
            self.assertEqual(headers, [
                f"dcp/plugin/{name}.h" for name in ("Input", "Plugin", "Process", "Types", "Workflow")
            ])
            (source / "Main.cpp").write_text(
                "".join('#include "' + header + '"\n' for header in headers) + """
#include <stdexcept>
int main(int argc, char** argv)
{
    return dcp::plugin::RunPluginMain(argc, argv, "SDK测试", [](dcp::plugin::PluginCommand& command) {
        if (command.mode == dcp::plugin::PluginCommandMode::kDescribeConfig) {
            command.descriptionInputs.push_back("/test/input.yaml");
            throw std::runtime_error("配置失败");
        }
        if (command.mode == dcp::plugin::PluginCommandMode::kInspect) return 0;
        return dcp::plugin::RunPluginProcess({}, {}, &command);
    });
}
""")
            wrapper = isolated_command(path) if OPTIONS.isolate_sources else []
            def run(command):
                result = subprocess.run([*wrapper, *map(str, command)], capture_output=True, text=True, timeout=90)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            build = path / "build"
            run(["cmake", "-S", source, "-B", build, "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release",
                 "-DCMAKE_TOOLCHAIN_FILE=" + dependency_toolchain(),
                 "-DCMAKE_PREFIX_PATH=" + str(sdk)])
            run(["cmake", "--build", build, "--parallel", "2"])
            run([build / "api_consumer"])
            run([build / "workflow_consumer"])
            run([build / "sdk_consumer", "--inspect"])
            described = subprocess.run([*wrapper, str(build / "sdk_consumer"), "--describe_config"],
                                       capture_output=True, text=True, timeout=10)
            self.assertEqual(described.returncode, 1)
            self.assertIn('DCP_DESCRIPTION_INPUTS=["/test/input.yaml"]', described.stderr)
            invalid = subprocess.run([*wrapper, str(build / "sdk_consumer"), "--inspect", "--verify"],
                                     capture_output=True, text=True, timeout=10)
            self.assertEqual(invalid.returncode, 1)
            self.assertIn("不能同时启用", invalid.stderr)
            commands = (build / "compile_commands.json").read_text()
            api = next(entry for entry in json.loads(commands) if entry["file"].endswith("/Api.cpp"))
            for runtime_dependency in ("brpc", "protobuf", "yaml-cpp", "spdlog", "fmt/"):
                self.assertNotIn(runtime_dependency, api["command"])
            self.assertNotIn(str(ROOT / "src"), commands)
            self.assertNotIn(str(ROOT / "sdk" / "include"), commands)
            self.assertNotIn(str(original), commands)

if __name__ == "__main__":
    if OPTIONS.verify_plugins:
        verify_installed_plugins()
    else:
        unittest.main(argv=[__file__, *REST])
