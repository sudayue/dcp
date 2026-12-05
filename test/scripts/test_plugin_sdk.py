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
                        "--component", "plugin_abi"], check=True)
        (package_config,) = sdk.rglob("DcpPluginAbiConfig.cmake")
        assert not list(sdk.rglob("DcpPluginSdkConfig.cmake"))
        wrapper = isolated_command(path)
        jobs = os.environ.get("DCP_BUILD_JOBS", "2")
        for name in ("acoustic", "model"):
            source = path / name
            shutil.copytree(ROOT / "plugins" / name, source,
                            ignore=shutil.ignore_patterns(".git", "build", "__pycache__"))
            build = path / (name + "-build")
            subprocess.run([*wrapper, "cmake", "-S", str(source), "-B", str(build), "-G", "Ninja",
                            "-DCMAKE_BUILD_TYPE=" + build_type.group(1), "-DCMAKE_TOOLCHAIN_FILE=" + toolchain,
                            "-DDcpPluginAbi_DIR=" + str(package_config.parent)], check=True)
            subprocess.run([*wrapper, "cmake", "--build", str(build), "--parallel", jobs], check=True)
            package = build / "abi-packages" / name
            descriptor = json.loads((package / "plugin.json").read_text(encoding="utf-8"))
            assert (package / descriptor["library"]).is_file()
            assert (package / descriptor["configuration"]).is_file()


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

    def test_abi_package_builds_a_c_plugin_without_host_dependencies(self):
        with tempfile.TemporaryDirectory(prefix="dcp-abi-consumer-") as temporary:
            path = Path(temporary)
            sdk = path / "sdk"
            subprocess.run(["cmake", "--install", str(OPTIONS.build_dir.resolve()), "--prefix", str(sdk),
                            "--component", "plugin_abi"], check=True, capture_output=True, text=True, timeout=30)
            sdk.rename(path / "relocated")
            sdk = path / "relocated"
            self.assertFalse(list(sdk.rglob("DcpPluginSdkConfig.cmake")))
            headers = [entry.relative_to(sdk / "include").as_posix() for entry in (sdk / "include").rglob("*.h")]
            self.assertEqual(headers, ["dcp/plugin/Abi.h"])
            consumer = path / "consumer"
            consumer.mkdir()
            (consumer / "CMakeLists.txt").write_text("""cmake_minimum_required(VERSION 3.16)
project(abi_consumer C)
find_package(DcpPluginAbi CONFIG REQUIRED)
add_library(plugin MODULE Entry.c)
set_target_properties(plugin PROPERTIES C_STANDARD 99 C_STANDARD_REQUIRED YES C_EXTENSIONS NO)
target_compile_options(plugin PRIVATE -pedantic-errors)
add_library(layout OBJECT Layout.c)
set_target_properties(layout PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED YES C_EXTENSIONS NO)
target_link_libraries(layout PRIVATE dcp::plugin_abi)
target_link_libraries(plugin PRIVATE dcp::plugin_abi)
""", encoding="utf-8")
            (consumer / "Entry.c").write_text("""#include <dcp/plugin/Abi.h>
int32_t dcp_plugin_entry_v1(dcp_plugin_api* api)
{
    return api && api->struct_size >= sizeof(*api) ? DCP_PLUGIN_OK : DCP_PLUGIN_INVALID_INPUT;
}
""", encoding="utf-8")
            (consumer / "Layout.c").write_text("""#include <dcp/plugin/Abi.h>
_Static_assert(sizeof(void*) == 8, "supported Linux targets use 64-bit pointers");
_Static_assert(DCP_PLUGIN_API_V1_SIZE == 56, "v1 API prefix");
_Static_assert(DCP_PLUGIN_CALL_V1_SIZE == 96, "v1 call prefix");
_Static_assert(offsetof(dcp_plugin_api, create) == 8, "create");
_Static_assert(offsetof(dcp_plugin_api, destroy) == 48, "destroy");
_Static_assert(offsetof(dcp_plugin_api, open_input) == 56, "open_input");
_Static_assert(offsetof(dcp_plugin_api, close_input) == 64, "close_input");
_Static_assert(offsetof(dcp_plugin_call, input) == 24, "input");
_Static_assert(offsetof(dcp_plugin_call, release_input) == 72, "release_input");
_Static_assert(offsetof(dcp_plugin_call, input_owner) == 96, "input_owner");
_Static_assert(offsetof(dcp_plugin_call, workflow) == 104, "workflow");
_Static_assert(offsetof(dcp_plugin_children, consume) == 64, "consume");
_Static_assert(offsetof(dcp_plugin_child_result, flags) == 4, "result flags");
_Static_assert(offsetof(dcp_plugin_child_result, instance_id) == 112, "receipt");
""", encoding="utf-8")
            wrapper = isolated_command(path) if OPTIONS.isolate_sources else []
            for command in (
                    ["cmake", "-S", str(consumer), "-B", str(path / "build"), "-G", "Ninja",
                     "-DCMAKE_PREFIX_PATH=" + str(sdk)],
                    ["cmake", "--build", str(path / "build")]):
                result = subprocess.run([*wrapper, *command], capture_output=True, text=True, timeout=30)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)


if __name__ == "__main__":
    if OPTIONS.verify_plugins:
        verify_installed_plugins()
    else:
        unittest.main(argv=[__file__, *REST])
