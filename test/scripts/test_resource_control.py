#!/usr/bin/env python3
"""资源配置合同及真实 cgroup v2 专项；真实专项只操作本测试创建的临时子树。"""

import json
import os
from pathlib import Path
import signal
import subprocess
import sys
import tempfile
import time
import unittest
from unittest import mock
import uuid

kRoot = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(kRoot / "scripts/deploy"))

import resource_control as resources

kLimits = {"memory_max_bytes": 64 * 1024 * 1024, "managed_memory_bytes": 32 * 1024 * 1024,
           "working_memory_bytes": 8 * 1024 * 1024}
kReal = "--real-cgroup" in sys.argv
if kReal:
    sys.argv.remove("--real-cgroup")


class ResourceConfigurationTest(unittest.TestCase):
    def test_explicit_limits_are_required_and_must_leave_system_headroom(self):
        resources.validate_memory_limits(kLimits, model=True)
        for field in ("memory_max_bytes", "managed_memory_bytes", "working_memory_bytes"):
            for value in (None, 0, -1, True, "1024"):
                with self.subTest(field=field, value=value), self.assertRaises(ValueError):
                    resources.validate_memory_limits(dict(kLimits, **{field: value}), model=True)
        for managed in (kLimits["memory_max_bytes"], kLimits["memory_max_bytes"] + 1):
            with self.assertRaises(ValueError):
                resources.validate_memory_limits(dict(kLimits, managed_memory_bytes=managed))

    def test_manual_root_is_never_inferred_from_the_callers_session(self):
        with mock.patch.dict(os.environ, {}, clear=True), self.assertRaisesRegex(ValueError, "显式配置"):
            resources.configured_root({"service_manager": "manual"})

    def test_systemd_offline_cli_does_not_repurpose_an_unrelated_cgroup(self):
        with mock.patch.dict(os.environ, {}, clear=True), \
             mock.patch.object(resources, "current_cgroup", return_value=Path("/sys/fs/cgroup/init.scope")), \
             self.assertRaisesRegex(ValueError, "离线资源校验"):
            resources.configured_root({"service_manager": "systemd"})

    def test_systemd_start_uses_its_current_delegation_after_manual_migration(self):
        root = Path("/sys/fs/cgroup/system.slice/dcp-watchdog.service")
        with mock.patch.dict(os.environ, {}, clear=True), \
             mock.patch.object(resources, "current_cgroup", return_value=root), \
             mock.patch.object(Path, "resolve", side_effect=lambda strict: root):
            selected = resources.configured_root({"service_manager": "systemd",
                                                  "cgroup_root": "/sys/fs/cgroup/old-manual"})
        self.assertEqual(selected, root)

    def test_watchdog_moves_before_enabling_controller_and_refuses_existing_threads(self):
        root = Path("/sys/fs/cgroup/dcp-test")
        writes = []
        with mock.patch.object(resources, "configured_root", return_value=root), \
             mock.patch.object(resources, "_require_memory"), \
             mock.patch.object(Path, "iterdir", return_value=iter([Path("task")])), \
             mock.patch.object(Path, "mkdir"), \
             mock.patch.object(Path, "read_text", return_value=str(os.getpid())), \
             mock.patch.object(resources, "ResourceController"), \
             mock.patch.object(resources, "_write", side_effect=lambda path, value: writes.append((path, value))), \
             mock.patch.dict(os.environ):
            resources.prepare_watchdog_root({})

        self.assertEqual(writes, [(root / "watchdog/cgroup.procs", os.getpid()),
                                  (root / "cgroup.subtree_control", "+memory")])
        with mock.patch.object(Path, "iterdir", return_value=iter([Path("task1"), Path("task2")])), \
             self.assertRaisesRegex(ValueError, "创建任何线程前"):
            resources.prepare_watchdog_root({})

    def test_readonly_native_inspection_does_not_require_execution_delegation(self):
        command = ["native-model", "--inspect", "--model_dir=package"]
        with mock.patch.object(os, "execvpe", side_effect=SystemExit) as execute, self.assertRaises(SystemExit):
            resources.run_configured(command)
        execute.assert_called_once_with(command[0], command, os.environ)

    def test_foreground_uses_native_startup_description_without_parsing_model_flags(self):
        command = ["native-model", "--model_dir=package", "--working_memory_bytes=caller-value"]
        description = dict(kLimits, adapter="model", working_memory_bytes=0)
        with mock.patch.object(resources.subprocess, "check_output", return_value=json.dumps(description)) as describe, \
             mock.patch.object(resources, "ResourceController") as controller, \
             self.assertRaisesRegex(ValueError, "working_memory_bytes"):
            resources.run_configured(command)
        describe.assert_called_once_with([*command, "--describe_config"], text=True, timeout=10)
        controller.assert_not_called()

    def test_readonly_startup_description_also_bypasses_execution_delegation(self):
        command = ["native-model", "--describe_config", "--model_dir=package"]
        with mock.patch.object(os, "execvpe", side_effect=SystemExit) as execute, self.assertRaises(SystemExit):
            resources.run_configured(command)
        execute.assert_called_once_with(command[0], command, os.environ)

    def test_describe_overrides_verify_in_native_flags_and_preserves_the_business_command(self):
        for verify in (None, "--verify", "--verify=true", "--verify=false"):
            with self.subTest(verify=verify):
                command = ["native", "--config=instance"]
                if verify is not None:
                    command.append(verify)
                original = list(command)
                group = mock.Mock()
                group.command.side_effect = lambda actual: ["bounded", *actual]
                group.populated.return_value = False
                process = mock.Mock()
                process.wait.return_value = 0
                with mock.patch.object(resources.subprocess, "check_output", return_value=json.dumps(kLimits)) as describe, \
                     mock.patch.object(resources, "configured_root", return_value=Path("/delegated")), \
                     mock.patch.object(resources, "ResourceController") as controller, \
                     mock.patch.object(resources.subprocess, "Popen", return_value=process) as launch:
                    controller.return_value.create.return_value = group
                    self.assertEqual(resources.run_configured(command), 0)
                expected = [*original]
                if verify is not None:
                    expected.append("--verify=false")
                describe.assert_called_once_with([*expected, "--describe_config"], text=True, timeout=10)
                group.command.assert_called_once_with(original)
                launch.assert_called_once_with(["bounded", *original])
                self.assertEqual(command, original)

    def test_unrecognized_readonly_boolean_forms_never_bypass_the_bounded_start_path(self):
        for flag in ("--inspect=true", "--inspect=false", "--describe_config=true", "--describe_config=false"):
            with self.subTest(flag=flag), \
                 mock.patch.object(resources.subprocess, "check_output",
                                   side_effect=subprocess.CalledProcessError(1, "native")) as describe, \
                 mock.patch.object(os, "execvpe") as execute, \
                 self.assertRaises(subprocess.CalledProcessError):
                resources.run_configured(["native", flag])
            describe.assert_called_once_with(["native", flag, "--describe_config"], text=True, timeout=10)
            execute.assert_not_called()


@unittest.skipUnless(kReal, "真实 cgroup 验收需显式传 --real-cgroup，并提供 root 对测试子树的创建权限")
class RealCgroupTest(unittest.TestCase):
    def setUp(self):
        self.root = resources.kCgroupMount / ("dcp-resource-test-" + uuid.uuid4().hex)
        self.root.mkdir()
        self.controller = resources.ResourceController(self.root)
        self.groups = []
        self.processes = []
        self.temporary = tempfile.TemporaryDirectory(prefix="dcp-resource-evidence-")
        self.addCleanup(self.cleanup)

    def cleanup(self):
        for group in self.groups:
            if group.path.exists():
                group.kill()
        for process in self.processes:
            try:
                process.wait(timeout=5)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait()
            for stream in (process.stdout, process.stderr):
                if stream is not None:
                    stream.close()
        deadline = time.monotonic() + 5
        while any(group.path.exists() and group.populated() for group in self.groups) and time.monotonic() < deadline:
            time.sleep(.01)
        for path in sorted(self.root.rglob("*"), key=lambda value: len(value.parts), reverse=True):
            if path.is_dir():
                path.rmdir()
        self.root.rmdir()
        self.temporary.cleanup()

    def launch(self, name, source):
        group = self.controller.create(name, kLimits)
        self.groups.append(group)
        process = subprocess.Popen(group.command([sys.executable, "-B", "-c", source]),
                                   stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        self.processes.append(process)
        return group, process

    def wait_empty(self, group):
        deadline = time.monotonic() + 5
        while group.populated() and time.monotonic() < deadline:
            time.sleep(.01)
        self.assertFalse(group.populated())

    def test_launcher_enters_before_exec_and_pid_is_unchanged(self):
        source = "import os,pathlib,json;print(json.dumps({'pid':os.getpid(),'group':pathlib.Path('/proc/self/cgroup').read_text()}))"
        group, process = self.launch("identity", source)
        output, error = process.communicate(timeout=5)
        self.assertEqual(process.returncode, 0, error)
        value = json.loads(output)
        self.assertEqual(value["pid"], process.pid)
        self.assertIn(str(group.path.relative_to(resources.kCgroupMount)), value["group"])
        self.assertEqual(group.snapshot()["effective_memory_max_bytes"], kLimits["memory_max_bytes"])
        self.assertEqual((group.path / "memory.swap.max").read_text().strip(), "0")
        self.assertEqual((group.path / "memory.oom.group").read_text().strip(), "1")
        self.wait_empty(group)

    def test_ancestor_limit_is_checked_before_creating_the_process(self):
        (self.root / "memory.max").write_text(str(kLimits["memory_max_bytes"] - 4096))
        with self.assertRaisesRegex(ValueError, "祖先上限"):
            self.controller.create("too-large", kLimits)
        self.assertFalse(any(path.is_dir() for path in self.root.iterdir()))

    def test_oom_is_confined_to_one_generation_and_watchdog_leaf_survives(self):
        root = str(self.root)
        setup = ("import sys,json,os;sys.path.insert(0," + repr(str(kRoot / "scripts/deploy")) + ");"
                 "import resource_control as r;r.prepare_watchdog_root({'service_manager':'manual','cgroup_root':" +
                 repr(root) + "});print('watcher-ready',flush=True);import time;time.sleep(10)")
        watcher = subprocess.Popen([sys.executable, "-B", "-c", setup], stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                   text=True)
        self.processes.append(watcher)
        self.assertEqual(watcher.stdout.readline().strip(), "watcher-ready")
        source = "import os,time;pid=os.fork();data=bytearray(128*1024*1024);time.sleep(10)"
        group, process = self.launch("oom", source)
        process.communicate(timeout=10)
        self.wait_empty(group)
        self.assertEqual(process.returncode, -signal.SIGKILL)
        self.assertGreaterEqual(group.snapshot()["memory_events"]["oom_kill"], 1)
        self.assertIsNone(watcher.poll())
        watcher.terminate()
        watcher.communicate(timeout=5)

    def test_descendants_inherit_group_and_kill_cannot_reach_siblings(self):
        source = "import os,time;os.fork();print('ready',flush=True);time.sleep(30)"
        group, process = self.launch("family", source)
        self.assertEqual(process.stdout.readline().strip(), "ready")
        deadline = time.monotonic() + 5
        while len((group.path / "cgroup.procs").read_text().split()) < 2 and time.monotonic() < deadline:
            time.sleep(.01)
        self.assertGreaterEqual(len((group.path / "cgroup.procs").read_text().split()), 2)
        sibling, other = self.launch("sibling", "import time;print('ready',flush=True);time.sleep(30)")
        self.assertEqual(other.stdout.readline().strip(), "ready")
        group.kill()
        process.communicate(timeout=5)
        self.wait_empty(group)
        self.assertIsNone(other.poll())
        self.assertTrue(sibling.populated())

    def test_verifier_uses_the_same_limit_and_always_cleans_its_children(self):
        evidence = Path(self.temporary.name) / "verify.json"
        program = Path(self.temporary.name) / "verify.py"
        program.write_text("import json,os,pathlib,time\n"
                           "pathlib.Path(" + repr(str(evidence)) + ").write_text(pathlib.Path('/proc/self/cgroup').read_text())\n"
                           "if os.fork() == 0: time.sleep(30)\n")
        with mock.patch.dict(os.environ, {"DCP_CGROUP_ROOT": str(self.root)}):
            resources.verify_process([sys.executable, str(program)], kLimits, {"service_manager": "manual"},
                                     cwd=kRoot, timeout=5)
        self.assertIn("/verify-", evidence.read_text())
        self.assertFalse(any(path.is_dir() for path in self.root.iterdir()))

    def test_real_oom_restarts_are_bounded_and_watchdog_completes_shutdown(self):
        helper = Path(self.temporary.name) / "supervisor.py"
        prefix = Path(self.temporary.name) / "installation"
        source = r'''
import asyncio,json,sys,time
from pathlib import Path
sys.path.insert(0, sys.argv[1])
from deployment_state import ProcessTarget
from resource_control import prepare_watchdog_root
from watchdog import Watchdog
root,prefix=Path(sys.argv[2]),Path(sys.argv[3])
limits={"memory_max_bytes":64*1024*1024,"managed_memory_bytes":32*1024*1024}
resources=prepare_watchdog_root({"service_manager":"manual","cgroup_root":str(root)})
def target(prefix,kind,name):
    description=dict(limits,role="control",rpc_endpoint="test",projection_path=str(prefix/"runtime.db"))
    return ProcessTarget(program=Path(sys.executable),command=[sys.executable,"-c",
        "import time;time.sleep(.1);data=bytearray(128*1024*1024);time.sleep(10)"],
        record_path=prefix/"run/platform.pid",config_path=prefix/"conf/platform.yaml",description=description)
async def main():
    supervisor=Watchdog(prefix,lambda _: {"enabled_instances":[]},target,resources=resources)
    supervisor._retry_delay=.01
    supervisor._shutdown_timeout=.5
    async def ready(*args): pass
    supervisor._wait_startup_projection=ready
    running=asyncio.create_task(supervisor.serve())
    deadline=time.monotonic()+10
    while time.monotonic()<deadline and not running.done():
        status=supervisor.status()["children"][0]
        if status["budget_exhausted"]:
            print(json.dumps({"starts":status["starts_in_window"],"events":status["resources"]["memory_events"],
                              "watchdog_alive":True}),flush=True)
            break
        await asyncio.sleep(.02)
    else: raise RuntimeError("OOM 重启没有在期限内耗尽额度")
    supervisor.shutdown()
    await running
asyncio.run(main())
'''
        helper.write_text(source)
        process = subprocess.Popen([sys.executable, "-B", str(helper), str(kRoot / "scripts/deploy"),
                                    str(self.root), str(prefix)], stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                   text=True)
        self.processes.append(process)
        output, error = process.communicate(timeout=15)
        self.assertEqual(process.returncode, 0, output + error)
        evidence = json.loads(next(line for line in output.splitlines() if line.startswith("{")))
        self.assertEqual(evidence["starts"], 3)
        self.assertGreaterEqual(evidence["events"]["oom_kill"], 1)
        self.assertTrue(evidence["watchdog_alive"])

    def test_foreground_entry_reads_native_limits_and_reuses_the_internal_launcher(self):
        program = Path(self.temporary.name) / "native.py"
        program.write_text("import json,os,pathlib,sys\n"
                           "if '--describe_config' in sys.argv:\n"
                           " print(json.dumps(" + repr(kLimits) + "))\n"
                           "else:\n"
                           " print(json.dumps({'pid':os.getpid(),'group':pathlib.Path('/proc/self/cgroup').read_text(),'arguments':sys.argv[1:]}))\n")
        command = [sys.executable, "-B", str(kRoot / "scripts/deploy/resource_control.py"), "--run-configured",
                   "--cgroup-root", str(self.root), "--", sys.executable, "-B", str(program), "--verify=true"]
        process = subprocess.Popen(command, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        self.processes.append(process)
        output, error = process.communicate(timeout=5)
        self.assertEqual(process.returncode, 0, error)
        evidence = json.loads(output)
        self.assertEqual(evidence["arguments"], ["--verify=true"])
        self.assertIn(str(self.root.relative_to(resources.kCgroupMount)) + "/foreground-", evidence["group"])
        self.assertFalse(any(path.is_dir() for path in self.root.iterdir()))

    def test_test_fixture_timeout_closes_descendants_before_draining_output_pipes(self):
        sys.path.insert(0, str(kRoot / "test/support"))
        from cgroup_process import run_bounded
        with mock.patch.dict(os.environ, {"DCP_TEST_CGROUP_ROOT": str(self.root)}):
            before = time.monotonic()
            with self.assertRaises(subprocess.TimeoutExpired):
                run_bounded([sys.executable, "-c", "import os,time;os.fork();time.sleep(30)"],
                            capture_output=True, timeout=.1)
            self.assertLess(time.monotonic() - before, 3)
        self.assertFalse(any(path.is_dir() for path in self.root.iterdir()))


if __name__ == "__main__":
    unittest.main()
