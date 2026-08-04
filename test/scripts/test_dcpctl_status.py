#!/usr/bin/env python3
"""dcpctl 手工/systemd 路由与可信三态状态测试。"""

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

    def create_runtime(self, owner_pid, mode, ready=1):
        path = self.data / "plugin_runtime.db"
        with sqlite3.connect(path) as database:
            database.executescript(
                """
                CREATE TABLE runtime_meta(
                    singleton INTEGER PRIMARY KEY,
                    owner_pid INTEGER,
                    mode TEXT,
                    ready INTEGER
                );
                CREATE TABLE worker_runtime(
                    worker_endpoint TEXT PRIMARY KEY,
                    status TEXT
                );
                CREATE TABLE plugin_runtime(
                    rpc_endpoint TEXT PRIMARY KEY,
                    plugin_id INTEGER,
                    process_id INTEGER,
                    status TEXT,
                    worker_endpoint TEXT
                );
                """
            )
            database.execute(
                "INSERT INTO runtime_meta VALUES(1,?,?,?)",
                (owner_pid, mode, ready),
            )
        return path

    def add_worker_projection(self, endpoint="127.0.0.1:18720"):
        with sqlite3.connect(self.data / "plugin_runtime.db") as database:
            database.execute(
                "INSERT INTO worker_runtime VALUES(?, 'ONLINE')",
                (endpoint,),
            )

    def add_plugin_projection(
        self,
        pid,
        endpoint="127.0.0.1:18721",
        plugin_id=7,
        status="RUNNING",
    ):
        with sqlite3.connect(self.data / "plugin_runtime.db") as database:
            database.execute(
                "INSERT INTO plugin_runtime VALUES(?,?,?,?,?)",
                (
                    endpoint,
                    plugin_id,
                    pid,
                    status,
                    "127.0.0.1:18720",
                ),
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

    def test_live_plugin_without_runtime_projection_is_unknown(self):
        result = self.run_ctl("start", "plugin", "model", "bellhop")
        self.assertEqual(0, result.returncode, result.stderr)
        self.addCleanup(self.cleanup_plugin, "model", "bellhop")
        status = self.run_ctl("status", "plugins")
        self.assertEqual(
            "UNKNOWN", self.row(status.stdout, "bellhop", "model")[3]
        )

    def test_plugin_running_requires_pid_and_runtime_match(self):
        self.assertEqual(0, self.run_ctl("start", "master").returncode)
        self.addCleanup(self.cleanup_core, "master")
        master_pid = int((self.run / "master.pid").read_text())

        self.assertEqual(
            0,
            self.run_ctl(
                "start", "plugin", "model", "bellhop"
            ).returncode,
        )
        self.addCleanup(self.cleanup_plugin, "model", "bellhop")
        pid = int((self.run / "plugins" / "model-bellhop.pid").read_text())

        self.create_runtime(master_pid, "master", ready=1)
        self.add_worker_projection()
        self.add_plugin_projection(pid)
        status = self.run_ctl("status", "plugins")
        row = self.row(status.stdout, "bellhop", "model")
        self.assertEqual("RUNNING", row[3])
        self.assertEqual("7", row[2])
        self.assertEqual("127.0.0.1:18720", row[5])
        self.assertEqual("127.0.0.1:18721", row[6])

    def test_runtime_pid_mismatch_is_unknown(self):
        self.assertEqual(0, self.run_ctl("start", "master").returncode)
        self.addCleanup(self.cleanup_core, "master")
        master_pid = int((self.run / "master.pid").read_text())

        self.assertEqual(
            0,
            self.run_ctl(
                "start", "plugin", "model", "bellhop"
            ).returncode,
        )
        self.addCleanup(self.cleanup_plugin, "model", "bellhop")
        self.create_runtime(master_pid, "master", ready=1)
        self.add_worker_projection()
        self.add_plugin_projection(12345)
        status = self.run_ctl("status", "plugins")
        self.assertEqual(
            "UNKNOWN", self.row(status.stdout, "bellhop", "model")[3]
        )

    def test_plugin_projection_from_stale_runtime_owner_is_unknown(self):
        self.assertEqual(
            0,
            self.run_ctl("start", "plugin", "model", "bellhop").returncode,
        )
        self.addCleanup(self.cleanup_plugin, "model", "bellhop")
        pid = int((self.run / "plugins" / "model-bellhop.pid").read_text())

        self.create_runtime(999999, "master", ready=1)
        self.add_worker_projection()
        self.add_plugin_projection(pid)

        status = self.run_ctl("status", "plugins")
        self.assertEqual(
            "UNKNOWN", self.row(status.stdout, "bellhop", "model")[3]
        )

    def test_plugins_filter_excludes_core_rows(self):
        result = self.run_ctl("status", "plugins")
        self.assertIsNotNone(self.row(result.stdout, "bellhop", "model"))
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
