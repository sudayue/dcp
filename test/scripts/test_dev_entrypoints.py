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
        for name in ("setup-host-env.sh", "run-platform.sh", "run-plugin.sh"):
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
        commands = [(self.root / "scripts/dev/run-platform.sh", "debug", config),
                    (self.root / "scripts/dev/run-plugin.sh", "dcp_plugin_model", config, "debug")]
        for arguments in commands:
            with self.subTest(script=arguments[0].name):
                result = self.execute("bash", *arguments)
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertIn("配置=--config=" + str(config), result.stdout)
                self.assertIn("目录=" + str(self.root / "runtime"), result.stdout)

    def test_old_program_and_missing_config_are_rejected(self):
        build, config = self.configure()
        self.program(build / "bin/dcp_plugin_model")
        script = self.root / "scripts/dev/run-plugin.sh"
        for program in ("dcp_plugin_host", "dcp_acoustic", "dcp_model"):
            self.assertEqual(self.execute("bash", script, program, config).returncode, 2)
        self.assertEqual(self.execute("bash", script, "dcp_plugin_model", self.root / "missing.yaml").returncode, 1)
        self.assertFalse((self.root / "runtime").exists())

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
