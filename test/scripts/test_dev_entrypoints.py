#!/usr/bin/env python3
"""在隔离目录验证开发入口、参数、失败路径和已有用户资源保留。"""

import os
from pathlib import Path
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
        arguments = ["--model_dir=/external/package", "--plugin_db=/external/plugin.db",
                     "--instance_name=model01", "--listen_endpoint=127.0.0.1:8740",
                     "--advertise_endpoint=127.0.0.1:8740", "--platform_endpoint=127.0.0.1:8720"]
        result = self.execute("bash", self.root / "scripts/dev/run.sh", "dcp_plugin_model", "debug", *arguments)
        self.assertEqual(result.returncode, 0, result.stderr)
        for argument in arguments:
            self.assertIn("配置=" + argument, result.stdout)
        self.assertNotIn("--config", result.stdout)
        self.assertIn("目录=" + str(self.root / "runtime"), result.stdout)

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
        self.assertEqual(self.execute("bash", script, "dcp_plugin_model", "debug", config).returncode, 2)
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
        arguments = ["--model_dir=external-package", "--plugin_db=plugin.db", "--verify"]
        result = self.execute("bash", self.root / "scripts/dev/run.sh", "dcp_plugin_model", *arguments)
        self.assertEqual(result.returncode, 0, result.stderr)
        for argument in arguments:
            self.assertIn("配置=" + argument, result.stdout)
        self.assertNotIn("--config", result.stdout)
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
        config = self.root / "config/platform.yaml"
        config.parent.mkdir()
        config.write_text("默认 Platform 配置")
        for mode in ("debug", "release"):
            with self.subTest(mode=mode):
                build, _ = self.configure(mode)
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
        result = self.execute("bash", script, "dcp_plugin_model", "debug", "--model_dir=external-package",
                              "--plugin_db=plugin.db")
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


if __name__ == "__main__":
    unittest.main()
