#!/usr/bin/env python3
"""正式包内容与安装升级行为验收测试。"""

import os
import pathlib
import sqlite3
import subprocess
import tarfile
import tempfile
import unittest


ROOT_DIRECTORY = pathlib.Path(__file__).resolve().parents[2]
BUILD_DIRECTORY = ROOT_DIRECTORY / "build" / "debug"
DIST_DIRECTORY = ROOT_DIRECTORY / "build" / "dist"
FORBIDDEN_NAMES = {
    "PROPOGATION.json",
    "plugin_schema.sql",
    "plugin_data.sql",
    "extract-plugins.sh",
    "plugin_runtime.db",
    "dcp_plugin_host",
    "dcp_model_manager",
    "model-manager-ctl",
    "demo_model",
}


class PackageInstallTest(unittest.TestCase):
    """验证两种正式包和 Standalone 安装升级契约。"""

    @classmethod
    def setUpClass(cls):
        if not BUILD_DIRECTORY.is_dir():
            raise unittest.SkipTest("缺少 Debug 构建目录")
        subprocess.run(
            [str(ROOT_DIRECTORY / "scripts" / "build" / "package.sh"), "distributed", "debug"],
            cwd=ROOT_DIRECTORY,
            check=True,
        )
        subprocess.run(
            [str(ROOT_DIRECTORY / "scripts" / "build" / "package.sh"), "standalone", "debug"],
            cwd=ROOT_DIRECTORY,
            check=True,
        )

    def setUp(self):
        self.temporary_directory = tempfile.TemporaryDirectory(prefix="dcp_package_install_")
        self.addCleanup(self.temporary_directory.cleanup)
        self.temp_path = pathlib.Path(self.temporary_directory.name)

    def _find_package(self, prefix):
        packages = sorted(DIST_DIRECTORY.glob(f"{prefix}*.tar.gz"))
        self.assertTrue(packages, f"未找到发布包: {prefix}")
        return packages[-1]

    def _extract_package(self, package_path):
        with tarfile.open(package_path, "r:gz") as archive:
            archive.extractall(self.temp_path, filter="data")
        roots = [path for path in self.temp_path.iterdir() if path.is_dir()]
        self.assertEqual(1, len(roots))
        return roots[0]

    def _assert_package_contract(self, package_path, core_binaries):
        with tarfile.open(package_path, "r:gz") as archive:
            members = [pathlib.PurePosixPath(member.name) for member in archive.getmembers()]
        relative_members = [pathlib.PurePosixPath(*member.parts[1:]) for member in members if len(member.parts) > 1]
        member_strings = {str(member) for member in relative_members}

        for binary in core_binaries:
            self.assertIn(f"bin/{binary}", member_strings)
        self.assertIn("data/plugin.db", member_strings)
        self.assertIn("plugins/models/bin/dcp_model_host", member_strings)
        self.assertIn("plugins/models/bin/dcp-model-ctl", member_strings)
        self.assertIn("plugins/models/installed", member_strings)
        self.assertIn("plugins/models/logs", member_strings)
        self.assertIn("plugins/models/run", member_strings)
        for member in relative_members:
            self.assertFalse(FORBIDDEN_NAMES.intersection(member.parts), f"发布包含禁止内容: {member}")
            self.assertFalse(str(member).endswith(".zip"), f"发布包含 ZIP: {member}")

    def test_release_packages_contain_only_final_model_runtime(self):
        """两种包均包含最终 ModelHost 结构且排除旧内容。"""
        self._assert_package_contract(self._find_package("dcp-1.0.0-debug-"), {"dcp_master", "dcp_worker"})
        self._assert_package_contract(
            self._find_package("dcp-standalone-1.0.0-debug-"), {"dcp_standalone"}
        )

    def test_fresh_install_preserves_authority_database_on_upgrade(self):
        """新装复制权威库，升级保留现场记录且不预创建运行库。"""
        package_root = self._extract_package(self._find_package("dcp-standalone-1.0.0-debug-"))
        install_prefix = self.temp_path / "install prefix"
        install_command = [str(package_root / "install.sh"), "--prefix", str(install_prefix)]
        subprocess.run(install_command, cwd=package_root, check=True)

        authority_database = install_prefix / "data" / "plugin.db"
        self.assertTrue(authority_database.is_file())
        self.assertFalse((install_prefix / "data" / "plugin_runtime.db").exists())
        with sqlite3.connect(authority_database) as database:
            self.assertEqual(13, database.execute("SELECT COUNT(*) FROM model_info").fetchone()[0])
            database.execute(
                "INSERT INTO plugin_info(id, type, name, version) VALUES(100, 'model', '现场模型', '1.0')"
            )
            database.execute("INSERT INTO model_info(plugin_id, function_type) VALUES(100, 'CUSTOM')")

        subprocess.run(install_command + ["--force"], cwd=package_root, check=True)
        with sqlite3.connect(authority_database) as database:
            self.assertEqual("现场模型", database.execute("SELECT name FROM plugin_info WHERE id=100").fetchone()[0])
            self.assertEqual("ok", database.execute("PRAGMA integrity_check").fetchone()[0])


if __name__ == "__main__":
    unittest.main()
