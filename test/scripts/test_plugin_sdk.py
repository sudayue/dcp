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
OPTIONS, REST = PARSER.parse_known_args()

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
find_package(DcpPluginSdk CONFIG REQUIRED)
add_executable(sdk_consumer Main.cpp)
add_executable(api_consumer Api.cpp)
target_link_libraries(api_consumer PRIVATE dcp::plugin_api dcp::warnings)
target_link_libraries(sdk_consumer PRIVATE dcp::plugin_application dcp::plugin_json_input
    dcp::plugin_input_snapshot dcp::log dcp::warnings)
""")
            (source / "Api.cpp").write_text(r"""#include <string>
#include <utility>
#include "plugins/framework/api/Plugin.h"
int main()
{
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
            headers = sorted(path.relative_to(sdk / "include").as_posix()
                             for path in (sdk / "include").rglob("*.h"))
            self.assertFalse(any("execution/" in header or "PluginHostApp" in header for header in headers))
            self.assertFalse(any(header.endswith(".pb.h") for header in headers))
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
            wrapper = []
            if OPTIONS.isolate_sources:
                executable = shutil.which("unshare")
                self.assertIsNotNone(executable, "源目录隔离验证需要 unshare")
                empty = path / "empty"
                empty.mkdir()
                isolation = path / "isolate.py"
                isolation.write_text(
                    "import os, subprocess, sys\n"
                    "subprocess.run(['mount', '--make-rprivate', '/'], check=True)\n" +
                    "".join("subprocess.run(['mount', '--bind', " + repr(str(empty)) + ", " +
                            repr(str(ROOT / folder)) + "], check=True)\n" for folder in ("src", "test", "plugins")) +
                    "os.execvp(sys.argv[1], sys.argv[1:])\n")
                wrapper = [executable, "--map-current-user", "--mount", "--keep-caps",
                           os.sys.executable, str(isolation)]
            def run(command):
                result = subprocess.run([*wrapper, *map(str, command)], capture_output=True, text=True, timeout=90)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            build = path / "build"
            cache = (OPTIONS.build_dir.resolve() / "CMakeCache.txt").read_text()
            toolchain = re.search(r"^CMAKE_TOOLCHAIN_FILE:[^=]+=(.*)$", cache, re.M)
            self.assertIsNotNone(toolchain, "消费验证需要构建时使用的依赖工具链")
            run(["cmake", "-S", source, "-B", build, "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release",
                 "-DCMAKE_TOOLCHAIN_FILE=" + toolchain.group(1),
                 "-DCMAKE_PREFIX_PATH=" + str(sdk)])
            run(["cmake", "--build", build, "--parallel", "2"])
            run([build / "api_consumer"])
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
            for runtime_dependency in ("brpc", "protobuf", "yaml-cpp", "spdlog"):
                self.assertNotIn(runtime_dependency, api["command"])
            self.assertNotIn(str(ROOT / "src"), commands)
            self.assertNotIn(str(original), commands)

if __name__ == "__main__":
    unittest.main(argv=[__file__, *REST])
