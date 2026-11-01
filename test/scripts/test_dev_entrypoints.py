#!/usr/bin/env python3
"""在隔离目录验证开发入口、参数、失败路径和已有用户资源保留。"""

import os
from pathlib import Path
import gzip
import hashlib
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]


class DevEntryPointTest(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory(prefix="dcp-dev-entry-")
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)
        (self.root / "scripts/dev").mkdir(parents=True)
        for name in ("setup-host-env.sh", "run.sh"):
            shutil.copy2(ROOT / "scripts/dev" / name, self.root / "scripts/dev" / name)
        # 本组只验证 shell 接线；内核边界由 test_process_groups 的真实专项验证。
        runner = self.root / "scripts/deploy/process_groups.py"
        runner.parent.mkdir()
        runner.write_text('import os,pathlib,sys\n'
                          'assert sys.argv[1] == "--run-configured"\nassert sys.argv[2] == "--"\n'
                          'pathlib.Path(__file__).with_suffix(".called").touch()\n'
                          'command=sys.argv[sys.argv.index("--")+1:]\n'
                          'os.execvpe(command[0],command,os.environ)\n')
        self.environment = dict(os.environ, LD_LIBRARY_PATH="/existing-library")

    def configure(self, mode="debug"):
        build = self.root / "build" / mode
        build.mkdir(parents=True)
        (build / "conanrun.sh").write_text('export LD_LIBRARY_PATH="/configured-library"\n')
        config = self.root / "instance.yaml"
        config.write_text("实例配置由正式程序读取")
        return build, config

    def execute(self, *arguments):
        return subprocess.run(list(map(str, arguments)), cwd=self.root, env=self.environment,
                              capture_output=True, text=True, timeout=5)

    def program(self, path):
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text('#!/usr/bin/env bash\nprintf "配置=%s\\n" "$@"\nprintf "目录=%s\\n" "$PWD"\n')
        path.chmod(0o755)

    def test_missing_build_and_invalid_mode_fail_before_creating_runtime(self):
        script = self.root / "scripts/dev/setup-host-env.sh"
        self.assertEqual(self.execute("bash", script, "unknown").returncode, 2)
        self.assertEqual(self.execute("bash", script, "debug").returncode, 1)
        self.assertFalse((self.root / "runtime").exists())

    def test_prepare_preserves_files_links_and_config_without_scanning_plugins(self):
        build, _ = self.configure()
        runtime = self.root / "runtime"
        (runtime / "plugins/user-package").mkdir(parents=True)
        user = runtime / "plugins/user-package/model_info.json"
        user.write_text("用户算法")
        config = runtime / "configuration.yaml"
        config.write_text("用户配置")
        link = runtime / "plugins/borrowed"
        link.symlink_to(user)
        command = 'source "$1" debug; printf "环境=%s\\n" "$LD_LIBRARY_PATH"; printf "目录=%s\\n" "$PWD"'
        result = self.execute("bash", "-c", command, "bash", self.root / "scripts/dev/setup-host-env.sh")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn(str(build / "lib"), result.stdout)
        self.assertIn("/configured-library", result.stdout)
        self.assertIn("/existing-library", result.stdout)
        self.assertIn("目录=" + str(runtime), result.stdout)
        self.assertEqual(user.read_text(), "用户算法")
        self.assertEqual(config.read_text(), "用户配置")
        self.assertEqual(link.readlink(), user)
        self.assertFalse((runtime / "libexec").exists())

    def test_explicit_platform_config_and_plugin_execute_formal_programs(self):
        build, config = self.configure()
        self.program(build / "bin/dcp_platform")
        self.program(build / "bin/dcp_plugin_model")
        self.program(build / "bin/dcp_plugin_acoustic")
        for program in ("dcp_platform", "dcp_plugin_acoustic"):
            with self.subTest(program=program):
                result = self.execute("bash", self.root / "scripts/dev/run.sh", program, "debug", config)
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertIn("配置=--config=" + str(config), result.stdout)
                self.assertIn("目录=" + str(self.root / "runtime"), result.stdout)
                self.assertTrue((self.root / "scripts/deploy/process_groups.called").exists())
        result = self.execute("bash", self.root / "scripts/dev/run.sh", "dcp_plugin_model", "debug", config, "--describe_config")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("配置=--config=" + str(config), result.stdout)
        self.assertIn("配置=--describe_config", result.stdout)

    def test_old_program_and_missing_config_are_rejected(self):
        build, config = self.configure()
        self.program(build / "bin/dcp_plugin_model")
        self.program(build / "bin/dcp_plugin_acoustic")
        script = self.root / "scripts/dev/run.sh"
        for program in ("dcp_plugin_host", "dcp_acoustic", "dcp_model"):
            self.assertEqual(self.execute("bash", script, program, "debug", config).returncode, 2)
        self.assertEqual(self.execute("bash", script, "dcp_plugin_model").returncode, 2)
        self.assertEqual(self.execute("bash", script, "dcp_plugin_model", "unknown", config).returncode, 2)
        self.assertEqual(self.execute("bash", script, "dcp_plugin_acoustic", "debug", self.root / "missing.yaml").returncode, 1)
        self.assertEqual(self.execute("bash", script, "dcp_plugin_model", "debug", self.root / "missing.yaml").returncode, 1)
        self.assertFalse((self.root / "runtime").exists())

    def test_omitted_mode_uses_debug_and_resolves_relative_config_for_each_program(self):
        build, config = self.configure()
        for program in ("dcp_platform", "dcp_plugin_acoustic"):
            with self.subTest(program=program):
                self.program(build / "bin" / program)
                result = self.execute("bash", self.root / "scripts/dev/run.sh", program, config.name)
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertIn("配置=--config=" + str(config), result.stdout)
                self.assertIn("目录=" + str(self.root / "runtime"), result.stdout)
        self.program(build / "bin/dcp_plugin_model")
        arguments = [str(config), "--verify"]
        result = self.execute("bash", self.root / "scripts/dev/run.sh", "dcp_plugin_model", *arguments)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("配置=--config=" + str(config), result.stdout)
        self.assertIn("配置=--verify", result.stdout)
        self.assertIn("目录=" + str(self.root / "runtime"), result.stdout)

    def test_excess_arguments_and_misplaced_or_invalid_modes_fail_before_runtime_creation(self):
        _, config = self.configure()
        script = self.root / "scripts/dev/run.sh"
        for arguments in (("dcp_plugin_model", "unknown", config), ("dcp_plugin_model", config, "release"),
                          ("dcp_plugin_model", "debug", config, "extra"),
                          ("dcp_plugin_acoustic", "debug", config, "extra"),
                          ("dcp_plugin_acoustic", config, "release"), ()):
            with self.subTest(arguments=arguments):
                self.assertEqual(self.execute("bash", script, *arguments).returncode, 2)
                self.assertFalse((self.root / "runtime").exists())

    def test_platform_defaults_and_release_mode(self):
        for mode in ("debug", "release"):
            with self.subTest(mode=mode):
                build, _ = self.configure(mode)
                config = build / "generated/config/platform.yaml"
                config.parent.mkdir(parents=True)
                config.write_text("构建生成的默认 Platform 配置")
                self.program(build / "bin/dcp_platform")
                arguments = [] if mode == "debug" else [mode]
                result = self.execute("bash", self.root / "scripts/dev/run.sh", "dcp_platform", *arguments)
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertIn("配置=--config=" + str(config), result.stdout)
                self.assertIn("目录=" + str(self.root / "runtime"), result.stdout)

    def test_launcher_rejects_runtime_link_and_resolves_config_before_changing_directory(self):
        build, config = self.configure()
        self.program(build / "bin/dcp_plugin_acoustic")
        script = self.root / "scripts/dev/run.sh"
        result = self.execute("bash", script, "dcp_plugin_acoustic", "debug", config.name)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("配置=--config=" + str(config), result.stdout)
        shutil.rmtree(self.root / "runtime")
        external = self.root / "external"
        external.mkdir()
        (self.root / "runtime").symlink_to(external)
        result = self.execute("bash", script, "dcp_plugin_acoustic", "debug", config)
        self.assertNotEqual(result.returncode, 0)
        self.assertEqual(list(external.iterdir()), [])
        self.program(build / "bin/dcp_plugin_model")
        result = self.execute("bash", script, "dcp_plugin_model", "debug", config)
        self.assertNotEqual(result.returncode, 0)
        self.assertEqual(list(external.iterdir()), [])

    def test_runtime_root_link_is_rejected_without_touching_external_data(self):
        self.configure()
        external = self.root / "external"
        external.mkdir()
        (external / "user.txt").write_text("用户内容")
        (self.root / "runtime").symlink_to(external)
        result = self.execute("bash", self.root / "scripts/dev/setup-host-env.sh")
        self.assertNotEqual(result.returncode, 0)
        self.assertEqual(list(external.iterdir()), [external / "user.txt"])

    def test_base_image_archive_reuses_atomic_publication_and_checks_before_build(self):
        scripts = self.root / "docker/scripts"
        scripts.mkdir(parents=True)
        for name in ("build_base_image.sh", "package.sh"):
            shutil.copy2(ROOT / "docker/scripts" / name, scripts / name)
        for name in ("docker/Dockerfile.build-base", "conanfile.py", "conan/profiles/amd64",
                     "conan/profiles/aarch64", "conan/recipes/brpc/all/conanfile.py"):
            target = self.root / name
            target.parent.mkdir(parents=True, exist_ok=True)
            target.touch()
        dependencies = self.root / "scripts/build/dependencies.py"
        dependencies.parent.mkdir(parents=True)
        dependencies.write_text('print("1.0.0")\n')
        cache = self.root / ".cache/source/dcp_source_cache_v1.0.0_amd64_release.tgz"
        cache.parent.mkdir(parents=True)
        cache_bytes = b"source-cache-fixture"
        cache.write_bytes(cache_bytes)
        tools = self.root / "tools"
        tools.mkdir()
        (tools / "uname").write_text('#!/bin/sh\nprintf "x86_64\\n"\n')
        docker = tools / "docker"
        docker.write_text('#!/bin/sh\nprintf "%s\\n" "$*" >> "$DOCKER_CALLS"\n'
                          'if [ "$1" = build ] && [ "${RACE_STAGE:-}" = build ]; then '
                          'printf "foreign" > "$ARCHIVE_TARGET"; fi\n'
                          'if [ "$1" = save ]; then\n'
                          ' printf "image-content"\n'
                          ' if [ "${RACE_STAGE:-}" = save ]; then printf "foreign" > "$ARCHIVE_TARGET"; fi\n'
                          ' [ "${FAIL_STAGE:-}" != save ] || exit 7\n'
                          'fi\n')
        for program in (docker, tools / "uname"):
            program.chmod(0o755)
        calls = self.root / "docker-calls"
        caller = self.root / "caller"
        caller.mkdir()
        environment = dict(self.environment, PATH=str(tools) + os.pathsep + os.environ["PATH"],
                           DOCKER_CALLS=str(calls))

        def run(*arguments, **extra):
            return subprocess.run(["bash", str(scripts / "build_base_image.sh"), *arguments], cwd=caller,
                                  env={**environment, **extra}, capture_output=True, text=True, timeout=5)

        default = self.root / "docker/images/dcp-build-base-24.04-amd64.tar.gz"
        default.parent.mkdir()
        default.write_bytes(b"previous-complete-image")
        rejected = run()
        self.assertNotEqual(rejected.returncode, 0)
        self.assertEqual(default.read_bytes(), b"previous-complete-image")
        self.assertFalse(calls.exists())
        self.assertEqual(run("--output").returncode, 2)
        output = caller / "exports/new-image.tar.gz"
        missing_checksum = run("--output", str(output))
        self.assertNotEqual(missing_checksum.returncode, 0)
        self.assertIn("缓存缺少 SHA256 校验文件", missing_checksum.stderr)
        self.assertFalse(output.exists())
        self.assertNotIn("build ", calls.read_text())
        checksum = hashlib.sha256(cache_bytes).hexdigest()
        Path(str(cache) + ".sha256").write_text(f"{checksum}  {cache.relative_to(self.root).as_posix()}\n")
        cache.write_bytes(b"tampered-source-cache")
        tampered = run("--output", str(output))
        self.assertNotEqual(tampered.returncode, 0)
        self.assertFalse(output.exists())
        self.assertNotIn("build ", calls.read_text())
        cache.write_bytes(cache_bytes)
        failed = run("--output", "exports/new-image.tar.gz", FAIL_STAGE="save")
        self.assertNotEqual(failed.returncode, 0)
        self.assertFalse(output.exists())
        self.assertEqual(list(output.parent.glob("*.pending.*")), [])
        success = run("--tag", "custom-image", "--output", "exports/new-image.tar.gz")
        self.assertEqual(success.returncode, 0, success.stderr)
        with gzip.open(output, "rb") as archive:
            self.assertEqual(archive.read(), b"image-content")
        self.assertIn("save custom-image", calls.read_text())
        for stage in ("build", "save"):
            with self.subTest(race_stage=stage):
                output.unlink()
                calls.unlink()
                competed = run("--output", str(output), RACE_STAGE=stage, ARCHIVE_TARGET=str(output))
                self.assertNotEqual(competed.returncode, 0)
                self.assertEqual(output.read_bytes(), b"foreign")
                self.assertEqual(list(output.parent.glob("*.pending.*")), [])
                if stage == "build":
                    self.assertNotIn("save ", calls.read_text())


if __name__ == "__main__":
    unittest.main()
