#!/usr/bin/env python3
"""dcpctl 手工/systemd 路由与可信状态测试（C09.1-03 logical Plugin 模型）。"""

import json
import os
import pathlib
import shutil
import sqlite3
import subprocess
import tempfile
import unittest


ROOT = pathlib.Path(__file__).resolve().parents[2]
DCPCTL = ROOT / "scripts" / "deploy" / "dcpctl"
START = ROOT / "scripts" / "deploy" / "start.sh"
STOP = ROOT / "scripts" / "deploy" / "stop.sh"


def find_build_sqlite3():
    """按 dcpctl 开发布局约定查找构建树内的受控 sqlite3 CLI。"""
    candidates = []
    build_type = os.environ.get("DCP_BUILD_TYPE")
    if build_type:
        candidates.append(ROOT / "build" / build_type / "tools" / "sqlite3")
    candidates.extend(
        ROOT / "build" / mode / "tools" / "sqlite3" for mode in ("debug", "release")
    )
    for candidate in candidates:
        if candidate.is_file() and os.access(candidate, os.X_OK):
            return candidate
    return None


BUILD_SQLITE3 = find_build_sqlite3()


class DcpctlStaticContractTest(unittest.TestCase):
    """R11 静态合同：dcpctl 查询路径不依赖 Python sqlite3，使用受控 CLI。"""

    def test_status_query_has_no_python_sqlite3_dependency(self):
        script = DCPCTL.read_text(encoding="utf-8")
        self.assertNotIn("import sqlite3", script)
        self.assertNotIn("sqlite3.connect", script)

    def test_status_query_uses_packaged_readonly_sqlite3_cli(self):
        script = DCPCTL.read_text(encoding="utf-8")
        self.assertIn("tools/sqlite3", script)
        self.assertIn("-readonly", script)

    def test_dcpctl_does_not_parse_plugin_package_fields(self):
        script = DCPCTL.read_text(encoding="utf-8")
        for forbidden in (
            "read_flat_yaml",
            "package_dir",
            "listen_endpoint",
            "advertise_endpoint",
            "plugin.yaml",
            "model_info.json",
            "library",
        ):
            self.assertNotIn(forbidden, script)

FAKE_SOURCE = r"""
#include <signal.h>
#include <unistd.h>
int main(void) {
    signal(SIGTERM, SIG_DFL);
    for (;;) pause();
}
"""


def find_compiler():
    for candidate in ("cc", "gcc", "clang"):
        path = shutil.which(candidate)
        if path:
            return path
    return None


class DcpctlStatusTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        if BUILD_SQLITE3 is None:
            raise unittest.SkipTest("缺少构建树 tools/sqlite3（需先 ./scripts/build.sh）")
        compiler = find_compiler()
        if compiler is None:
            raise unittest.SkipTest("缺少 C 编译器")
        cls.class_temp = tempfile.TemporaryDirectory(prefix="dcpctl-bin-")
        source = pathlib.Path(cls.class_temp.name) / "fake.c"
        source.write_text(FAKE_SOURCE, encoding="utf-8")
        cls.fake_binary = pathlib.Path(cls.class_temp.name) / "fake.bin"
        subprocess.run(
            [compiler, "-O0", "-o", str(cls.fake_binary), str(source)],
            check=True,
            capture_output=True,
        )

    @classmethod
    def tearDownClass(cls):
        cls.class_temp.cleanup()

    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory(prefix="dcpctl-status-")
        self.addCleanup(self.temporary.cleanup)
        self.prefix = pathlib.Path(self.temporary.name) / "dcp"
        self.bin = self.prefix / "bin"
        self.run = self.prefix / "run"
        self.conf = self.prefix / "conf"
        self.data = self.prefix / "data"
        self.model_bin = self.prefix / "plugins" / "models" / "bin"
        self.host_bin = self.prefix / "plugins" / "hosts" / "bin"
        for directory in (
            self.bin,
            self.run,
            self.conf,
            self.data,
            self.model_bin,
            self.host_bin,
        ):
            directory.mkdir(parents=True)

        (self.conf / "dcp.yaml").write_text(
            "master:\n  port: 18710\n"
            "worker:\n  endpoint: \"127.0.0.1:18720\"\n"
            "standalone:\n  port: 18999\n"
            "plugin:\n  worker_endpoint: \"127.0.0.1:18720\"\n",
            encoding="utf-8",
        )
        for kind in ("models", "hosts"):
            (self.conf / "plugins" / kind).mkdir(parents=True)

        model_package = self.prefix / "packages" / "bellhop"
        host_package = self.prefix / "packages" / "host-demo"
        model_package.mkdir(parents=True)
        host_package.mkdir(parents=True)
        (self.conf / "plugins" / "models" / "bellhop.yaml").write_text(
            "plugin:\n"
            "  package_dir: packages/bellhop\n"
            "  listen_endpoint: 0.0.0.0:18721\n"
            "  advertise_endpoint: 127.0.0.1:18721\n"
            "  worker_endpoint: 127.0.0.1:18720\n"
            "  db_path: data/plugin.db\n"
            "  protocol_version: 3\n",
            encoding="utf-8",
        )
        (self.conf / "plugins" / "hosts" / "host-demo.yaml").write_text(
            "plugin:\n"
            "  package_dir: packages/host-demo\n"
            "  listen_endpoint: 0.0.0.0:18722\n"
            "  advertise_endpoint: 127.0.0.1:18722\n"
            "  worker_endpoint: 127.0.0.1:18720\n"
            "  db_path: data/plugin.db\n"
            "  protocol_version: 3\n",
            encoding="utf-8",
        )

        for name in ("dcp_master", "dcp_worker", "dcp_standalone"):
            destination = self.bin / name
            shutil.copy2(self.fake_binary, destination)
            destination.chmod(0o755)
        for directory, name in (
            (self.model_bin, "dcp_model_host"),
            (self.host_bin, "dcp_plugin_host"),
        ):
            destination = directory / name
            shutil.copy2(self.fake_binary, destination)
            destination.chmod(0o755)

        (self.data / "plugin.db").write_bytes(b"authority")
        for name, source in (
            ("dcpctl", DCPCTL),
            ("start.sh", START),
            ("stop.sh", STOP),
        ):
            destination = self.bin / name
            destination.write_text(
                source.read_text(encoding="utf-8"), encoding="utf-8"
            )
            destination.chmod(0o755)
        self.dcpctl = self.bin / "dcpctl"

    def run_ctl(self, *arguments, env=None):
        process_env = os.environ.copy()
        process_env["DCP_PROCESS_MANAGER"] = "manual"
        # 默认通过 DCP_SQLITE3 指向构建树受控 sqlite3 CLI（开发布局约定）；
        # 调用方可用 env={"DCP_SQLITE3": ...} 覆盖，传空串表示不显式指定。
        process_env["DCP_SQLITE3"] = str(BUILD_SQLITE3)
        if env:
            process_env.update(env)
        return subprocess.run(
            [str(self.dcpctl), *arguments],
            capture_output=True,
            text=True,
            timeout=20,
            cwd=self.prefix,
            env=process_env,
        )

    def row(self, output, name, kind=None):
        for line in output.splitlines():
            fields = line.split()
            if fields and fields[0] == name:
                if kind is None or fields[1] == kind:
                    return fields
        return None

    def logical_row(self, output, name):
        for line in output.splitlines():
            fields = line.split()
            if len(fields) >= 4 and fields[3] == name:
                return fields
        return None

    def create_runtime(self, owner_pid, mode, ready=1):
        path = self.data / "plugin_runtime.db"
        with sqlite3.connect(path) as database:
            database.executescript(
                """
                PRAGMA user_version = 3;
                CREATE TABLE runtime_meta(
                    singleton INTEGER PRIMARY KEY,
                    owner_pid INTEGER,
                    mode TEXT,
                    ready INTEGER
                );
                CREATE TABLE worker_runtime(
                    worker_endpoint TEXT PRIMARY KEY,
                    projection_sequence INTEGER,
                    status TEXT
                );
                CREATE TABLE plugin_runtime(
                    worker_endpoint TEXT NOT NULL,
                    type TEXT,
                    subtype TEXT,
                    id INTEGER,
                    name TEXT,
                    PRIMARY KEY(worker_endpoint, type, subtype, id)
                );
                """
            )
            database.execute(
                "INSERT INTO runtime_meta VALUES(1,?,?,?)",
                (owner_pid, mode, ready),
            )
        return path

    def add_worker_projection(self, endpoint="127.0.0.1:18720", status="ONLINE"):
        with sqlite3.connect(self.data / "plugin_runtime.db") as database:
            database.execute(
                "INSERT INTO worker_runtime VALUES(?, 1, ?)",
                (endpoint, status),
            )

    def add_logical_plugin(
        self,
        name="bellhop",
        type="model",
        subtype="acoustic",
        id=7,
        worker="127.0.0.1:18720",
    ):
        with sqlite3.connect(self.data / "plugin_runtime.db") as database:
            database.execute(
                "INSERT INTO plugin_runtime(worker_endpoint, type, subtype, id, name) "
                "VALUES(?, ?, ?, ?, ?)",
                (worker, type, subtype, id, name),
            )

    @staticmethod
    def cleanup_process(process):
        if process.poll() is None:
            process.terminate()
            try:
                process.wait(timeout=5)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait()

    def cleanup_core(self, name):
        self.run_ctl("stop", name)

    def cleanup_plugin(self, kind, name):
        self.run_ctl("stop", "plugin", kind, name)

    def test_header_and_json_contract(self):
        table = self.run_ctl("status")
        self.assertEqual(0, table.returncode, table.stderr)
        self.assertNotIn("unbound variable", table.stderr)
        self.assertEqual(
            ["NAME", "TYPE", "ID", "STATUS", "PID", "WORKER", "ENDPOINT"],
            table.stdout.splitlines()[0].split(),
        )
        json_result = self.run_ctl("status", "--format=json")
        parsed = json.loads(json_result.stdout)
        self.assertTrue(parsed)
        self.assertEqual(
            {"name", "type", "id", "status", "pid", "worker", "endpoint"},
            set(parsed[0]),
        )

    def test_plugins_scope_uses_logical_fields_only(self):
        table = self.run_ctl("status", "plugins")
        self.assertEqual(0, table.returncode, table.stderr)
        self.assertEqual(
            ["TYPE", "SUBTYPE", "ID", "NAME", "STATUS", "WORKER"],
            table.stdout.splitlines()[0].split(),
        )
        json_result = self.run_ctl("status", "plugins", "--format=json")
        parsed = json.loads(json_result.stdout)
        for entry in parsed:
            self.assertEqual(
                {"type", "subtype", "id", "name", "status", "worker"},
                set(entry),
            )
            self.assertNotIn("pid", entry)
            self.assertNotIn("endpoint", entry)

    def test_stopped_without_pid(self):
        result = self.run_ctl("status")
        self.assertEqual("STOPPED", self.row(result.stdout, "master")[3])

    def test_live_master_without_ready_projection_is_unknown(self):
        self.assertEqual(0, self.run_ctl("start", "master").returncode)
        self.addCleanup(self.cleanup_core, "master")
        result = self.run_ctl("status")
        self.assertEqual("UNKNOWN", self.row(result.stdout, "master")[3])

    def test_master_running_requires_matching_ready_projection(self):
        self.assertEqual(0, self.run_ctl("start", "master").returncode)
        self.addCleanup(self.cleanup_core, "master")
        pid = int((self.run / "master.pid").read_text())
        self.create_runtime(pid, "master", ready=1)

        result = self.run_ctl("status")
        row = self.row(result.stdout, "master")
        self.assertEqual("RUNNING", row[3])
        self.assertEqual(str(pid), row[4])

    def test_worker_running_requires_online_projection(self):
        self.assertEqual(0, self.run_ctl("start", "master").returncode)
        self.addCleanup(self.cleanup_core, "master")
        master_pid = int((self.run / "master.pid").read_text())
        self.create_runtime(master_pid, "master", ready=1)

        self.assertEqual(0, self.run_ctl("start", "worker").returncode)
        self.addCleanup(self.cleanup_core, "worker")
        result = self.run_ctl("status", "workers")
        self.assertEqual("UNKNOWN", self.row(result.stdout, "worker")[3])

        self.add_worker_projection()
        result = self.run_ctl("status", "workers")
        self.assertEqual("RUNNING", self.row(result.stdout, "worker")[3])

    def test_pid_reuse_is_unknown(self):
        other = self.bin / "other"
        shutil.copy2(self.fake_binary, other)
        other.chmod(0o755)
        process = subprocess.Popen([str(other)])
        try:
            (self.run / "master.pid").write_text(str(process.pid))
            result = self.run_ctl("status")
            self.assertEqual("UNKNOWN", self.row(result.stdout, "master")[3])
        finally:
            process.kill()
            process.wait()

    def test_plugin_without_logical_row_is_absent(self):
        result = self.run_ctl("start", "plugin", "model", "bellhop")
        self.assertEqual(0, result.returncode, result.stderr)
        self.addCleanup(self.cleanup_plugin, "model", "bellhop")
        status = self.run_ctl("status", "plugins")
        self.assertIsNone(self.logical_row(status.stdout, "bellhop"))

    def test_logical_row_yields_available(self):
        self.assertEqual(0, self.run_ctl("start", "master").returncode)
        self.addCleanup(self.cleanup_core, "master")
        master_pid = int((self.run / "master.pid").read_text())

        self.create_runtime(master_pid, "master", ready=1)
        self.add_worker_projection()
        self.add_logical_plugin()
        status = self.run_ctl("status", "plugins")
        row = self.logical_row(status.stdout, "bellhop")
        self.assertIsNotNone(row)
        self.assertEqual(["model", "acoustic", "7", "bellhop", "AVAILABLE", "127.0.0.1:18720"], row)

    def test_empty_subtype_fields_do_not_shift(self):
        """空 subtype（plugin_runtime.subtype=''）在 table/JSON 输出中字段不错位。"""
        self.assertEqual(0, self.run_ctl("start", "master").returncode)
        self.addCleanup(self.cleanup_core, "master")
        master_pid = int((self.run / "master.pid").read_text())

        self.create_runtime(master_pid, "master", ready=1)
        self.add_worker_projection()
        self.add_logical_plugin(subtype="")

        table = self.run_ctl("status", "plugins")
        self.assertEqual(0, table.returncode, table.stderr)
        row = self.logical_row(table.stdout, "bellhop")
        self.assertIsNotNone(row)
        # 空 subtype 在表格中沿用空值占位风格以 "-" 呈现，其余列不错位
        self.assertEqual(["model", "-", "7", "bellhop", "AVAILABLE", "127.0.0.1:18720"], row)

        json_result = self.run_ctl("status", "plugins", "--format=json")
        parsed = json.loads(json_result.stdout)
        entry = next((item for item in parsed if item["name"] == "bellhop"), None)
        self.assertIsNotNone(entry)
        self.assertEqual(
            {
                "type": "model",
                "subtype": "",
                "id": "7",
                "name": "bellhop",
                "status": "AVAILABLE",
                "worker": "127.0.0.1:18720",
            },
            entry,
        )

    def test_packaged_tools_sqlite3_lookup(self):
        """发布布局 <PREFIX>/tools/sqlite3 被直接使用（不显式指定 DCP_SQLITE3）。"""
        tools_dir = self.prefix / "tools"
        tools_dir.mkdir()
        shutil.copy2(BUILD_SQLITE3, tools_dir / "sqlite3")
        # 发布包中 CLI 动态链接的 libsqlite3.so 位于 <PREFIX>/lib
        lib_dir = self.prefix / "lib"
        lib_dir.mkdir()
        for library in BUILD_SQLITE3.parent.glob("libsqlite3.so*"):
            shutil.copy2(library, lib_dir / library.name)

        self.assertEqual(0, self.run_ctl("start", "master").returncode)
        self.addCleanup(self.cleanup_core, "master")
        master_pid = int((self.run / "master.pid").read_text())
        self.create_runtime(master_pid, "master", ready=1)
        self.add_worker_projection()
        self.add_logical_plugin()

        status = self.run_ctl("status", "plugins", env={"DCP_SQLITE3": ""})
        self.assertEqual(0, status.returncode, status.stderr)
        row = self.logical_row(status.stdout, "bellhop")
        self.assertIsNotNone(row)
        self.assertEqual("AVAILABLE", row[4])

    def test_readonly_query_reads_readonly_database(self):
        """RuntimeDb 文件只读时查询仍成功（受控 CLI 以 -readonly 打开）。"""
        self.assertEqual(0, self.run_ctl("start", "master").returncode)
        self.addCleanup(self.cleanup_core, "master")
        master_pid = int((self.run / "master.pid").read_text())
        runtime_db = self.create_runtime(master_pid, "master", ready=1)
        self.add_worker_projection()
        self.add_logical_plugin()
        runtime_db.chmod(0o444)

        status = self.run_ctl("status", "plugins")
        self.assertEqual(0, status.returncode, status.stderr)
        row = self.logical_row(status.stdout, "bellhop")
        self.assertIsNotNone(row)
        self.assertEqual("AVAILABLE", row[4])

    def test_sqlite3_cli_failure_degrades_runtime_unavailable(self):
        """受控 sqlite3 CLI 查询失败时按 RuntimeDb 不可用降级，命令本身仍成功。"""
        fake_sqlite3 = self.bin / "fake-sqlite3"
        fake_sqlite3.write_text("#!/usr/bin/env bash\nexit 1\n", encoding="utf-8")
        fake_sqlite3.chmod(0o755)
        self.create_runtime(os.getpid(), "master", ready=1)
        self.add_worker_projection()
        self.add_logical_plugin()

        status = self.run_ctl("status", "plugins", env={"DCP_SQLITE3": str(fake_sqlite3)})
        self.assertEqual(0, status.returncode, status.stderr)
        self.assertIsNone(self.logical_row(status.stdout, "bellhop"))

    def test_missing_sqlite3_cli_degrades_runtime_unavailable(self):
        """无可用受控 sqlite3 CLI 时降级为 RuntimeDb 不可用并给出警告。"""
        self.create_runtime(os.getpid(), "master", ready=1)
        self.add_worker_projection()
        self.add_logical_plugin()

        status = self.run_ctl("status", "plugins", env={"DCP_SQLITE3": "/nonexistent/sqlite3"})
        self.assertEqual(0, status.returncode, status.stderr)
        self.assertIn("sqlite3", status.stderr)
        self.assertIsNone(self.logical_row(status.stdout, "bellhop"))

    def test_logical_row_from_stale_runtime_owner_is_unknown(self):
        self.create_runtime(999999, "master", ready=1)
        self.add_worker_projection()
        self.add_logical_plugin()

        status = self.run_ctl("status", "plugins")
        row = self.logical_row(status.stdout, "bellhop")
        self.assertIsNotNone(row)
        self.assertEqual("UNKNOWN", row[4])

    def test_logical_row_from_offline_worker_is_unknown(self):
        self.assertEqual(0, self.run_ctl("start", "master").returncode)
        self.addCleanup(self.cleanup_core, "master")
        master_pid = int((self.run / "master.pid").read_text())
        self.create_runtime(master_pid, "master", ready=1)
        self.add_worker_projection(status="OFFLINE")
        self.add_logical_plugin()

        status = self.run_ctl("status", "plugins")
        row = self.logical_row(status.stdout, "bellhop")
        self.assertIsNotNone(row)
        self.assertEqual("UNKNOWN", row[4])

    def test_worker_offline_deletes_plugin_rows(self):
        self.create_runtime(os.getpid(), "master", ready=1)
        self.add_worker_projection()
        self.add_logical_plugin()
        with sqlite3.connect(self.data / "plugin_runtime.db") as database:
            database.execute("DELETE FROM plugin_runtime WHERE worker_endpoint='127.0.0.1:18720'")

        status = self.run_ctl("status", "plugins")
        self.assertIsNone(self.logical_row(status.stdout, "bellhop"))

    def test_plugins_filter_excludes_core_rows(self):
        self.create_runtime(os.getpid(), "master", ready=1)
        self.add_worker_projection()
        self.add_logical_plugin()
        result = self.run_ctl("status", "plugins")
        self.assertIsNotNone(self.logical_row(result.stdout, "bellhop"))
        self.assertIsNone(self.row(result.stdout, "master"))

    def test_explicit_plugin_stop_does_not_require_config_file(self):
        result = self.run_ctl("start", "plugin", "model", "bellhop")
        self.assertEqual(0, result.returncode, result.stderr)
        config = self.conf / "plugins" / "models" / "bellhop.yaml"
        config.unlink()

        stopped = self.run_ctl("stop", "plugin", "model", "bellhop")
        self.assertEqual(0, stopped.returncode, stopped.stderr)
        self.assertFalse(
            (self.run / "plugins" / "model-bellhop.pid").exists()
        )

    def test_ambiguous_plugin_name_requires_explicit_type(self):
        package = self.prefix / "packages" / "shared"
        package.mkdir()
        for kind in ("models", "hosts"):
            (self.conf / "plugins" / kind / "shared.yaml").write_text(
                "plugin:\n"
                "  package_dir: packages/shared\n"
                "  listen_endpoint: 0.0.0.0:18800\n"
                "  advertise_endpoint: 127.0.0.1:18800\n"
                "  worker_endpoint: 127.0.0.1:18720\n"
                "  db_path: data/plugin.db\n"
                "  protocol_version: 3\n",
                encoding="utf-8",
            )
        result = self.run_ctl("start", "plugin", "shared")
        self.assertNotEqual(0, result.returncode)
        self.assertIn("显式指定类型", result.stderr)

    def test_systemd_status_uses_main_pid_and_ready_projection(self):
        process = subprocess.Popen([str(self.bin / "dcp_master")])
        self.addCleanup(self.cleanup_process, process)
        self.create_runtime(process.pid, "master", ready=1)

        fake_bin = pathlib.Path(self.temporary.name) / "fake-systemd-status"
        fake_bin.mkdir()
        systemctl = fake_bin / "systemctl"
        systemctl.write_text(
            "#!/usr/bin/env bash\n"
            "if [[ \"$*\" == *\"--property=ActiveState\"* ]]; then\n"
            "  echo active\n"
            "elif [[ \"$*\" == *\"--property=MainPID\"* ]]; then\n"
            f"  echo {process.pid}\n"
            "else\n"
            "  exit 1\n"
            "fi\n",
            encoding="utf-8",
        )
        systemctl.chmod(0o755)
        result = self.run_ctl(
            "status",
            env={
                "DCP_PROCESS_MANAGER": "systemd",
                "PATH": f"{fake_bin}:{os.environ['PATH']}",
            },
        )
        self.assertEqual(0, result.returncode, result.stderr)
        self.assertEqual("RUNNING", self.row(result.stdout, "master")[3])

    def test_systemd_backend_routes_to_exact_unit(self):
        fake_bin = pathlib.Path(self.temporary.name) / "fake-systemd"
        fake_bin.mkdir()
        log = fake_bin / "systemctl.log"
        systemctl = fake_bin / "systemctl"
        systemctl.write_text(
            "#!/usr/bin/env bash\n"
            f"printf '%s\\n' \"$*\" >> {str(log)!r}\n",
            encoding="utf-8",
        )
        systemctl.chmod(0o755)
        env = {
            "DCP_PROCESS_MANAGER": "systemd",
            "PATH": f"{fake_bin}:{os.environ['PATH']}",
        }
        result = self.run_ctl(
            "start", "plugin", "model", "bellhop", env=env
        )
        self.assertEqual(0, result.returncode, result.stderr)
        self.assertEqual(
            "start dcp-model@bellhop.service", log.read_text().strip()
        )


if __name__ == "__main__":
    unittest.main()
