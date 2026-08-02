#!/usr/bin/env python3
"""正式包内容与安装升级行为验收测试。

F12 验收确认：本测试在最终验收中通过。
"""

import os
import pathlib
import socket
import sqlite3
import subprocess
import tarfile
import tempfile
import time
import unittest


ROOT_DIRECTORY = pathlib.Path(__file__).resolve().parents[2]
BUILD_DIRECTORY = ROOT_DIRECTORY / "build" / "debug"
DIST_DIRECTORY = ROOT_DIRECTORY / "build" / "dist"
DCP_VERSION = (ROOT_DIRECTORY / "VERSION").read_text().strip()
FORBIDDEN_NAMES = {
    "PROPOGATION.json",
    "plugin_schema.sql",
    "plugin_data.sql",
    "extract-plugins.sh",
    "plugin_runtime.db",
    "dcp_plugin_host",
    "dcp_model_manager",
    "model-manager-ctl",
    "dcp-model-ctl",
    "dcp-plugins",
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
        self.assertIn("migrate-plugin-db.py", member_strings)
        self.assertIn("migrations/002_to_003.sql", member_strings)
        self.assertIn("plugins/models/installed", member_strings)
        self.assertIn("plugins/models/logs", member_strings)
        self.assertIn("plugins/models/run", member_strings)
        for member in relative_members:
            self.assertFalse(FORBIDDEN_NAMES.intersection(member.parts), f"发布包含禁止内容: {member}")
            self.assertFalse(str(member).endswith(".zip"), f"发布包含 ZIP: {member}")

    def test_release_packages_contain_only_final_model_runtime(self):
        """两种包均包含最终 ModelHost 结构且排除旧内容。"""
        self._assert_package_contract(self._find_package(f"dcp-{DCP_VERSION}-debug-"), {"dcp_master", "dcp_worker"})
        self._assert_package_contract(
            self._find_package(f"dcp-standalone-{DCP_VERSION}-debug-"), {"dcp_standalone"}
        )

    def test_fresh_install_migrates_v2_authority_database_on_upgrade(self):
        """新装复制权威库，升级从 v2 迁移并保留现场记录。"""
        package_root = self._extract_package(self._find_package(f"dcp-standalone-{DCP_VERSION}-debug-"))
        install_root = self.temp_path / "install root"
        install_prefix = install_root / "dcp"
        install_command = [str(package_root / "install.sh"), "--prefix", str(install_root)]
        subprocess.run(install_command, cwd=package_root, check=True)

        self.assertFalse((install_root / "bin").exists())
        authority_database = install_prefix / "data" / "plugin.db"
        self.assertTrue(authority_database.is_file())
        self.assertFalse((install_prefix / "data" / "plugin_runtime.db").exists())
        with sqlite3.connect(authority_database) as database:
            self.assertEqual(13, database.execute("SELECT COUNT(*) FROM model_info").fetchone()[0])
            database.execute(
                "INSERT INTO plugin_info(plugin_id, type, name, version) "
                "VALUES(100, 'model', '现场模型', '1.0')"
            )
            database.execute("INSERT INTO model_info(plugin_id, function_type) VALUES(100, 'CUSTOM')")
            database.execute("DELETE FROM plugin_info WHERE plugin_id=1001")
            database.execute("PRAGMA user_version=2")

        rejected_upgrade = subprocess.run(install_command, cwd=package_root, capture_output=True, text=True)
        self.assertNotEqual(0, rejected_upgrade.returncode)
        self.assertIn("升级必须使用 --force", rejected_upgrade.stderr)
        with sqlite3.connect(authority_database) as database:
            self.assertEqual(2, database.execute("PRAGMA user_version").fetchone()[0])

        standalone_binary = install_prefix / "bin" / "dcp_standalone"
        standalone_binary.write_bytes(b"preflight-sentinel")
        with sqlite3.connect(authority_database) as database:
            database.execute(
                "INSERT INTO plugin_info(plugin_id, type, name, version) "
                "VALUES(1001, 'model', '冲突模型', '1.0')"
            )
            database.execute("INSERT INTO model_info(plugin_id, function_type) VALUES(1001, 'CUSTOM')")
        failed_force_upgrade = subprocess.run(
            [str(package_root / "install.sh"), "--prefix", str(install_prefix), "--force"],
            cwd=package_root,
            capture_output=True,
            text=True,
        )
        self.assertNotEqual(0, failed_force_upgrade.returncode)
        self.assertIn("升级预检失败", failed_force_upgrade.stderr)
        self.assertEqual(b"preflight-sentinel", standalone_binary.read_bytes())
        with sqlite3.connect(authority_database) as database:
            database.execute("DELETE FROM model_info WHERE plugin_id=1001")
            database.execute("DELETE FROM plugin_info WHERE plugin_id=1001")

        subprocess.run(
            [str(package_root / "install.sh"), "--prefix", str(install_prefix), "--force"],
            cwd=package_root,
            check=True,
        )
        with sqlite3.connect(authority_database) as database:
            self.assertEqual(3, database.execute("PRAGMA user_version").fetchone()[0])
            self.assertEqual(
                "现场模型",
                database.execute("SELECT name FROM plugin_info WHERE plugin_id=100").fetchone()[0],
            )
            self.assertEqual(
                ("host", "demo_model", "1.0", 1),
                database.execute(
                    "SELECT type, name, version, enabled FROM plugin_info WHERE plugin_id=1001"
                ).fetchone(),
            )
            self.assertEqual("ok", database.execute("PRAGMA integrity_check").fetchone()[0])
        self.assertTrue(pathlib.Path(f"{authority_database}.v2.bak").is_file())

        subprocess.run(
            [str(install_prefix / "uninstall.sh"), "--prefix", str(install_root), "--force"],
            cwd=package_root,
            check=True,
        )
        self.assertTrue(install_root.is_dir())
        self.assertFalse(install_prefix.exists())

    def test_runtime_database_is_created_only_after_standalone_starts(self):
        """安装不预创建运行库，Standalone 启动后才创建。"""
        package_root = self._extract_package(self._find_package(f"dcp-standalone-{DCP_VERSION}-debug-"))
        install_root = self.temp_path / "runtime root"
        install_prefix = install_root / "dcp"
        subprocess.run(
            [str(package_root / "install.sh"), "--prefix", str(install_root)], cwd=package_root, check=True
        )
        runtime_database = install_prefix / "data" / "plugin_runtime.db"
        self.assertFalse(runtime_database.exists())

        with socket.socket() as port_socket:
            port_socket.bind(("127.0.0.1", 0))
            standalone_port = port_socket.getsockname()[1]
        config_path = install_prefix / "conf" / "dcp.yaml"
        config_text = config_path.read_text(encoding="utf-8")
        config_text = config_text.replace("standalone:\n  port: 8710", f"standalone:\n  port: {standalone_port}")
        config_path.write_text(config_text, encoding="utf-8")

        process = subprocess.Popen(
            [str(install_prefix / "bin" / "dcp_standalone"), f"--config={config_path}"],
            cwd=install_prefix,
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
        )
        self.addCleanup(lambda: process.poll() is None and process.kill())
        deadline = time.monotonic() + 10
        while time.monotonic() < deadline and not runtime_database.exists() and process.poll() is None:
            time.sleep(0.05)
        self.assertTrue(runtime_database.is_file())
        process.terminate()
        process.wait(timeout=5)

    def test_formal_runtime_has_no_legacy_plugin_terms_or_directory_names(self):
        """正式运行代码不再引用旧字段与旧 ModelManager 目录。"""
        forbidden_patterns = (
            "catalog" + "_id",
            "catalog" + "Id",
            "--" + "catalog",
            "catalog" + "_path",
            "dcp_model_" + "manager",
            "model-" + "manager-ctl",
            "plugins/model_" + "manager",
            "plugin_database" + "_path",
            "data/plugins" + ".db",
            "PROPOGATION" + ".json",
        )
        runtime_roots = (
            ROOT_DIRECTORY / "src",
            ROOT_DIRECTORY / "plugins",
            ROOT_DIRECTORY / "scripts" / "deploy",
            ROOT_DIRECTORY / "scripts" / "dev",
            ROOT_DIRECTORY / "docker",
        )
        plugin_term_forbidden_patterns = (
            "catalog" + "_id",
            "catalog" + "Id",
            "model" + "_id",
            "model" + "Id",
            "models[]." + "id",
            "plugin_info." + "id",
            "plugin_info (" + "id",
            "plugin_info(" + "id",
            "Model" + "Identity",
            "ResolveModel" + "Identity",
            "PluginRoute" + "Identity",
            "identity" + "Version",
            "identity" + "_version",
            "model " + "ID",
            "Model " + "ID",
            "历史身份" + "编号",
        )
        formal_roots = (
            ROOT_DIRECTORY / "src",
            ROOT_DIRECTORY / "plugins",
            ROOT_DIRECTORY / "resources",
            ROOT_DIRECTORY / "config",
            ROOT_DIRECTORY / "docs",
            ROOT_DIRECTORY / "scripts",
            ROOT_DIRECTORY / "docker",
            ROOT_DIRECTORY / "test",
        )

        def scan(patterns, roots, files=()):
            """扫描正式文本文件并返回命中的禁用术语。"""
            paths = list(files)
            for root in roots:
                paths.extend(root.rglob("*"))
            found = []
            for path in paths:
                if not path.is_file() or path.suffix in {".so", ".zip", ".db"}:
                    continue
                relative_path = path.relative_to(ROOT_DIRECTORY)
                if relative_path.parts[:2] == ("docs", "model_info"):
                    continue
                if relative_path == pathlib.Path("config/PROPOGATION.json"):
                    continue
                try:
                    content = path.read_text(encoding="utf-8")
                except UnicodeDecodeError:
                    continue
                for pattern in patterns:
                    if pattern in content:
                        found.append(f"{relative_path}: {pattern}")
            return found

        violations = []
        violations.extend(scan(forbidden_patterns, runtime_roots))
        violations.extend(
            scan(plugin_term_forbidden_patterns, formal_roots, (ROOT_DIRECTORY / "CLAUDE.md",))
        )
        self.assertEqual([], violations)


if __name__ == "__main__":
    unittest.main()
