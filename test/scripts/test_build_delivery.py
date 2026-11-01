#!/usr/bin/env python3
"""构建准备、版本、必需测试依赖与正式容器入口的失败合同。"""
from __future__ import annotations

import contextlib
import fcntl
import importlib.util
import io
import gzip
import hashlib
import http.client
import json
import os
import re
import shutil
import socket
import subprocess
import sys
import tempfile
import unittest
from unittest import mock
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]


def load_module(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


class BuildDeliveryTest(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory(prefix="dcp-build-delivery-")
        self.root = Path(self.temporary.name)
        self.addCleanup(self.temporary.cleanup)

    def test_http_client_fixture_rethrows_request_errors_in_success_and_failure_modes(self):
        harness = load_module("dcp_client_thread_contract", ROOT / "test/FastAcoustic/integration/test_dcp_fast_acoustic_client.py")
        harness.OPTIONS = harness.argparse.Namespace(client="fixture-client")
        for mode in ("success", "failure"):
            for invalid in ("path", "media", "body"):
                with self.subTest(mode=mode, invalid=invalid):
                    case = harness.ClientTest("test_success_preserves_json_and_depth_major_values")
                    case.bind_address = ("127.0.0.1", 0)
                    case.setUp()
                    try:
                        def client(*_arguments, **_options):
                            connection = http.client.HTTPConnection(*case.server.server_address, timeout=2)
                            path = "/wrong" if invalid == "path" else "/api/dcp/v4/plugins/dcp.acoustic/calculate"
                            media = "text/plain" if invalid == "media" else "application/json"
                            body = b"{}" if invalid == "body" else case.body
                            try:
                                connection.request("POST", path, body=body, headers={"Content-Type": media})
                                connection.getresponse().read()
                            except http.client.RemoteDisconnected:
                                pass
                            finally:
                                connection.close()
                            return subprocess.CompletedProcess([], 0, stdout="", stderr="")

                        with mock.patch.object(harness.subprocess, "run", side_effect=client), self.assertRaises(AssertionError):
                            case.run_client(mode)
                        self.assertEqual(case.calls, 1)
                        self.assertEqual(case.active, 0)
                    finally:
                        case.tearDown()

    def test_docker_toolchains_share_supported_base_and_isolate_python_packages(self):
        for relative in ("docker/Dockerfile.build-base", "docker/Dockerfile.platform",
                         "docker/Dockerfile.plugin-base", "scripts/build/verify_aarch64.Dockerfile"):
            with self.subTest(dockerfile=relative):
                content = (ROOT / relative).read_text()
                base_images = re.findall(r"^FROM (\S+)", content, re.M)
                ubuntu = [image for image in base_images if "ubuntu:" in image]
                self.assertTrue(ubuntu, "构建和运行基础必须显式声明受支持的发行版")
                self.assertTrue(all(image.endswith("ubuntu:24.04") for image in ubuntu), base_images)
                self.assertNotIn("20.04", content)
                if "-m pip install" in content:
                    self.assertIn("python3 -m venv /opt/dcp-build-tools", content)
                    self.assertIn('ENV PATH="/opt/dcp-build-tools/bin:${PATH}"', content)
                    self.assertIn('"conan==$(cat /tmp/CONAN_VERSION)"', content)
                    self.assertNotIn("pip3 install", content)
                    self.assertNotIn("--break-system-packages", content)

    def test_docker_context_keeps_the_lease_helper_without_offline_assets(self):
        patterns = (ROOT / ".dockerignore").read_text().splitlines()
        self.assertNotIn(".offline-env/", patterns)
        self.assertIn(".offline-env/*", patterns)
        self.assertIn("!.offline-env/cache-lease.sh", patterns)
        self.assertTrue((ROOT / ".offline-env/cache-lease.sh").is_file())
        build = (ROOT / "scripts/build.sh").read_text()
        self.assertIn('source "${OFFLINE_ENV_DIR}/cache-lease.sh"', build)

    def test_docker_build_entrypoint_selects_new_base_for_each_native_architecture(self):
        for relative in ("docker/scripts/build.sh", "docker/Dockerfile.platform", "docker/Dockerfile.build-base",
                         "conanfile.py", "config/platform/example.platform.yaml"):
            destination = self.root / relative
            destination.parent.mkdir(parents=True, exist_ok=True)
            if relative.endswith("build.sh"):
                shutil.copy2(ROOT / relative, destination)
            else:
                destination.touch()
        tools = self.root / "tools"
        tools.mkdir()
        calls = self.root / "docker-calls.jsonl"
        docker = tools / "docker"
        docker.write_text('#!/usr/bin/env python3\nimport json, os, sys\n'
                          'with open(os.environ["DOCKER_CALLS"], "a") as output: '
                          'output.write(json.dumps(sys.argv[1:]) + "\\n")\n')
        docker.chmod(0o755)
        environment = dict(os.environ, PATH=str(tools) + os.pathsep + os.environ["PATH"], DOCKER_CALLS=str(calls))
        for machine, architecture in (("x86_64", "amd64"), ("aarch64", "arm64")):
            with self.subTest(machine=machine):
                uname = tools / "uname"
                uname.write_text('#!/bin/sh\nprintf "%s\\n" "' + machine + '"\n')
                uname.chmod(0o755)
                calls.unlink(missing_ok=True)
                result = subprocess.run(["bash", str(self.root / "docker/scripts/build.sh"),
                                         "--tag", "test-platform", "--no-cache"],
                                        env=environment, cwd=self.root, capture_output=True, text=True, timeout=10)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                commands = [json.loads(line) for line in calls.read_text().splitlines()]
                self.assertIn(["image", "inspect", "ubuntu:24.04"], commands)
                self.assertIn(["image", "inspect", "dcp-build-base:24.04-" + architecture], commands)
                build = next(command for command in commands if command[0] == "build")
                self.assertEqual(build[build.index("--platform") + 1], "linux/" + architecture)
                self.assertEqual(build[build.index("--build-arg") + 1], "BUILD_BASE=dcp-build-base:24.04-" + architecture)
                self.assertIn("--no-cache", build)
                self.assertEqual(build[build.index("-t") + 1], "test-platform")

    def test_base_image_refuses_missing_and_corrupt_cache_sidecars_before_build(self):
        for name in ("docker/scripts/build_base_image.sh", "scripts/build/dependencies.py",
                     "scripts/build/cache_lease.py", "VERSION", "conan/CONAN_VERSION"):
            target = self.root / name
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(ROOT / name, target)
        for name in ("docker/Dockerfile.build-base", "conanfile.py", "conan/profiles/amd64",
                     "conan/profiles/aarch64", "conan/recipes/brpc/all/conanfile.py"):
            target = self.root / name
            target.parent.mkdir(parents=True, exist_ok=True)
            target.touch()
        tools = self.root / "tools"
        tools.mkdir()
        record = self.root / "docker-calls.jsonl"
        docker = tools / "docker"
        docker.write_text('#!/usr/bin/env python3\nimport json,os,sys\n'
                          'with open(os.environ["DOCKER_CALLS"],"a") as f: f.write(json.dumps(sys.argv[1:])+"\\n")\n')
        docker.chmod(0o755)
        uname = tools / "uname"
        uname.write_text('#!/bin/sh\nprintf "x86_64\\n"\n')
        uname.chmod(0o755)
        version = (ROOT / "VERSION").read_text().strip()
        cache = self.root / f".cache/source/dcp_source_cache_v{version}_amd64_release.tgz"
        cache.parent.mkdir(parents=True)
        cache.write_bytes(b"cache-content")
        environment = dict(os.environ, PATH=str(tools) + os.pathsep + os.environ["PATH"],
                           DOCKER_CALLS=str(record))
        for sidecar in (None, "0" * 64 + "  " + cache.relative_to(self.root).as_posix() + "\n"):
            with self.subTest(sidecar=sidecar):
                if sidecar:
                    cache.with_suffix(".tgz.sha256").write_text(sidecar)
                record.unlink(missing_ok=True)
                result = subprocess.run(["bash", str(self.root / "docker/scripts/build_base_image.sh")],
                                        cwd=self.root, env=environment, capture_output=True, text=True)
                self.assertNotEqual(result.returncode, 0)
                calls = [json.loads(line) for line in record.read_text().splitlines()]
                self.assertFalse(any(command[:1] == ["build"] for command in calls))

    def test_docker_archive_publishes_only_complete_output_and_never_overwrites(self):
        tools = self.root / "tools"
        tools.mkdir()
        docker = tools / "docker"
        docker.write_text('#!/bin/sh\nprintf "archive-content"\n'
                          'if [ -n "${RACE_TARGET:-}" ]; then printf "foreign" > "$RACE_TARGET"; fi\n'
                          '[ "${FAIL_STAGE:-}" != docker ]\n')
        compressor = tools / "gzip"
        compressor.write_text('#!/bin/sh\nif [ "${FAIL_STAGE:-}" = gzip ]; then printf "partial"; exit 7; fi\n'
                              'exec "$REAL_GZIP"\n')
        for program in (docker, compressor):
            program.chmod(0o755)
        environment = dict(os.environ, PATH=str(tools) + os.pathsep + os.environ["PATH"], REAL_GZIP=shutil.which("gzip"))
        archive = self.root / "output/image.tar.gz"
        command = ["bash", str(ROOT / "docker/scripts/package.sh"), "test-image", str(archive)]
        for stage in ("docker", "gzip"):
            result = subprocess.run(command, env={**environment, "FAIL_STAGE": stage}, capture_output=True, text=True)
            self.assertNotEqual(result.returncode, 0)
            self.assertFalse(archive.exists())
            self.assertEqual(list(archive.parent.glob("*.pending.*")), [])
        result = subprocess.run(command, env=environment, capture_output=True, text=True)
        self.assertEqual(result.returncode, 0, result.stderr)
        with gzip.open(archive, "rb") as content:
            self.assertEqual(content.read(), b"archive-content")
        complete = archive.read_bytes()
        result = subprocess.run(command, env=environment, capture_output=True, text=True)
        self.assertNotEqual(result.returncode, 0)
        self.assertEqual(archive.read_bytes(), complete)
        archive.unlink()
        archive.symlink_to(self.root / "missing")
        self.assertNotEqual(subprocess.run(command, env=environment, capture_output=True).returncode, 0)
        self.assertTrue(archive.is_symlink())
        archive.unlink()
        result = subprocess.run(command, env={**environment, "RACE_TARGET": str(archive)}, capture_output=True, text=True)
        self.assertNotEqual(result.returncode, 0)
        self.assertEqual(archive.read_bytes(), b"foreign")
        self.assertEqual(list(archive.parent.glob("*.pending.*")), [])


    def test_standalone_ports_stay_reserved_outside_dynamic_connections_until_released(self):
        driver = load_module("dcp_standalone_ports", ROOT / "test/scripts/test_standalone_e2e.py")
        first, last = map(int, Path("/proc/sys/net/ipv4/ip_local_port_range").read_text().split())
        reservations = driver.reserve_ports(8)
        self.addCleanup(lambda: [listener.close() for listener in reservations.values()])
        self.assertEqual(len(reservations), 8)
        for port in reservations:
            self.assertFalse(first <= port <= last)
            with socket.socket() as listener, self.assertRaises(OSError):
                listener.bind(("127.0.0.1", port))
        released = next(iter(reservations))
        reservations.pop(released).close()
        with socket.socket() as listener:
            listener.bind(("127.0.0.1", released))

    def test_standalone_port_validation_and_exhaustion_release_reserved_sockets(self):
        driver = load_module("dcp_standalone_ports_failure", ROOT / "test/scripts/test_standalone_e2e.py")
        first, last = map(int, Path("/proc/sys/net/ipv4/ip_local_port_range").read_text().split())
        for port in (0, -1, 65536, first, last):
            with self.subTest(port=port), self.assertRaises(ValueError):
                driver.reserve_ports(1, port)
        with self.assertRaises(ValueError):
            driver.reserve_ports(0)
        listener = mock.Mock()
        with mock.patch.object(driver.Path, "read_text", return_value="10001 65535"), \
             mock.patch.object(driver.socket, "socket", return_value=listener):
            with self.assertRaisesRegex(RuntimeError, "无法在动态范围之外"):
                driver.reserve_ports(2)
        listener.bind.assert_called_once_with(("127.0.0.1", 10000))
        listener.close.assert_called_once()

    def test_standalone_cleanup_does_not_replace_original_startup_failure(self):
        driver = load_module("dcp_standalone_cleanup", ROOT / "test/scripts/test_standalone_e2e.py")
        build = self.root / "build"
        for name in ("bin/dcp_platform", "bin/dcp_plugin_model", "test/plugins/model/libtest_algo.so"):
            path = build / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.touch()
        arguments = driver.argparse.Namespace(build_dir=build, platform_bin=None, model_bin=None,
                                             mode="combined", workers=1, port=None, timeout=30)
        process = mock.Mock(args=["dcp_platform"], returncode=None, pid=os.getpid())
        process.poll.return_value = None
        process.wait.side_effect = OSError("模拟清理失败")
        with mock.patch.object(driver, "prepare_package", return_value=(self.root / "model", {})), \
             mock.patch.object(driver, "ProcessBoundaries") as boundaries, \
             mock.patch.object(driver.subprocess, "Popen", return_value=process), \
             mock.patch.object(driver, "wait_until", side_effect=RuntimeError("首次启动失败")), \
             mock.patch.object(driver.sys, "stderr") as errors:
            boundaries.return_value.start.return_value = process
            with self.assertRaisesRegex(RuntimeError, "首次启动失败"):
                driver.run(arguments, self.root)
        process.terminate.assert_called_once()
        self.assertTrue(any("原失败后的清理问题" in call.args[0] for call in errors.write.call_args_list))

    def test_arm_elf_check_rejects_host_and_truncated_artifacts(self):
        checker = load_module("dcp_arm_artifacts", ROOT / "scripts/ci/check-aarch64-artifacts.py")
        target = self.root / "target"
        header = bytearray(20)
        header[:6] = b"\x7fELF\x02\x01"
        header[18:20] = (183).to_bytes(2, "little")
        target.write_bytes(header)
        checker.require_aarch64(target)
        header[18:20] = (62).to_bytes(2, "little")
        target.write_bytes(header)
        with self.assertRaises(ValueError):
            checker.require_aarch64(target)
        target.write_bytes(header[:10])
        with self.assertRaises(ValueError):
            checker.require_aarch64(target)

    def test_arm_python_consumer_requires_existing_script(self):
        checker = load_module("dcp_arm_consumer_missing", ROOT / "scripts/ci/check-aarch64-artifacts.py")
        with self.assertRaises(FileNotFoundError):
            checker.verify_consumer(self.root / "missing.py")
        consumer = self.root / "consumer.cpp"
        consumer.write_text("int main() {}")
        with self.assertRaises(ValueError):
            checker.verify_consumer(consumer)

    def test_arm_python_consumer_records_isolated_execution_and_rejects_changes(self):
        checker = load_module("dcp_arm_consumer", ROOT / "scripts/ci/check-aarch64-artifacts.py")
        consumer = self.root / "consumer.py"
        consumer.write_text("print('标准库消费者')")
        with mock.patch.object(checker.subprocess, "run", return_value=mock.Mock(stdout="合同通过")) as runner:
            evidence = checker.verify_consumer(consumer)
            self.assertEqual(evidence["contract_output"], "合同通过")
            self.assertEqual(len(evidence["sha256"]), 64)
            self.assertEqual(runner.call_args.args[0][:3], [sys.executable, "-I", "-S"])

        def change_consumer(*_args, **_kwargs):
            consumer.write_text("print('变更后的消费者')")
            return mock.Mock(stdout="合同通过")

        with mock.patch.object(checker.subprocess, "run", side_effect=change_consumer), self.assertRaises(ValueError):
            checker.verify_consumer(consumer)

    def prepare_bootstrap(self):
        for name in ["scripts/build/dependencies.py", "scripts/build/cache_lease.py", "conan/CONAN_VERSION"]:
            target = self.root / name
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(ROOT / name, target)
        for name in ["brpc/all", "eigen"]:
            target = self.root / "conan/recipes" / name / "conanfile.py"
            target.parent.mkdir(parents=True)
            target.touch()
        binary = self.root / "bin/conan"
        binary.parent.mkdir()
        binary.write_text('#!/usr/bin/env python3\n'
                          'import json, os, sys\n'
                          'if sys.argv[1] == "--version":\n'
                          ' print("Conan version " + os.environ.get("FAKE_VERSION", "2.29.1"))\n'
                          'else:\n'
                          ' with open(os.environ["RECORD"], "a") as f: f.write(json.dumps(sys.argv[1:]) + "\\n")\n'
                          ' if os.environ.get("FAIL_RECIPE") and sys.argv[2].endswith(os.environ["FAIL_RECIPE"]): sys.exit(7)\n')
        binary.chmod(0o755)
        (self.root / "conan-home").mkdir()
        self.env = dict(os.environ, CONAN_HOME=str(self.root / "conan-home"), PATH=str(binary.parent) + os.pathsep + os.environ["PATH"],
                        DCP_USE_OFFLINE_ENV="0", RECORD=str(self.root / "calls.jsonl"))

    def bootstrap(self):
        return subprocess.run([sys.executable, str(self.root / "scripts/build/dependencies.py"), "prepare"],
                              env=self.env, capture_output=True, text=True, cwd=self.root)

    def calls(self):
        path = self.root / "calls.jsonl"
        return [json.loads(line) for line in path.read_text().splitlines()] if path.exists() else []

    def test_current_recipes_and_brpc_version(self):
        self.prepare_bootstrap()
        result = self.bootstrap()
        self.assertEqual(result.returncode, 0, result.stderr)
        calls = self.calls()
        self.assertEqual([Path(c[1]).relative_to(self.root / "conan/recipes").as_posix() for c in calls],
                         ["brpc/all", "eigen"])
        self.assertEqual(calls[0][2:], ["--version=1.18.0"])

    def test_brpc_rejects_mixed_protobuf_standard_and_preserves_toolchain_standard(self):
        # 配方测试不依赖系统安装 Conan；替换生成工具，执行真实校验和生成行为。
        toolchain = mock.Mock(variables={}, cache_variables={})
        cmake_tools = mock.Mock()
        cmake_tools.CMakeToolchain.return_value = toolchain
        modules = {
            "conan": mock.Mock(ConanFile=object),
            "conan.errors": mock.Mock(ConanException=RuntimeError, ConanInvalidConfiguration=ValueError),
            "conan.tools.cmake": cmake_tools,
            "conan.tools.files": mock.Mock(),
            "conan.tools.build": mock.Mock(),
        }
        with mock.patch.dict(sys.modules, modules):
            recipe = load_module("dcp_brpc_recipe_contract", ROOT / "conan/recipes/brpc/all/conanfile.py")
            consumer = mock.Mock(build_folder=str(self.root))
            protobuf = mock.Mock()
            consumer.dependencies.host = {"protobuf": protobuf}
            for standard in ("17", "20"):
                consumer.settings.compiler.cppstd = standard
                protobuf.info.settings.compiler.cppstd = standard
                recipe.BrpcConan.validate(consumer)
                recipe.BrpcConan.generate(consumer)
                self.assertNotIn("CMAKE_CXX_STANDARD", toolchain.variables)
                protobuf.info.settings.compiler.cppstd = "20" if standard == "17" else "17"
                with self.assertRaisesRegex(ValueError, "brpc 与 protobuf"):
                    recipe.BrpcConan.validate(consumer)

    def test_wrong_version_and_missing_recipe_fail_before_any_export(self):
        self.prepare_bootstrap()
        self.env["FAKE_VERSION"] = "2.9.3"
        self.assertNotEqual(self.bootstrap().returncode, 0)
        self.assertEqual(self.calls(), [])
        self.env.pop("FAKE_VERSION")
        (self.root / "conan/recipes/eigen/conanfile.py").unlink()
        self.assertNotEqual(self.bootstrap().returncode, 0)
        self.assertEqual(self.calls(), [])

    def test_export_failure_stops_without_preparing_later_recipes(self):
        self.prepare_bootstrap()
        self.env["FAIL_RECIPE"] = "eigen"
        self.assertEqual(self.bootstrap().returncode, 7)
        self.assertEqual(len(self.calls()), 2)

    def test_source_cache_keeps_binary_selection_and_version_filename(self):
        self.prepare_bootstrap()
        (self.root / "VERSION").write_text("2.2.0\n")
        binary = self.root / "bin/conan"
        with binary.open("a") as output:
            output.write('if sys.argv[1:3] == ["cache", "save"]:\n'
                         ' from pathlib import Path\n'
                         ' Path(next(a.split("=", 1)[1] for a in sys.argv if a.startswith("--file="))).write_bytes(b"fixture")\n')
        result = subprocess.run([sys.executable, str(self.root / "scripts/build/dependencies.py"), "source-cache"],
                                env=self.env, capture_output=True, text=True)
        self.assertEqual(result.returncode, 0, result.stderr)
        save = [call for call in self.calls() if call[:2] == ["cache", "save"]]
        self.assertEqual(save[0][2], "*:*")
        archive = self.root / ".cache/source/dcp_source_cache_v2.2.0_amd64_release.tgz"
        self.assertEqual(archive.read_bytes(), b"fixture")
        self.assertTrue(archive.with_suffix(".tgz.sha256").exists())
        relocated = self.root / "relocated"
        shutil.copytree(self.root / ".cache", relocated / ".cache")
        archive.unlink()
        checksum = Path(".cache/source") / archive.with_suffix(".tgz.sha256").name
        verified = subprocess.run(["sha256sum", "-c", str(checksum)], cwd=relocated,
                                  capture_output=True, text=True)
        self.assertEqual(verified.returncode, 0, verified.stderr)
        (relocated / ".cache/source" / archive.name).write_bytes(b"corrupted")
        rejected = subprocess.run(["sha256sum", "-c", str(checksum)], cwd=relocated,
                                  capture_output=True, text=True)
        self.assertNotEqual(rejected.returncode, 0)

    def test_version_uses_version_file_and_rejects_empty_or_expression(self):
        reader = load_module("dcp_dependencies_version", ROOT / "scripts/build/dependencies.py")
        (self.root / "conanfile.py").write_text("version = _read_version()")
        (self.root / "VERSION").write_text("2.2.0\n")
        self.assertEqual(reader.read_version(self.root), "2.2.0")
        for value in ["", "version = _read_version()", "2.2.0/name"]:
            (self.root / "VERSION").write_text(value)
            with self.assertRaises(ValueError):
                reader.read_version(self.root)

    def test_source_cache_failure_stops_and_preserves_preparation_directory(self):
        self.prepare_bootstrap()
        (self.root / "VERSION").write_text("2.2.0\n")
        marker = self.root / "build/cache-prep/preserve-on-failure"
        marker.parent.mkdir(parents=True)
        marker.write_text("保留失败现场")
        for failure, selection in (("install", str(self.root)), ("save", "save")):
            with self.subTest(failure=failure):
                self.env["FAIL_RECIPE"] = selection
                (self.root / "calls.jsonl").unlink(missing_ok=True)
                result = subprocess.run(
                    [sys.executable, str(self.root / "scripts/build/dependencies.py"),
                     "source-cache", "debug", "aarch64"], env=self.env, capture_output=True, text=True
                )
                self.assertEqual(result.returncode, 7, result.stdout + result.stderr)
                install = next(call for call in self.calls() if call[0] == "install")
                self.assertIn("build_type=Debug", install)
                self.assertIn(f"-pr={self.root / 'conan/profiles/aarch64'}", install)
                self.assertIn("--build=*", install)
                if failure == "install":
                    self.assertFalse(any(call[:2] == ["cache", "save"] for call in self.calls()))
                self.assertEqual(marker.read_text(), "保留失败现场")
                self.assertEqual(list((self.root / ".cache/source").iterdir()), [])

    def test_dependencies_cli_selects_one_operation_and_rejects_incomplete_input(self):
        dependencies = load_module("dcp_dependencies_cli", ROOT / "scripts/build/dependencies.py")
        with mock.patch.object(dependencies, "ROOT", self.root), \
             mock.patch.object(dependencies, "prepare_dependencies") as prepare, \
             mock.patch.object(dependencies, "prepare_source_cache") as source, \
             mock.patch.object(dependencies, "prepare_bundle") as bundle, \
             mock.patch.dict(os.environ, CONAN_HOME=str(self.root)):
            self.assertEqual(dependencies.main(["prepare", "--conan", "/selected/conan"]), 0)
            prepare.assert_called_once_with(self.root, "/selected/conan")
            source.assert_not_called()
            bundle.assert_not_called()
            self.assertEqual(dependencies.main(["source-cache", "DEBUG", "aarch64"]), 0)
            source.assert_called_once_with(self.root, "debug", "aarch64")
            self.assertEqual(dependencies.main(["offline-bundle", "--conan-home", "/prepared/cache"]), 0)
            bundle.assert_called_once_with(self.root, Path("/prepared/cache"), "conan")
            prepare.reset_mock()
            source.reset_mock()
            bundle.reset_mock()
            for arguments in ([], ["unknown"], ["source-cache", "prod"],
                              ["source-cache", "release", "unknown"], ["offline-bundle"]):
                with self.subTest(arguments=arguments), contextlib.redirect_stderr(io.StringIO()), \
                     self.assertRaises(SystemExit) as error:
                    dependencies.main(arguments)
                self.assertEqual(error.exception.code, 2)
            prepare.assert_not_called()
            source.assert_not_called()
            bundle.assert_not_called()
            (self.root / "VERSION").write_text("2.2.0\n")
            output = io.StringIO()
            with contextlib.redirect_stdout(output):
                self.assertEqual(dependencies.main(["version"]), 0)
            self.assertEqual(output.getvalue(), "2.2.0\n")
            prepare.assert_not_called()
            source.assert_not_called()
            bundle.assert_not_called()

    def test_package_cli_keeps_modes_and_rejects_invalid_arguments_before_packaging(self):
        package = load_module("dcp_package_cli", ROOT / "scripts/build/package.py")
        with mock.patch.object(package, "package") as package_action:
            for arguments, mode in (([], "release"), (["debug"], "debug"), (["release"], "release")):
                with self.subTest(arguments=arguments):
                    self.assertEqual(package.main(arguments), 0)
                    package_action.assert_called_once_with(mode)
                    package_action.reset_mock()
            for arguments, status in ((["-h"], 0), (["--help"], 0), (["debug", "extra"], 2),
                                      (["platform", "release"], 2), (["plugin", "acoustic", "release"], 2),
                                      (["unknown"], 2), (["--unknown"], 2)):
                output = io.StringIO()
                with self.subTest(arguments=arguments), contextlib.redirect_stdout(output), \
                     contextlib.redirect_stderr(output):
                    self.assertEqual(package.main(arguments), status)
                self.assertIn("用法" if status == 0 else "错误", output.getvalue())
                package_action.assert_not_called()

    def test_plugin_entrypoint_keeps_model_native_options_and_acoustic_yaml(self):
        runner = self.root / "tools/process_groups.py"
        runner.parent.mkdir()
        runner.write_text('import os,sys\nassert sys.argv[1] == "--run-configured"\nassert sys.argv[2] == "--"\n'
                          'command=sys.argv[sys.argv.index("--")+1:]\n'
                          'os.execvpe(command[0],command,os.environ)\n')
        config = self.root / "instance.yaml"
        config.touch()
        output = self.root / "invocation.json"
        for component, program in [("model", "dcp_plugin_model"), ("acoustic", "dcp_plugin_acoustic")]:
            binary = self.root / "plugins" / component / "bin" / program
            binary.parent.mkdir(parents=True)
            binary.write_text('#!/usr/bin/env python3\nimport json, os, sys\n'
                              'with open(os.environ["RECORD"], "w") as f: json.dump([os.getcwd(), sys.argv[1:]], f)\n')
            binary.chmod(0o755)
            arguments = [str(config), "--inspect"] if component == "model" else [str(config)]
            result = subprocess.run(["bash", str(ROOT / "docker/scripts/plugin-entrypoint.sh"), program, *arguments],
                                    env=dict(os.environ, DCP_INSTALL_ROOT=str(self.root), RECORD=str(output)),
                                    capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stderr)
            expected = [f"--config={config}", *arguments[1:]]
            self.assertEqual(json.loads(output.read_text()), [str(self.root), expected])
        for program in ("dcp_model_host", "dcp_acoustic", "dcp_model"):
            arguments = [str(config), "--inspect"] if component == "model" else [str(config)]
            result = subprocess.run(["bash", str(ROOT / "docker/scripts/plugin-entrypoint.sh"), program, *arguments],
                                    env=dict(os.environ, DCP_INSTALL_ROOT=str(self.root)), capture_output=True)
            self.assertEqual(result.returncode, 2)

    def test_model_zip_rejects_escape_symlink_and_missing_layout(self):
        models = load_module("dcp_docker_models", ROOT / "docker/scripts/build_models.py")
        for name in ["../escape", "/escape", "model_info.json"]:
            archive = self.root / "model.zip"
            with zipfile.ZipFile(archive, "w") as output:
                output.writestr(name, "{}")
            with self.assertRaises(ValueError):
                models.extract_model(archive, self.root / "extract")
        archive = self.root / "symlink.zip"
        with zipfile.ZipFile(archive, "w") as output:
            entry = zipfile.ZipInfo("link")
            entry.external_attr = 0o120777 << 16
            output.writestr(entry, "outside")
        with self.assertRaises(ValueError):
            models.extract_model(archive, self.root / "symlink-extract")

    def test_model_zip_valid_layout_and_file_capacity(self):
        models = load_module("dcp_docker_models", ROOT / "docker/scripts/build_models.py")
        archive = self.root / "valid.zip"
        with zipfile.ZipFile(archive, "w") as output:
            output.writestr("model/model_info.json", '{"name":"fixture"}')
            output.writestr("model/lib/library.so", "fixture")
        package = models.extract_model(archive, self.root / "valid")
        self.assertEqual(package, self.root / "valid/model")
        self.assertEqual((package / "lib/library.so").read_text(), "fixture")
        archive = self.root / "excessive.zip"
        with zipfile.ZipFile(archive, "w") as output:
            for index in range(4097):
                output.writestr(f"item{index}", "")
        with self.assertRaises(ValueError):
            models.extract_model(archive, self.root / "excessive")

    def test_enabled_testing_fails_for_missing_python_or_gtest(self):
        toolchain = ROOT / "build/debug/conan_toolchain.cmake"
        if not toolchain.exists():
            self.skipTest("专项 CMake 故障注入需要已配置 Debug 依赖")
        for key, option, message in [("python", "-DDCP_PYTHON3_EXECUTABLE=/dcp-missing-python", "python3"),
                                     ("gtest", "-DCMAKE_DISABLE_FIND_PACKAGE_GTest=TRUE", "GTest")]:
            result = subprocess.run(["cmake", "-S", str(ROOT), "-B", str(self.root / key), "-G", "Ninja",
                                     f"-DCMAKE_TOOLCHAIN_FILE={toolchain}", "-DCMAKE_BUILD_TYPE=Debug", "-DBUILD_TESTING=ON", option],
                                    capture_output=True, text=True)
            self.assertNotEqual(result.returncode, 0)
            self.assertIn(message, result.stdout + result.stderr)


class CiIsolationTest(unittest.TestCase):
    def setUp(self):
        self.runner = load_module("dcp_ci_isolation", ROOT / "scripts/ci/run-isolated-tests.py")

    def options(self, phase="launch"):
        return self.runner.argparse.Namespace(phase=phase, uid=1000, parent_network="net:parent",
            probe=False, mode="debug", test_arguments=["--", "--parallel", "2"])

    def test_workflow_uses_existing_isolated_entrypoint_without_removed_root_wrapper(self):
        workflow = (ROOT / ".github/workflows/ci.yml").read_text()
        self.assertNotIn("run_cgroup_tests.py", workflow)
        self.assertNotIn("sudo python3", workflow)
        commands = re.findall(r"run: python3 (scripts/ci/run-isolated-tests.py) (.+)", workflow)
        self.assertEqual(len(commands), 2)
        for path, _ in commands:
            self.assertTrue((ROOT / path).is_file())
        self.assertIn("iproute2 util-linux", workflow)

    def test_launch_rejects_root_before_starting_a_process(self):
        with mock.patch.object(self.runner.os, "getuid", return_value=0), \
             mock.patch.object(self.runner.subprocess, "run") as process:
            with self.assertRaisesRegex(ValueError, "普通UID"):
                self.runner.execute(self.options())
            process.assert_not_called()

    def test_launch_preserves_uid_and_requires_network_namespace_and_temporary_root(self):
        with mock.patch.object(self.runner.os, "getuid", return_value=1000), \
             mock.patch.object(self.runner.os, "readlink", return_value="net:parent"), \
             mock.patch.object(self.runner.shutil, "which", return_value="/usr/bin/tool"), \
             mock.patch.object(self.runner.subprocess, "run") as process:
            self.assertEqual(self.runner.execute(self.options()), 0)
            command = process.call_args.args[0]
            self.assertEqual(command[:4], ["unshare", "--map-current-user", "--net", "--keep-caps"])
            self.assertNotIn("--map-root-user", command)
            self.assertIn("1000", command)
            self.assertIn("TMPDIR", process.call_args.kwargs["env"])
            self.assertFalse(Path(process.call_args.kwargs["env"]["TMPDIR"]).exists())

    def test_network_phase_sets_loopback_then_removes_dac_capabilities(self):
        with mock.patch.object(self.runner, "verify_identity"), \
             mock.patch.object(self.runner.subprocess, "run") as process:
            self.runner.execute(self.options("network"))
            self.assertEqual(process.call_args_list[0].args[0], ["ip", "link", "set", "lo", "up"])
            command = process.call_args_list[1].args[0]
            self.assertEqual(command[:4], ["setpriv", "--ambient-caps=-all", "--inh-caps=-all",
                                         "--bounding-set=-dac_override,-dac_read_search"])

    def test_capabilities_and_identity_fail_closed(self):
        valid = "CapEff: 0\nCapBnd: 0\nCapInh: 0\nCapAmb: 0\n"
        self.runner.verify_capabilities(valid)
        for field in ("CapEff", "CapBnd", "CapInh", "CapAmb"):
            with self.subTest(field=field), self.assertRaises(ValueError):
                self.runner.verify_capabilities(valid.replace(field + ": 0", field + ": 2"))
        with self.assertRaises(ValueError):
            self.runner.verify_capabilities("")
        with mock.patch.object(self.runner.os, "getuid", return_value=1000), \
             mock.patch.object(self.runner.os, "readlink", return_value="net:parent"):
            with self.assertRaisesRegex(ValueError, "独立网络"):
                self.runner.verify_identity(self.options("execute"))


class CacheUseLeaseTest(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory(prefix="dcp-cache-lease-")
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)
        self.home = self.root / "conan-home"
        (self.home / "p").mkdir(parents=True)
        (self.home / "p/cache.sqlite3").touch()
        self.lease = load_module("cache_use_lease", ROOT / "scripts/build/cache_lease.py")

    def writer(self):
        return subprocess.run([sys.executable, "-c", """
import fcntl, sys
with open(sys.argv[1], "a+b") as lock:
    try:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
    except BlockingIOError:
        raise SystemExit(17)
""", str(self.home) + ".dcp-lease"], check=False).returncode

    def test_shared_use_allows_readers_and_excludes_restore_until_return(self):
        with self.lease.conan_cache_lease(self.home):
            with self.lease.conan_cache_lease(self.home):
                self.assertEqual(self.writer(), 17)
        self.assertEqual(self.writer(), 0)

    def test_existing_build_uses_actual_toolchain_home_and_persisted_metadata(self):
        build = self.root / "build"
        build.mkdir()
        (build / "conan_toolchain.cmake").write_text(
            f'list(PREPEND CMAKE_PREFIX_PATH "{self.home}/p/b/alpha/p/lib")')
        self.assertEqual(self.lease.cache_home(build), self.home)
        with mock.patch.dict(os.environ, CONAN_HOME=str(self.home)):
            self.lease.record(build)
        (build / "conan_toolchain.cmake").unlink()
        with self.lease.build_cache_lease(build):
            self.assertEqual(self.writer(), 17)
        self.assertEqual(self.writer(), 0)

    def test_existing_toolchain_still_requires_the_same_lease_while_home_is_absent(self):
        build = self.root / "build"
        build.mkdir()
        (build / "conan_toolchain.cmake").write_text(
            f'list(PREPEND CMAKE_PREFIX_PATH "{self.home}/p/b/alpha/p/lib")')
        self.home.rename(self.root / "previous-home")
        self.assertEqual(self.lease.cache_home(build), self.home)
        with self.assertRaisesRegex(ValueError, "已不存在"):
            with self.lease.build_cache_lease(build):
                self.fail("缺失home不能无租约进入消费者")
        (build / "dcp-cache-home.json").write_text('{"conan_home": ""}')
        with self.assertRaisesRegex(ValueError, "缺少有效"):
            self.lease.cache_home(build)

    def test_official_entrypoint_does_not_import_an_installed_same_name_build_package(self):
        foreign = self.root / "foreign/build"
        foreign.mkdir(parents=True)
        (foreign / "__init__.py").write_text('raise RuntimeError("不应选择第三方同名包")')
        result = subprocess.run([sys.executable, str(ROOT / "scripts/run_tests.py"), "--help"],
                                env=dict(os.environ, PYTHONPATH=str(foreign.parent)),
                                capture_output=True, text=True, timeout=5)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("scripts/run_tests.py", result.stdout)

    def test_inherited_lease_preserves_consumer_io_errors_and_the_parent_lease(self):
        with Path(str(self.home) + ".dcp-lease").open("a+b") as parent:
            fcntl.flock(parent, fcntl.LOCK_SH)
            with mock.patch.dict(os.environ, DCP_CONAN_LEASE_FD=str(parent.fileno()),
                                 DCP_CONAN_LEASE_HOME=str(self.home)):
                with self.assertRaisesRegex(OSError, "模拟消费失败"):
                    with self.lease.conan_cache_lease(self.home):
                        raise OSError("模拟消费失败")
            self.assertEqual(self.writer(), 17)
        self.assertEqual(self.writer(), 0)

    def test_invalid_lease_cli_fails_without_running_a_consumer(self):
        for arguments in ([], ["--run"], ["--run", str(self.root)], ["--run", str(self.root), "--"]):
            with self.subTest(arguments=arguments):
                result = subprocess.run([sys.executable, str(ROOT / "scripts/build/cache_lease.py"), *arguments],
                                        capture_output=True, text=True)
                self.assertEqual(result.returncode, 2)
                self.assertIn("缓存使用租约失败", result.stderr)

    def test_cli_keeps_use_lease_through_entire_consumer(self):
        build = self.root / "build"
        build.mkdir()
        (build / "dcp-cache-home.json").write_text(json.dumps({"conan_home": str(self.home)}))
        process = subprocess.Popen([sys.executable, str(ROOT / "scripts/build/cache_lease.py"),
            "--run", str(build), "--", sys.executable, "-u", "-c",
            'print("ready", flush=True); input()'], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
        try:
            self.assertEqual(process.stdout.readline().strip(), "ready")
            self.assertEqual(self.writer(), 17)
            process.communicate("\n", timeout=5)
            self.assertEqual(process.returncode, 0)
            self.assertEqual(self.writer(), 0)
        finally:
            if process.poll() is None:
                process.kill()
                process.communicate()


class BuildOutputTest(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory(prefix="dcp-build-output-")
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)
        for name in ("scripts/build.sh", "scripts/build/dependencies.py", "scripts/build/cache_lease.py", ".offline-env/cache-lease.sh", "conan/CONAN_VERSION"):
            target = self.root / name
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(ROOT / name, target)
        for name in ("brpc/all", "eigen"):
            recipe = self.root / "conan/recipes" / name / "conanfile.py"
            recipe.parent.mkdir(parents=True)
            recipe.touch()
        binary_dir = self.root / "bin"
        binary_dir.mkdir()
        self.record = self.root / "calls.jsonl"
        version = (ROOT / "conan/CONAN_VERSION").read_text().strip()
        (self.root / "conan-home").mkdir()
        self.env = dict(os.environ, CONAN_HOME=str(self.root / "conan-home"), PATH=str(binary_dir) + os.pathsep + os.environ["PATH"],
                        DCP_USE_OFFLINE_ENV="0", BUILD_OUTPUT_CALLS=str(self.record),
                        BUILD_OUTPUT_CONAN_VERSION=version, CONAN_LOG_LEVEL="trace")
        fake = '''#!/usr/bin/env python3
import json, os, sys
from pathlib import Path

tool = Path(sys.argv[0]).name
arguments = sys.argv[1:]
if tool == "conan" and arguments == ["--version"]:
    print("Conan version " + os.environ["BUILD_OUTPUT_CONAN_VERSION"])
    sys.exit(0)
level = os.environ.get("CONAN_LOG_LEVEL", "status")
with open(os.environ["BUILD_OUTPUT_CALLS"], "a") as output:
    output.write(json.dumps({"tool": tool, "arguments": arguments, "conan_level": level}) + "\\n")
if tool == "conan":
    action = arguments[0]
    if arguments == ["config", "home"]:
        if os.environ.get("BUILD_OUTPUT_FAIL_CONAN") == "config":
            raise SystemExit(7)
        if os.environ.get("BUILD_OUTPUT_EMPTY_HOME"):
            print("")
            raise SystemExit(0)
        home = Path(os.environ["BUILD_OUTPUT_CALLS"]).parent / "conan-home"
        home.mkdir(exist_ok=True)
        print(home)
        sys.exit(0)
    if level in ("trace", "debug", "verbose", "status", "notice"):
        print("CONAN_INFO_" + action, file=sys.stderr)
    print("CONAN_WARNING_" + action, file=sys.stderr)
    if action == "install":
        print("DEPENDENCY_COMPILER_WARNING", file=sys.stderr)
    if action == os.environ.get("BUILD_OUTPUT_FAIL_CONAN"):
        print("CONAN_FAILURE_" + action, file=sys.stderr)
        sys.exit(7)
elif "--build" in arguments:
    print("CMAKE_BUILD_PROGRESS")
    print("CMAKE_BUILD_WARNING", file=sys.stderr)
    if "--verbose" in arguments:
        print("CMAKE_BUILD_COMMAND")
else:
    if "--log-level=WARNING" not in arguments:
        print("CMAKE_CONFIGURE_INFO")
    print("CMAKE_CONFIGURE_WARNING", file=sys.stderr)
'''
        for name in ("conan", "cmake"):
            binary = binary_dir / name
            binary.write_text(fake)
            binary.chmod(0o755)

    def run_build(self, *arguments):
        return subprocess.run(["bash", str(self.root / "scripts/build.sh"), "debug", *arguments],
                              env=self.env, capture_output=True, text=True, cwd=self.root)

    def calls(self):
        return [json.loads(line) for line in self.record.read_text().splitlines()] if self.record.exists() else []

    def test_failed_or_empty_conan_home_does_not_lease_the_working_directory(self):
        self.env.pop("CONAN_HOME", None)
        for failure in ("BUILD_OUTPUT_FAIL_CONAN", "BUILD_OUTPUT_EMPTY_HOME"):
            with self.subTest(failure=failure):
                self.env.pop("BUILD_OUTPUT_FAIL_CONAN", None)
                self.env.pop("BUILD_OUTPUT_EMPTY_HOME", None)
                self.env[failure] = "config" if failure == "BUILD_OUTPUT_FAIL_CONAN" else "1"
                result = self.run_build()
                self.assertNotEqual(result.returncode, 0)
                self.assertIn("缓存目录", result.stderr)
                self.assertFalse(Path(str(self.root) + ".dcp-lease").exists())
                self.assertFalse((self.root / "build").exists())

    def test_default_output_suppresses_information_and_keeps_warnings(self):
        result = self.run_build()
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        output = result.stdout + result.stderr
        self.assertNotIn("CONAN_INFO_", output)
        self.assertNotIn("CMAKE_CONFIGURE_INFO", output)
        self.assertNotIn("CMAKE_BUILD_COMMAND", output)
        for warning in ("CONAN_WARNING_export", "CONAN_WARNING_install", "DEPENDENCY_COMPILER_WARNING",
                        "CMAKE_CONFIGURE_WARNING", "CMAKE_BUILD_WARNING"):
            self.assertIn(warning, output)
        self.assertEqual(sum(call["arguments"][:1] == ["export"] for call in self.calls()), 2)
        self.assertTrue(all(call["conan_level"] == "warning" for call in self.calls()))
        log = (self.root / "build/debug/conan-install.log").read_text()
        self.assertIn("CONAN_WARNING_install", log)
        self.assertIn("DEPENDENCY_COMPILER_WARNING", log)
        self.assertNotIn("CONAN_INFO_install", log)

    def test_existing_cache_missing_or_disabled_backend_rebuilds_but_conan_cache_is_preserved(self):
        build = self.root / "build/debug"
        for setting, preserved in (("CMAKE_BUILD_TYPE:STRING=Debug\n", False),
                                   ("DCP_USE_CONAN:BOOL=OFF\n", False),
                                   ("DCP_USE_CONAN:BOOL=ON\n", True)):
            with self.subTest(setting=setting):
                build.mkdir(parents=True, exist_ok=True)
                (build / "CMakeCache.txt").write_text(setting)
                marker = build / "existing-artifact"
                marker.write_text("只在既有 Conan 配置下保留")
                self.record.unlink(missing_ok=True)
                result = self.run_build()
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                self.assertEqual(marker.exists(), preserved)
                self.assertEqual("检测到非 Conan 旧 cache" in result.stdout, not preserved)
                self.assertTrue(any(call["arguments"][:1] == ["install"] for call in self.calls()))
                self.assertTrue(any("--build" in call["arguments"] for call in self.calls()))

    def test_prod_options_and_offline_flag_are_individual_argv_entries(self):
        self.env["DCP_OFFLINE"] = "1"
        result = self.run_build("prod")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        calls = self.calls()
        configure = next(call["arguments"] for call in calls if call["tool"] == "cmake" and "--build" not in call["arguments"])
        self.assertIn("-DBUILD_TESTING=OFF", configure)
        self.assertIn("-DCMAKE_EXE_LINKER_FLAGS=-pthread", configure)
        self.assertNotIn("-DBUILD_TESTING=OFF -DCMAKE_EXE_LINKER_FLAGS=-pthread", configure)
        install = next(call["arguments"] for call in calls if call["arguments"][:1] == ["install"])
        self.assertEqual(install.count("--no-remote"), 1)
        self.assertTrue(all(argument for call in calls for argument in call["arguments"]))

    def test_verbose_aliases_show_dependency_configuration_and_build_details(self):
        for option in ("-v", "--verbose"):
            with self.subTest(option=option):
                self.record.unlink(missing_ok=True)
                result = self.run_build(option)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                output = result.stdout + result.stderr
                for detail in ("CONAN_INFO_export", "CONAN_INFO_install", "CMAKE_CONFIGURE_INFO",
                               "CMAKE_BUILD_COMMAND"):
                    self.assertIn(detail, output)
                self.assertTrue(all(call["conan_level"] == "status" for call in self.calls()))
                self.assertIn("CONAN_INFO_install", (self.root / "build/debug/conan-install.log").read_text())

    def test_install_failure_preserves_log_and_stops_before_cmake(self):
        self.env["BUILD_OUTPUT_FAIL_CONAN"] = "install"
        result = self.run_build()
        self.assertNotEqual(result.returncode, 0)
        calls = self.calls()
        self.assertTrue(any(call["arguments"][0] == "install" for call in calls))
        self.assertTrue(all(call["tool"] == "conan" for call in calls))
        log = (self.root / "build/debug/conan-install.log").read_text()
        self.assertIn("CONAN_WARNING_install", log)
        self.assertIn("CONAN_FAILURE_install", log)
        self.assertIn("CONAN_FAILURE_install", result.stdout + result.stderr)

    def test_export_failure_stops_before_install_and_cmake(self):
        self.env["BUILD_OUTPUT_FAIL_CONAN"] = "export"
        result = self.run_build()
        self.assertNotEqual(result.returncode, 0)
        self.assertEqual([(call["tool"], call["arguments"][0]) for call in self.calls()], [("conan", "export")])
        self.assertIn("CONAN_FAILURE_export", result.stdout + result.stderr)
        self.assertFalse((self.root / "build/debug/conan-install.log").exists())

    def test_fresh_build_bootstraps_and_consumes_offline_home_profiles(self):
        """新目录没有缓存时，构建入口先调用自举并消费其导出的完整环境。"""
        bootstrap = self.root / ".offline-env/bootstrap.sh"
        bootstrap.parent.mkdir(exist_ok=True)
        bootstrap.write_text('export CONAN_HOME="${ROOT_DIR}/.offline-env/conan-home-v2"\n'
                             'mkdir -p "${CONAN_HOME}"\n'
                             'export DCP_OFFLINE=1\n'
                             'export DCP_CONAN_HOST_PROFILE="${CONAN_HOME}/profiles/dcp-offline"\n'
                             'export DCP_CONAN_BUILD_PROFILE="${CONAN_HOME}/profiles/dcp-offline"\n'
                             'printf \'%s\\n\' \'{"tool":"bootstrap"}\' >> "${BUILD_OUTPUT_CALLS}"\n'
                             'python3 "${ROOT_DIR}/scripts/build/dependencies.py" prepare\n')
        self.env["DCP_USE_OFFLINE_ENV"] = "1"
        self.assertFalse((bootstrap.parent / "conan-home-v2").exists())
        result = self.run_build()
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        calls = self.calls()
        self.assertEqual(calls[0]["tool"], "bootstrap")
        self.assertEqual(sum(call.get("arguments", [])[:1] == ["export"] for call in calls), 2)
        install = next(call for call in calls if call.get("arguments", [])[:1] == ["install"])
        profile = bootstrap.parent / "conan-home-v2/profiles/dcp-offline"
        self.assertIn("--no-remote", install["arguments"])
        self.assertIn(f"-pr:h={profile}", install["arguments"])
        self.assertIn(f"-pr:b={profile}", install["arguments"])

    def test_explicit_cache_restore_registers_recipes_once_after_restore(self):
        cache = self.root / "dependencies.tgz"
        cache.touch()
        self.env["DCP_USE_OFFLINE_ENV"] = "1"
        result = self.run_build("--cache-restore", str(cache))
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        conan = [call["arguments"] for call in self.calls() if call["tool"] == "conan"]
        self.assertEqual([arguments[0] for arguments in conan], ["cache", "export", "export", "install"])
        self.assertEqual(conan[0], ["cache", "restore", str(cache)])

    def test_cache_checksum_follows_selected_archive_after_relocation(self):
        cache = self.root / "relocated dependencies.tgz"
        cache.write_bytes(b"complete cache")
        checksum = hashlib.sha256(cache.read_bytes()).hexdigest()
        Path(str(cache) + ".sha256").write_text(f"{checksum}  .cache/source/original.tgz\n")
        result = self.run_build("--cache-restore", str(cache))
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertEqual(self.calls()[0]["arguments"], ["cache", "restore", str(cache)])

    def test_cache_checksum_rejects_selected_corruption_even_if_recorded_file_is_intact(self):
        original = self.root / "original.tgz"
        original.write_bytes(b"complete cache")
        cache = self.root / "corrupt.tgz"
        cache.write_bytes(b"incomplete cache")
        checksum = hashlib.sha256(original.read_bytes()).hexdigest()
        sidecar = Path(str(cache) + ".sha256")
        for content in (f"{checksum}  {original}\n", "not-a-sha256  original.tgz\n",
                        f"{checksum}  original.tgz\n{checksum}  second.tgz\n"):
            with self.subTest(content=content):
                self.record.unlink(missing_ok=True)
                sidecar.write_text(content)
                result = self.run_build("--cache-restore", str(cache))
                self.assertNotEqual(result.returncode, 0)
                self.assertIn("sha256 校验失败", result.stdout + result.stderr)
                self.assertEqual(self.calls(), [])

    def test_build_parallelism_applies_to_dependencies_and_project(self):
        self.env["DCP_BUILD_JOBS"] = "3"
        result = self.run_build()
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        install = next(call for call in self.calls() if call["arguments"][:1] == ["install"])
        self.assertIn("-c:h=tools.build:jobs=3", install["arguments"])
        self.assertIn("-c:b=tools.build:jobs=3", install["arguments"])
        compilation = next(call for call in self.calls() if "--build" in call["arguments"])
        self.assertIn("-j3", compilation["arguments"])

    def test_invalid_parallelism_fails_before_dependency_changes(self):
        for value in ("0", "-1", "3.5", "abc"):
            with self.subTest(value=value):
                self.env["DCP_BUILD_JOBS"] = value
                result = self.run_build()
                self.assertNotEqual(result.returncode, 0)
                self.assertIn("DCP_BUILD_JOBS", result.stderr)
                self.assertEqual(self.calls(), [])


if __name__ == "__main__":
    unittest.main()
