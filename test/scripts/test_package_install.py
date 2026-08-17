#!/usr/bin/env python3
"""正式包内容与安装升级行为验收测试。

"""

import os
import pathlib
import re
import shutil
import socket
import sqlite3
import subprocess
import tarfile
import tempfile
import time
import unittest


ROOT_DIRECTORY = pathlib.Path(__file__).resolve().parents[2]
UNINSTALL_SCRIPT = ROOT_DIRECTORY / "scripts" / "deploy" / "uninstall.sh"
BUILD_DIRECTORY = ROOT_DIRECTORY / "build" / "debug"
DIST_DIRECTORY = ROOT_DIRECTORY / "build" / "dist"
DCP_VERSION = (ROOT_DIRECTORY / "VERSION").read_text().strip()
FORBIDDEN_NAMES = {
    "PROPOGATION.json",
    "plugin_schema.sql",
    "plugin_data.sql",
    "extract-plugins.sh",
    "plugin_runtime.db",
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
        self.assertIn("tools/sqlite3", member_strings)
        with tarfile.open(package_path, "r:gz") as archive:
            sqlite3_member = next(
                member for member in archive.getmembers()
                if member.name.endswith("/tools/sqlite3")
            )
        self.assertTrue(
            sqlite3_member.mode & 0o111, "tools/sqlite3 必须具备可执行权限"
        )
        self.assertIn("data/plugin.db", member_strings)
        self.assertIn("plugins/models/bin/dcp_model_host", member_strings)
        self.assertIn("plugins/hosts/bin/dcp_plugin_host", member_strings)
        self.assertIn("migrate-plugin-db.py", member_strings)
        self.assertIn("migrations/002_to_003.sql", member_strings)
        self.assertIn("migrations/003_to_004.sql", member_strings)
        self.assertIn("migrations/004_to_005.sql", member_strings)
        self.assertIn("plugins/models/installed", member_strings)
        self.assertIn("plugins/models/logs", member_strings)
        self.assertIn("plugins/models/run", member_strings)
        self.assertIn("plugins/hosts/installed", member_strings)
        self.assertIn("plugins/hosts/logs", member_strings)
        self.assertIn("plugins/hosts/run", member_strings)
        self.assertIn("conf/plugins/models", member_strings)
        self.assertIn("conf/plugins/hosts", member_strings)
        self.assertNotIn("config/plugins/models", member_strings)
        for member in relative_members:
            self.assertFalse(FORBIDDEN_NAMES.intersection(member.parts), f"发布包含禁止内容: {member}")
            self.assertFalse(str(member).endswith(".zip"), f"发布包含 ZIP: {member}")

        with tarfile.open(package_path, "r:gz") as archive:
            model_member = next(
                member for member in archive.getmembers()
                if member.name.endswith("/systemd/dcp-model@.service")
            )
            host_member = next(
                member for member in archive.getmembers()
                if member.name.endswith("/systemd/dcp-host@.service")
            )
            model_unit = archive.extractfile(model_member).read().decode()
            host_unit = archive.extractfile(host_member).read().decode()
        self.assertIn("start plugin model %i --foreground", model_unit)
        self.assertIn("start plugin host %i --foreground", host_unit)
        self.assertNotIn("ExecStop=", model_unit)
        self.assertNotIn("ExecStop=", host_unit)

        with tarfile.open(package_path, "r:gz") as archive:
            core_units = {}
            for role in ("master", "worker", "standalone"):
                member = next(
                    item for item in archive.getmembers()
                    if item.name.endswith(
                        f"/systemd/dcp-{role}.service"
                    )
                )
                core_units[role] = archive.extractfile(member).read().decode()
        for unit in core_units.values():
            self.assertIn("Restart=on-failure", unit)
            self.assertIn("StartLimitIntervalSec=60s", unit)
            self.assertIn("StartLimitBurst=5", unit)
        self.assertIn(
            "After=network.target network-online.target dcp-master.service",
            core_units["worker"],
        )
        self.assertIn("Conflicts=dcp-standalone.service", core_units["master"])
        self.assertIn("Conflicts=dcp-standalone.service", core_units["worker"])
        self.assertIn(
            "Conflicts=dcp-master.service dcp-worker.service",
            core_units["standalone"],
        )

    def test_release_packages_contain_final_model_and_host_runtime(self):
        """两种包均包含最终 ModelHost/PluginHost 结构与 v5 迁移资产。"""
        self._assert_package_contract(self._find_package(f"dcp-{DCP_VERSION}-debug-"), {"dcp_master", "dcp_worker"})
        self._assert_package_contract(
            self._find_package(f"dcp-standalone-{DCP_VERSION}-debug-"), {"dcp_standalone"}
        )

    def _replace_with_v2_database(self, database_path, conflict=False):
        database_path.unlink()
        with sqlite3.connect(database_path) as database:
            database.executescript(
                """
                CREATE TABLE plugin_info(
                    plugin_id INTEGER PRIMARY KEY AUTOINCREMENT,
                    type TEXT NOT NULL,
                    name TEXT NOT NULL,
                    version TEXT NOT NULL,
                    enabled INTEGER NOT NULL DEFAULT 1,
                    created_at TEXT NOT NULL DEFAULT '',
                    updated_at TEXT NOT NULL DEFAULT '',
                    UNIQUE(type,name,version)
                );
                CREATE TABLE model_info(
                    plugin_id INTEGER PRIMARY KEY,
                    function_type TEXT NOT NULL,
                    theory TEXT NOT NULL DEFAULT '',
                    institution TEXT NOT NULL DEFAULT '',
                    operating_system TEXT NOT NULL DEFAULT '',
                    FOREIGN KEY(plugin_id) REFERENCES plugin_info(plugin_id)
                );
                PRAGMA user_version=2;
                """
            )
            for plugin_id in range(1, 14):
                database.execute(
                    "INSERT INTO plugin_info"
                    "(plugin_id,type,name,version,enabled) "
                    "VALUES(?, 'model', ?, '1.5', 1)",
                    (plugin_id, f"model-{plugin_id}"),
                )
                database.execute(
                    "INSERT INTO model_info(plugin_id,function_type) "
                    "VALUES(?, 'BASELINE')",
                    (plugin_id,),
                )
            database.execute(
                "INSERT INTO plugin_info"
                "(plugin_id,type,name,version,enabled) "
                "VALUES(100, 'model', '现场模型', '9.0', 0)"
            )
            database.execute(
                "INSERT INTO model_info(plugin_id,function_type) "
                "VALUES(100, 'CUSTOM')"
            )
            if conflict:
                database.execute(
                    "INSERT INTO plugin_info"
                    "(plugin_id,type,name,version,enabled) "
                    "VALUES(1001, 'model', '冲突模型', '1.0', 1)"
                )
                database.execute(
                    "INSERT INTO model_info(plugin_id,function_type) "
                    "VALUES(1001, 'CUSTOM')"
                )

    def test_fresh_install_rejects_package_with_non_v5_database(self):
        package_root = self._extract_package(
            self._find_package(f"dcp-standalone-{DCP_VERSION}-debug-")
        )
        package_database = package_root / "data" / "plugin.db"
        self._replace_with_v2_database(package_database)
        install_root = self.temp_path / "invalid package install"

        result = subprocess.run(
            [
                str(package_root / "install.sh"),
                "--prefix",
                str(install_root),
            ],
            cwd=package_root,
            capture_output=True,
            text=True,
        )

        self.assertNotEqual(0, result.returncode)
        self.assertIn("发布包 plugin.db Schema v5 校验失败", result.stderr)
        self.assertFalse((install_root / "dcp" / "bin").exists())

    def test_install_preserves_composite_plugin_key_paths(self):
        package_root = self._extract_package(
            self._find_package(f"dcp-standalone-{DCP_VERSION}-debug-")
        )
        payloads = {
            pathlib.Path("model/acoustic/12/bin/runtime"): b"acoustic",
            pathlib.Path("model/route/12/lib/plugin.so"): b"route",
            pathlib.Path("host/12/plugin.yaml"): b"host",
        }
        for relative_path, content in payloads.items():
            source = package_root / "plugins" / relative_path
            source.parent.mkdir(parents=True, exist_ok=True)
            source.write_bytes(content)

        install_root = self.temp_path / "composite plugin root"
        subprocess.run(
            [str(package_root / "install.sh"), "--prefix", str(install_root)],
            cwd=package_root,
            check=True,
        )

        install_prefix = install_root / "dcp" / "plugins"
        for relative_path, content in payloads.items():
            installed = install_prefix / relative_path
            self.assertEqual(content, installed.read_bytes())
        self.assertTrue(
            os.access(
                install_prefix / "model/acoustic/12/bin/runtime",
                os.X_OK,
            )
        )

        # 卸载闭环：复合路径随安装前缀整体删除，不依赖逐文件清单。
        subprocess.run(
            [
                str(install_root / "dcp" / "uninstall.sh"),
                "--prefix",
                str(install_root),
                "--force",
            ],
            cwd=package_root,
            check=True,
        )
        self.assertFalse((install_root / "dcp").exists())

    def test_deploy_scripts_locate_plugins_by_type_and_name_not_global_id(self):
        """静态防回归：部署脚本以 type+实例名定位，不按全局唯一 id 寻址包目录。"""
        deploy_directory = ROOT_DIRECTORY / "scripts" / "deploy"
        operational_scripts = [
            deploy_directory / name for name in ("dcpctl", "start.sh", "stop.sh")
        ]
        systemd_units = sorted((deploy_directory / "systemd").glob("*.service"))

        for script in operational_scripts:
            content = script.read_text(encoding="utf-8")
            self.assertIn(
                'plugins/models/${name}.yaml',
                content,
                f"{script.name} 必须按 conf/plugins/models/<name>.yaml 定位实例配置",
            )
            self.assertIn(
                'plugins/hosts/${name}.yaml',
                content,
                f"{script.name} 必须按 conf/plugins/hosts/<name>.yaml 定位实例配置",
            )

        start_sh = (deploy_directory / "start.sh").read_text(encoding="utf-8")
        self.assertIn(
            '"${PLUGIN_RUN_DIR}/${PLUGIN_TYPE}-${name}.pid"',
            start_sh,
            "PID 文件必须按 {type}-{name}.pid 命名",
        )
        uninstall_sh = (deploy_directory / "uninstall.sh").read_text(encoding="utf-8")
        for pattern in ("model-*.pid", "host-*.pid"):
            self.assertIn(pattern, uninstall_sh, "卸载必须按 typed PID 文件枚举插件实例")

        for unit in systemd_units:
            content = unit.read_text(encoding="utf-8")
            if "@" in unit.name:
                self.assertRegex(
                    content,
                    r"ConditionPathExists=@PREFIX@/conf/plugins/(models|hosts)/%i\.yaml",
                    f"{unit.name} 必须按实例配置路径门控",
                )

        # 负向：任何部署脚本/systemd 模板不得把 plugins/*/installed/ 当作
        # 按 id 寻址的包路径消费（容器目录只允许由 install.sh/package.sh 创建；
        # 摘要输出 "installed/ logs/ run/" 中斜杠后是空格，不算寻址）。
        scanned = operational_scripts + [
            deploy_directory / "install.sh",
            deploy_directory / "uninstall.sh",
            ROOT_DIRECTORY / "scripts" / "build" / "package.sh",
        ] + systemd_units
        violations = []
        for path in scanned:
            content = path.read_text(encoding="utf-8")
            for line_number, line in enumerate(content.splitlines(), start=1):
                if re.search(r"installed/\S", line):
                    violations.append(f"{path}:{line_number}: {line.strip()}")
        self.assertEqual([], violations)

    def _replace_with_v4_database(self, database_path):
        """构造合法 Schema v4 数据库（列与约束对齐迁移器 validate_v4_schema 合同）。"""
        database_path.unlink()
        with sqlite3.connect(database_path) as database:
            database.executescript(
                """
                CREATE TABLE plugin(
                    plugin_id INTEGER PRIMARY KEY CHECK(plugin_id > 0),
                    plugin_type TEXT NOT NULL CHECK(plugin_type IN ('model','host')),
                    name TEXT NOT NULL CHECK(length(name) > 0 AND name = trim(name)),
                    package_version TEXT NOT NULL
                        CHECK(length(package_version) > 0 AND package_version = trim(package_version)),
                    enabled INTEGER NOT NULL CHECK(enabled IN (0,1)),
                    UNIQUE(plugin_type,name,package_version)
                );
                PRAGMA user_version=4;
                """
            )
            database.execute(
                "INSERT INTO plugin VALUES(7, 'model', 'rollback_model', '1.5', 1)"
            )
            database.execute(
                "INSERT INTO plugin VALUES(1001, 'host', 'demo_model', '1.0', 1)"
            )

    def test_rollback_restores_v4_backup_and_old_stack_after_upgrade(self):
        """v4 安装 -> v5 升级（备份生成）-> 二进制回滚 + 恢复 v4 备份 -> 旧栈可用。"""
        package_root = self._extract_package(
            self._find_package(f"dcp-standalone-{DCP_VERSION}-debug-")
        )
        install_root = self.temp_path / "rollback root"
        install_prefix = install_root / "dcp"
        subprocess.run(
            [str(package_root / "install.sh"), "--prefix", str(install_root)],
            cwd=package_root,
            check=True,
        )

        authority_database = install_prefix / "data" / "plugin.db"
        self._replace_with_v4_database(authority_database)

        # 用哨兵内容标记"旧栈二进制"，模拟 v4 时代的程序文件。
        standalone_binary = install_prefix / "bin" / "dcp_standalone"
        standalone_binary.write_bytes(b"v4-stack-binary")

        # 升级到 v5：二进制被包内新版本覆盖，迁移器生成一致性备份。
        subprocess.run(
            [
                str(package_root / "install.sh"),
                "--prefix",
                str(install_root),
                "--force",
            ],
            cwd=package_root,
            check=True,
        )

        backup_path = pathlib.Path(f"{authority_database}.v4.bak")
        self.assertTrue(
            backup_path.is_file(), "升级必须生成 plugin.db.v4.bak 一致性备份"
        )
        with sqlite3.connect(authority_database) as database:
            self.assertEqual(
                5, database.execute("PRAGMA user_version").fetchone()[0]
            )
            self.assertEqual(
                ("model", "", 7, "rollback_model", "1.5", 1),
                database.execute(
                    "SELECT type,subtype,id,name,package_version,enabled "
                    "FROM plugin WHERE id=7"
                ).fetchone(),
            )
        self.assertNotEqual(b"v4-stack-binary", standalone_binary.read_bytes())

        # 二进制回滚（文档化手工步骤）：恢复旧栈程序文件。
        standalone_binary.write_bytes(b"v4-stack-binary")
        self.assertEqual(b"v4-stack-binary", standalone_binary.read_bytes())

        # 恢复升级前的 v4 备份，旧栈数据库原样可用。
        shutil.copy2(backup_path, authority_database)
        with sqlite3.connect(authority_database) as database:
            self.assertEqual(
                4, database.execute("PRAGMA user_version").fetchone()[0]
            )
            self.assertEqual(
                (7, "model", "rollback_model", "1.5", 1),
                database.execute(
                    "SELECT plugin_id,plugin_type,name,package_version,enabled "
                    "FROM plugin WHERE plugin_id=7"
                ).fetchone(),
            )

        # 旧栈运维链路可用：dcpctl status 正常降级（无 RuntimeDb 投影）。
        cli_env = os.environ.copy()
        cli_env["LD_LIBRARY_PATH"] = str(install_prefix / "lib")
        status = subprocess.run(
            [str(install_prefix / "bin" / "dcpctl"), "status"],
            cwd=install_prefix,
            capture_output=True,
            text=True,
            env=cli_env,
        )
        self.assertEqual(0, status.returncode, status.stderr)
        self.assertIn("standalone", status.stdout)

    def test_fresh_install_and_v2_to_v5_upgrade_preserve_data_and_config(self):
        package_root = self._extract_package(
            self._find_package(f"dcp-standalone-{DCP_VERSION}-debug-")
        )
        install_root = self.temp_path / "install root"
        install_prefix = install_root / "dcp"
        install_command = [
            str(package_root / "install.sh"),
            "--prefix",
            str(install_root),
        ]
        subprocess.run(install_command, cwd=package_root, check=True)

        authority_database = install_prefix / "data" / "plugin.db"
        self.assertTrue(authority_database.is_file())
        with sqlite3.connect(authority_database) as database:
            self.assertEqual(
                5, database.execute("PRAGMA user_version").fetchone()[0]
            )
            self.assertEqual(
                {"plugin"},
                {
                    row[0]
                    for row in database.execute(
                        "SELECT name FROM sqlite_master "
                        "WHERE type='table' AND name NOT LIKE 'sqlite_%'"
                    )
                },
            )

        self._replace_with_v2_database(authority_database)
        config_path = install_prefix / "conf" / "dcp.yaml"
        config_path.write_text("user-config: keep\n", encoding="utf-8")

        rejected = subprocess.run(
            install_command,
            cwd=package_root,
            capture_output=True,
            text=True,
        )
        self.assertNotEqual(0, rejected.returncode)
        self.assertIn("升级必须使用 --force", rejected.stderr)

        standalone_binary = install_prefix / "bin" / "dcp_standalone"
        standalone_binary.write_bytes(b"preflight-sentinel")

        run_dir = install_prefix / "run"
        run_dir.mkdir(exist_ok=True)
        (run_dir / "worker.pid").write_text(str(os.getpid()), encoding="utf-8")
        running_rejected = subprocess.run(
            [
                str(package_root / "install.sh"),
                "--prefix",
                str(install_prefix),
                "--force",
            ],
            cwd=package_root,
            capture_output=True,
            text=True,
        )
        self.assertNotEqual(0, running_rejected.returncode)
        self.assertIn("升级前必须停止", running_rejected.stderr)
        self.assertEqual(b"preflight-sentinel", standalone_binary.read_bytes())
        (run_dir / "worker.pid").unlink()

        self._replace_with_v2_database(authority_database, conflict=True)
        failed = subprocess.run(
            [
                str(package_root / "install.sh"),
                "--prefix",
                str(install_prefix),
                "--force",
            ],
            cwd=package_root,
            capture_output=True,
            text=True,
        )
        self.assertNotEqual(0, failed.returncode)
        self.assertIn("升级预检失败", failed.stderr)
        self.assertEqual(b"preflight-sentinel", standalone_binary.read_bytes())

        self._replace_with_v2_database(authority_database)
        subprocess.run(
            [
                str(package_root / "install.sh"),
                "--prefix",
                str(install_prefix),
                "--force",
            ],
            cwd=package_root,
            check=True,
        )

        with sqlite3.connect(authority_database) as database:
            self.assertEqual(
                5, database.execute("PRAGMA user_version").fetchone()[0]
            )
            self.assertEqual(
                ("model", "现场模型", "9.0", 0),
                database.execute(
                    "SELECT type,name,package_version,enabled "
                    "FROM plugin WHERE id=100"
                ).fetchone(),
            )
            self.assertEqual(
                ("host", "demo_model", "1.0", 1),
                database.execute(
                    "SELECT type,name,package_version,enabled "
                    "FROM plugin WHERE id=1001"
                ).fetchone(),
            )
        self.assertTrue(
            pathlib.Path(f"{authority_database}.v2.bak").is_file()
        )
        self.assertEqual(
            "user-config: keep\n", config_path.read_text(encoding="utf-8")
        )
        self.assertTrue(
            pathlib.Path(f"{config_path}.new").is_file(),
            "发布配置应写入 .new 而不是覆盖用户配置",
        )

        # 安装产物包含受控 sqlite3 CLI，且能借助 <PREFIX>/lib 的 libsqlite3.so 运行
        bundled_sqlite3 = install_prefix / "tools" / "sqlite3"
        self.assertTrue(bundled_sqlite3.is_file())
        self.assertTrue(os.access(bundled_sqlite3, os.X_OK))
        cli_env = os.environ.copy()
        cli_env["LD_LIBRARY_PATH"] = str(install_prefix / "lib")
        version = subprocess.run(
            [str(bundled_sqlite3), "-version"],
            capture_output=True,
            text=True,
            env=cli_env,
        )
        self.assertEqual(0, version.returncode, version.stderr)
        self.assertIn("3.45.0", version.stdout)

        # 安装后的 dcpctl status 直接可用（RuntimeDb 未创建时正常降级）
        status = subprocess.run(
            [str(install_prefix / "bin" / "dcpctl"), "status"],
            cwd=install_prefix,
            capture_output=True,
            text=True,
            env=cli_env,
        )
        self.assertEqual(0, status.returncode, status.stderr)

        subprocess.run(
            [
                str(install_prefix / "uninstall.sh"),
                "--prefix",
                str(install_root),
                "--force",
            ],
            cwd=package_root,
            check=True,
        )
        self.assertTrue(install_root.is_dir())
        self.assertFalse(install_prefix.exists())

    def test_uninstall_stops_each_manual_process_before_removing_prefix(self):
        install_root = self.temp_path / "manual-uninstall-root"
        install_prefix = install_root / "dcp"
        stop_log = self.temp_path / "stop-calls.log"
        fake_bin = self.temp_path / "uninstall-bin"
        fake_bin.mkdir()
        install_prefix.joinpath("bin").mkdir(parents=True)
        install_prefix.joinpath("conf").mkdir()
        install_prefix.joinpath("run", "plugins").mkdir(parents=True)

        install_prefix.joinpath("conf", "dcp.yaml").write_text(
            "master:\n  port: 8710\n", encoding="utf-8"
        )
        install_prefix.joinpath("VERSION").write_text("test\n", encoding="utf-8")
        stop_script = install_prefix / "bin" / "stop.sh"
        stop_script.write_text(
            "#!/usr/bin/env bash\n"
            "set -euo pipefail\n"
            "printf '%s\\n' \"$*\" >> \"${DCP_TEST_STOP_LOG:?}\"\n",
            encoding="utf-8",
        )
        stop_script.chmod(0o755)

        for name in (
            "model-bellhop.pid",
            "host-demo.pid",
        ):
            install_prefix.joinpath("run", "plugins", name).write_text(
                "999999\n", encoding="utf-8"
            )
        for service in ("master", "worker", "standalone"):
            install_prefix.joinpath("run", f"{service}.pid").write_text(
                "999999\n", encoding="utf-8"
            )

        systemctl = fake_bin / "systemctl"
        systemctl.write_text("#!/usr/bin/env bash\nexit 1\n", encoding="utf-8")
        systemctl.chmod(0o755)
        environment = os.environ.copy()
        environment["DCP_TEST_STOP_LOG"] = str(stop_log)
        environment["PATH"] = f"{fake_bin}:{environment['PATH']}"

        result = subprocess.run(
            [
                str(UNINSTALL_SCRIPT),
                "--prefix",
                str(install_root),
                "--force",
            ],
            cwd=self.temp_path,
            env=environment,
            capture_output=True,
            text=True,
        )

        self.assertEqual(0, result.returncode, result.stderr + result.stdout)
        self.assertEqual(
            [
                "plugin model bellhop",
                "plugin host demo",
                "worker",
                "master",
                "standalone",
            ],
            stop_log.read_text(encoding="utf-8").splitlines(),
        )
        self.assertFalse(install_prefix.exists())

    def test_uninstall_keeps_prefix_when_manual_stop_fails(self):
        install_root = self.temp_path / "failed-uninstall-root"
        install_prefix = install_root / "dcp"
        fake_bin = self.temp_path / "failed-uninstall-bin"
        fake_bin.mkdir()
        install_prefix.joinpath("bin").mkdir(parents=True)
        install_prefix.joinpath("conf").mkdir()
        install_prefix.joinpath("run").mkdir()

        install_prefix.joinpath("conf", "dcp.yaml").write_text(
            "master:\n  port: 8710\n", encoding="utf-8"
        )
        install_prefix.joinpath("VERSION").write_text("test\n", encoding="utf-8")
        install_prefix.joinpath("run", "worker.pid").write_text(
            "999999\n", encoding="utf-8"
        )
        stop_script = install_prefix / "bin" / "stop.sh"
        stop_script.write_text(
            "#!/usr/bin/env bash\n"
            "set -euo pipefail\n"
            "exit 9\n",
            encoding="utf-8",
        )
        stop_script.chmod(0o755)

        systemctl = fake_bin / "systemctl"
        systemctl.write_text("#!/usr/bin/env bash\nexit 1\n", encoding="utf-8")
        systemctl.chmod(0o755)
        environment = os.environ.copy()
        environment["PATH"] = f"{fake_bin}:{environment['PATH']}"

        result = subprocess.run(
            [
                str(UNINSTALL_SCRIPT),
                "--prefix",
                str(install_root),
                "--force",
            ],
            cwd=self.temp_path,
            env=environment,
            capture_output=True,
            text=True,
        )

        self.assertNotEqual(0, result.returncode)
        self.assertTrue(install_prefix.exists())
        self.assertTrue((install_prefix / "conf" / "dcp.yaml").is_file())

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
        plugin_runtime_roots = runtime_roots + (
            ROOT_DIRECTORY / "config",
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
            scan(plugin_term_forbidden_patterns, plugin_runtime_roots)
        )
        self.assertEqual([], violations)


if __name__ == "__main__":
    unittest.main()
