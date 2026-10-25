#!/usr/bin/env python3
"""以临时控制目录模拟 cgroupfs 文件生命周期，验证真实资源控制实现；兼容 Python 3.7。"""

from contextlib import ExitStack
import errno
import os
from pathlib import Path
import signal
import sys
import tempfile
import threading
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts/deploy"))

from cgroup_layout import detect_hierarchy
import resource_control as resources

kLimit = 64 * 1024 * 1024
kLimits = {"memory_max_bytes": kLimit, "managed_memory_bytes": kLimit // 2}
kUnlimited = (1 << 63) - 4096


class CgroupFiles:
    """只模拟内核生成控制文件、写入回读和目录回收，不替代资源规则及层级解析。"""

    def __init__(self, root, version=1, memsw=True, mount_root="/"):
        self.root = root
        self.version = version
        self.memsw = memsw
        self.mount_root = Path(mount_root)
        self.memory = root / "memory"
        self.freezer = root / "freezer"
        self.memory.mkdir()
        self.freezer.mkdir()
        self.delegated = self.memory / "delegated"
        self.delegated.mkdir()
        (self.memory / "session").mkdir()
        (self.freezer / "session").mkdir()
        self.membership = root / "membership"
        self.mountinfo = root / "mountinfo"
        self.swaps = root / "swaps"
        self.swaps.write_text("Filename\tType\tSize\tUsed\tPriority\n")
        self.tasks = root / "process-tasks"
        self.tasks.mkdir()
        (self.tasks / "1").mkdir()
        memory_path = self.mount_root / "session"
        if version == 1:
            self.membership.write_text("2:memory:" + str(memory_path) + "\n3:freezer:/session\n")
        else:
            self.membership.write_text("0::" + str(memory_path) + "\n")
        self.mountinfo.write_text(
            "31 20 0:27 {} {} rw - {} cgroup {}\n32 20 0:28 / {} rw - cgroup cgroup rw,freezer\n".format(
                self.mount_root, self.memory, "cgroup" if version == 1 else "cgroup2",
                "rw,memory" if version == 1 else "rw", self.freezer))
        self.writes = []
        self.removed = []
        self.kill_signals = []
        self.control_names = {}
        self.freezing = False
        self.fail_write = None
        self.ignore_write = None
        self.hidden_memory_limit = kUnlimited
        self.hidden_memsw_limit = kUnlimited
        self.include_hierarchical_memory = True
        self.include_hierarchical_memsw = True
        self.include_oom_kill = True
        self.original_mkdir = Path.mkdir
        self.original_rmdir = Path.rmdir
        for path in (self.memory, self.delegated, self.memory / "session"):
            self.controls(path, "memory")
        for path in (self.freezer, self.freezer / "session"):
            self.controls(path, "freezer")

    @staticmethod
    def within(path, root):
        try:
            path.relative_to(root)
            return True
        except ValueError:
            return False

    def controls(self, path, kind):
        values = {"cgroup.procs": "", "tasks": ""}
        if kind == "freezer":
            values["freezer.state"] = "THAWED"
        elif self.version == 1:
            values.update({"memory.limit_in_bytes": str(kUnlimited), "memory.swappiness": "60",
                           "memory.use_hierarchy": "1", "memory.usage_in_bytes": "0",
                           "memory.max_usage_in_bytes": "0", "memory.failcnt": "0",
                           "memory.oom_control": self.oom_text(), "memory.stat": ""})
            if self.memsw:
                values["memory.memsw.limit_in_bytes"] = str(kUnlimited)
        else:
            values.update({"memory.max": "max", "memory.swap.max": "max", "memory.oom.group": "0",
                           "memory.current": "0", "memory.peak": "0", "memory.events": "oom 0\noom_kill 0\n",
                           "cgroup.events": "populated 0\n", "cgroup.controllers": "memory",
                           "cgroup.subtree_control": "", "cgroup.kill": "", "cgroup.threads": ""})
        for name, content in values.items():
            (path / name).write_text(content)
        self.control_names[path] = set(values)
        if kind == "memory" and self.version == 1:
            self.update_statistics(path)

    def oom_text(self, disabled=0, under_oom=0, killed=0):
        text = "oom_kill_disable {}\nunder_oom {}\n".format(disabled, under_oom)
        if self.include_oom_kill:
            text += "oom_kill {}\n".format(killed)
        return text

    def update_statistics(self, path):
        memory = self.hidden_memory_limit
        memsw = self.hidden_memsw_limit
        current = path
        while self.within(current, self.memory):
            limit = current / "memory.limit_in_bytes"
            combined = current / "memory.memsw.limit_in_bytes"
            if limit.exists():
                memory = min(memory, int(limit.read_text()))
            if combined.exists():
                memsw = min(memsw, int(combined.read_text()))
            current = current.parent
        stats = []
        if self.include_hierarchical_memory:
            stats.append("hierarchical_memory_limit " + str(memory))
        if self.memsw and self.include_hierarchical_memsw:
            stats.append("hierarchical_memsw_limit " + str(memsw))
        (path / "memory.stat").write_text("\n".join(stats) + "\n")

    def mkdir(self, path, *arguments, **options):
        existed = path.exists()
        result = self.original_mkdir(path, *arguments, **options)
        if not existed:
            if self.within(path, self.memory):
                self.controls(path, "memory")
            elif self.within(path, self.freezer):
                self.controls(path, "freezer")
        return result

    def rmdir(self, path):
        if self.within(path, self.memory) or self.within(path, self.freezer):
            # cgroupfs 控制文件是内核对象，rmdir 不要求逐个 unlink；普通目录模拟其语义。
            entries = list(path.iterdir())
            membership = path / "cgroup.procs"
            if membership.exists() and membership.read_text().strip():
                raise OSError(errno.EBUSY, "资源叶仍有进程", str(path))
            if not any(entry.is_dir() for entry in entries) and all(
                    entry.name in self.control_names.get(path, set()) for entry in entries):
                for entry in entries:
                    entry.unlink()
                self.removed.append(path)
        return self.original_rmdir(path)

    def write(self, path, value):
        value = str(value)
        self.writes.append((path, value))
        if self.fail_write and self.fail_write(path, value):
            raise PermissionError("注入控制文件写入失败：" + path.name)
        if self.ignore_write and self.ignore_write(path, value):
            return
        if path.name == "memory.limit_in_bytes":
            combined = path.parent / "memory.memsw.limit_in_bytes"
            if combined.exists() and int(value) > int(combined.read_text()):
                raise OSError(errno.EINVAL, "memory 额度不能超过 memory+swap 额度")
        elif path.name == "memory.memsw.limit_in_bytes":
            if int(value) < int((path.parent / "memory.limit_in_bytes").read_text()):
                raise OSError(errno.EINVAL, "memory+swap 额度不能小于 memory 额度")
        elif path.name == "cgroup.procs":
            self.move_process(path, int(value))
            return
        if path.name == "memory.oom_control":
            value = self.oom_text(disabled=int(value))
        elif path.name == "cgroup.subtree_control":
            value = value.lstrip("+")
        elif path.name == "freezer.state" and value == "FROZEN" and self.freezing:
            value = "FREEZING"
        path.write_text(value)
        if path.name in {"memory.limit_in_bytes", "memory.memsw.limit_in_bytes"}:
            self.update_statistics(path.parent)

    def move_process(self, path, pid):
        mount = self.memory if self.within(path, self.memory) else self.freezer
        for membership in mount.rglob("cgroup.procs"):
            pids = set(membership.read_text().split())
            pids.discard(str(pid))
            if membership == path:
                pids.add(str(pid))
            membership.write_text("\n".join(sorted(pids)))
        if pid != os.getpid():
            return
        lines = []
        for line in self.membership.read_text().splitlines():
            hierarchy, controllers, member = line.split(":", 2)
            if mount == self.memory and ("memory" in controllers.split(",") or hierarchy == "0"):
                member = str(self.mount_root / path.parent.relative_to(mount))
            elif mount == self.freezer and "freezer" in controllers.split(","):
                member = str(Path("/") / path.parent.relative_to(mount))
            lines.append(":".join((hierarchy, controllers, member)))
        self.membership.write_text("\n".join(lines) + "\n")

    def detect(self, controller="memory", membership_path=None, mountinfo_path=None):
        if membership_path is None:
            membership_path = self.membership
        else:
            # 保留实际解析逻辑，仅将受测 PID 的 /proc 路径映射到夹具 proc 文本。
            membership_path = self.root / "proc" / Path(membership_path).parent.name / "cgroup"
        return detect_hierarchy(controller, membership_path, self.mountinfo)

    def process(self, pid, *, memory, freezer):
        path = self.root / "proc" / str(pid)
        path.mkdir(parents=True, exist_ok=True)
        path.joinpath("cgroup").write_text(
            "2:memory:{}\n3:freezer:{}\n".format(
                self.mount_root / memory.relative_to(self.memory), Path("/") / freezer.relative_to(self.freezer)))

    def install(self, stack):
        stack.enter_context(mock.patch.dict(os.environ))
        os.environ.pop("DCP_CGROUP_ROOT", None)
        stack.enter_context(mock.patch.object(Path, "mkdir", lambda path, *args, **kwargs: self.mkdir(path, *args, **kwargs)))
        stack.enter_context(mock.patch.object(Path, "rmdir", lambda path: self.rmdir(path)))
        stack.enter_context(mock.patch.object(resources, "detect_hierarchy", side_effect=self.detect))
        stack.enter_context(mock.patch.object(resources, "_write", side_effect=self.write))
        stack.enter_context(mock.patch.object(resources, "kSwapsPath", self.swaps))
        stack.enter_context(mock.patch.object(resources, "kTasksPath", self.tasks))


class CgroupBackendTest(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory(prefix="dcp-cgroup-backend-")
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)
        self.stack = ExitStack()
        self.addCleanup(self.stack.close)

    def fixture(self, **options):
        fixture = CgroupFiles(self.root, **options)
        fixture.install(self.stack)
        return fixture

    def test_v1_creation_configures_real_controls_and_dual_entry_arguments(self):
        fixture = self.fixture()
        controller = resources.ResourceController(fixture.delegated)
        group = controller.create("instance", kLimits)
        expected = {"memory.limit_in_bytes": str(kLimit), "memory.memsw.limit_in_bytes": str(kLimit),
                    "memory.swappiness": "0", "memory.use_hierarchy": "1"}
        for name, value in expected.items():
            self.assertEqual((group.path / name).read_text(), value)
        self.assertIn("oom_kill_disable 0", (group.path / "memory.oom_control").read_text())
        self.assertTrue(group.freezer_path.is_dir())
        command = group.command(["native", "argument with spaces"])
        self.assertEqual(command[command.index("--freezer") + 1], str(group.freezer_path))
        self.assertEqual(command[command.index("--") + 1:], ["native", "argument with spaces"])
        self.assertEqual(command[command.index("--enter") + 1], str(group.path))

    def test_v1_without_memsw_can_run_only_when_system_has_no_swap(self):
        fixture = self.fixture(memsw=False)
        group = resources.ResourceController(fixture.delegated).create("instance", kLimits)
        self.assertFalse((group.path / "memory.memsw.limit_in_bytes").exists())
        self.assertEqual(group.snapshot()["effective_memory_max_bytes"], kLimit)

    def test_v1_with_memsw_does_not_require_visible_swap_state(self):
        fixture = self.fixture()
        fixture.swaps.unlink()
        controller = resources.ResourceController(fixture.delegated)
        group = controller.create("missing-swap-state", kLimits)
        self.assertEqual((group.path / "memory.memsw.limit_in_bytes").read_text(), str(kLimit))
        self.assertEqual(group.snapshot()["effective_memory_max_bytes"], kLimit)
        group.remove()
        fixture.swaps.mkdir()
        group = resources.ResourceController(fixture.delegated).create("unreadable-swap-state", kLimits)
        self.assertEqual((group.path / "memory.memsw.limit_in_bytes").read_text(), str(kLimit))
        self.assertEqual(group.snapshot()["effective_memory_max_bytes"], kLimit)

    def test_v1_launcher_joins_freezer_then_memory_and_verifies_before_exec(self):
        fixture = self.fixture()
        group = resources.ResourceController(fixture.delegated).create("launch", kLimits)
        fixture.writes.clear()
        with mock.patch.object(resources.os, "execvpe", side_effect=SystemExit) as execute, \
             self.assertRaises(SystemExit):
            resources._enter(group.path, kLimit, ["native", "argument"], freezer=group.freezer_path)
        self.assertEqual(fixture.writes[:2], [(group.freezer_path / "cgroup.procs", str(os.getpid())),
                                            (group.path / "cgroup.procs", str(os.getpid()))])
        self.assertEqual(fixture.detect().current, group.path)
        self.assertEqual(fixture.detect("freezer").current, group.freezer_path)
        execute.assert_called_once_with("native", ["native", "argument"], os.environ)

    def test_v1_partial_launcher_entry_never_executes_and_remains_owned_by_freezer(self):
        fixture = self.fixture()
        group = resources.ResourceController(fixture.delegated).create("partial-launch", kLimits)
        fixture.fail_write = lambda path, value: path == group.path / "cgroup.procs"
        with mock.patch.object(resources.os, "execvpe") as execute, self.assertRaises(PermissionError):
            resources._enter(group.path, kLimit, ["native"], freezer=group.freezer_path)
        execute.assert_not_called()
        self.assertEqual(fixture.detect().current, fixture.memory / "session")
        self.assertEqual(fixture.detect("freezer").current, group.freezer_path)
        self.assertTrue(group.populated())

    def test_watchdog_and_launcher_reject_real_multitask_proc_views_before_migration(self):
        fixture = self.fixture()
        (fixture.tasks / "2").mkdir()
        with self.assertRaisesRegex(ValueError, "创建任何线程前"):
            resources.prepare_watchdog_root({"service_manager": "manual", "cgroup_root": str(fixture.delegated)})
        self.assertEqual(fixture.detect().current, fixture.memory / "session")
        self.assertEqual(fixture.detect("freezer").current, fixture.freezer / "session")
        group = resources.ResourceController(fixture.delegated).create("multitask", kLimits)
        fixture.writes.clear()
        with mock.patch.object(resources.os, "execvpe") as execute, self.assertRaisesRegex(ValueError, "单线程"):
            resources._enter(group.path, kLimit, ["native"], freezer=group.freezer_path)
        execute.assert_not_called()
        self.assertEqual(fixture.writes, [])
        self.assertEqual(fixture.detect().current, fixture.memory / "session")
        self.assertEqual(fixture.detect("freezer").current, fixture.freezer / "session")

    def test_v1_active_global_swap_keeps_configured_memory_and_combined_limits(self):
        fixture = self.fixture()
        fixture.swaps.write_text("Filename Type Size Used Priority\n/dev/swap partition 1024 0 -1\n")
        controller = resources.ResourceController(fixture.delegated)
        for limit in (32 * 1024 * 1024, 192 * 1024 * 1024):
            with self.subTest(memory_max_bytes=limit):
                limits = {"memory_max_bytes": limit, "managed_memory_bytes": limit // 2}
                group = controller.create("swap-" + str(limit), limits)
                self.assertEqual((group.path / "memory.limit_in_bytes").read_text(), str(limit))
                self.assertEqual((group.path / "memory.memsw.limit_in_bytes").read_text(), str(limit))
                self.assertEqual((group.path / "memory.swappiness").read_text(), "0")
                self.assertEqual(group.snapshot()["effective_memory_max_bytes"], limit)
                command = group.command(["native"])
                self.assertEqual(command[command.index("--memory-max-bytes") + 1], str(limit))

    def test_v1_active_global_swap_without_memsw_is_rejected_before_creating_groups(self):
        fixture = self.fixture(memsw=False)
        fixture.swaps.write_text("Filename Type Size Used Priority\n/dev/swap partition 1024 0 -1\n")
        with self.assertRaisesRegex(ValueError, "启用了系统 swap.*缺少 memory\\+swap"):
            resources.ResourceController(fixture.delegated)
        self.assertFalse(any(path.is_dir() for path in fixture.delegated.iterdir()))

    def test_v1_active_global_swap_requires_memsw_on_the_created_leaf(self):
        fixture = self.fixture()
        fixture.swaps.write_text("Filename Type Size Used Priority\n/dev/swap partition 1024 0 -1\n")
        controller = resources.ResourceController(fixture.delegated)
        fixture.memsw = False
        with self.assertRaisesRegex(ValueError, "本代缺少 memory\\+swap 合计限制"):
            controller.create("missing-memsw", kLimits)
        self.assertFalse(any(path.is_dir() for path in fixture.delegated.iterdir()))
        self.assertFalse(any(path.is_dir() for path in controller.freezer_root.iterdir()))

    def test_v1_memsw_readback_above_configured_limit_rolls_back_both_leaves(self):
        fixture = self.fixture()
        fixture.swaps.write_text("Filename Type Size Used Priority\n/dev/swap partition 1024 0 -1\n")
        controller = resources.ResourceController(fixture.delegated)
        fixture.ignore_write = lambda path, value: path.name == "memory.memsw.limit_in_bytes"
        with self.assertRaisesRegex(ValueError, "memory\\+swap 合计额度与配置不符"):
            controller.create("wrong-memsw", kLimits)
        self.assertFalse(any(path.is_dir() for path in fixture.delegated.iterdir()))
        self.assertFalse(any(path.is_dir() for path in controller.freezer_root.iterdir()))

    def test_v1_requires_freezer_and_enabled_hierarchy(self):
        fixture = self.fixture()
        fixture.membership.write_text("2:memory:/session\n")
        with self.assertRaisesRegex(ValueError, "freezer"):
            resources.ResourceController(fixture.delegated)
        fixture.membership.write_text("2:memory:/session\n3:freezer:/session\n")
        (fixture.delegated / "memory.use_hierarchy").write_text("0")
        fixture.ignore_write = lambda path, value: path.name == "memory.use_hierarchy"
        with self.assertRaisesRegex(ValueError, "无法启用层级"):
            resources.ResourceController(fixture.delegated)

    def test_v1_creation_failure_rolls_back_both_partially_created_leaves(self):
        fixture = self.fixture()
        controller = resources.ResourceController(fixture.delegated)
        fixture.fail_write = lambda path, value: path.name == "memory.memsw.limit_in_bytes"
        with self.assertRaises(PermissionError):
            controller.create("broken", kLimits)
        self.assertFalse(any(path.is_dir() for path in fixture.delegated.iterdir()))
        self.assertFalse(any(path.is_dir() for path in controller.freezer_root.iterdir()))
        self.assertEqual(len(fixture.removed), 2)

    def test_v1_requires_oom_kill_counter_and_rolls_back_when_it_is_missing(self):
        fixture = self.fixture()
        controller = resources.ResourceController(fixture.delegated)
        fixture.include_oom_kill = False
        with self.assertRaisesRegex(ValueError, "OOM 事件计数"):
            controller.create("missing-counter", kLimits)
        self.assertFalse(any(path.is_dir() for path in fixture.delegated.iterdir()))
        self.assertFalse(any(path.is_dir() for path in controller.freezer_root.iterdir()))

    def test_v1_visible_ancestor_limit_is_enforced_before_execution(self):
        fixture = self.fixture()
        (fixture.delegated / "memory.limit_in_bytes").write_text(str(kLimit - 4096))
        controller = resources.ResourceController(fixture.delegated)
        with self.assertRaisesRegex(ValueError, "祖先上限"):
            controller.create("too-large", kLimits)
        self.assertFalse(any(path.is_dir() for path in fixture.delegated.iterdir()))

    def test_v1_preexisting_frozen_root_is_rejected_before_joining_observer(self):
        fixture = self.fixture()
        previous = resources.ResourceController(fixture.delegated)
        (previous.freezer_root / "freezer.state").write_text("FROZEN")
        with self.assertRaisesRegex(ValueError, "冻结|freezer"):
            resources.prepare_watchdog_root({"service_manager": "manual", "cgroup_root": str(fixture.delegated)})
        self.assertEqual(fixture.detect().current, fixture.memory / "session")
        self.assertEqual(fixture.detect("freezer").current, fixture.freezer / "session")
        self.assertEqual((previous.freezer_root / "freezer.state").read_text(), "FROZEN")

    def test_v1_hidden_ancestor_limits_are_read_from_kernel_statistics(self):
        fixture = self.fixture(mount_root="/hidden")
        fixture.hidden_memory_limit = kLimit - 4096
        controller = resources.ResourceController(fixture.delegated)
        with self.assertRaisesRegex(ValueError, "祖先上限"):
            controller.create("hidden-parent", kLimits)

    def test_v1_nonroot_view_cannot_ignore_missing_hierarchical_statistics(self):
        fixture = self.fixture(mount_root="/hidden")
        controller = resources.ResourceController(fixture.delegated)
        fixture.include_hierarchical_memory = False
        with self.assertRaisesRegex(ValueError, "祖先|hierarchical"):
            controller.create("hidden-memory", kLimits)
        fixture.include_hierarchical_memory = True
        fixture.include_hierarchical_memsw = False
        with self.assertRaisesRegex(ValueError, "祖先|hierarchical"):
            controller.create("hidden-memsw", kLimits)

    def test_v1_snapshot_does_not_misreport_limit_hits_as_oom_events(self):
        fixture = self.fixture()
        group = resources.ResourceController(fixture.delegated).create("snapshot", kLimits)
        (group.path / "memory.failcnt").write_text("91")
        (group.path / "memory.usage_in_bytes").write_text("8192")
        (group.path / "memory.max_usage_in_bytes").write_text("16384")
        snapshot = group.snapshot()
        self.assertEqual(snapshot["cgroup_version"], 1)
        self.assertEqual(snapshot["memory_current_bytes"], 8192)
        self.assertEqual(snapshot["memory_peak_bytes"], 16384)
        self.assertEqual(snapshot["memory_events"]["max"], 91)
        self.assertEqual(snapshot["memory_events"].get("oom", 0), 0)
        self.assertEqual(snapshot["memory_events"]["oom_kill"], 0)
        self.assertFalse(group.oom_detected())
        (group.path / "memory.oom_control").write_text(fixture.oom_text(killed=1))
        self.assertTrue(group.oom_detected())
        (group.path / "memory.oom_control").write_text(fixture.oom_text(under_oom=1))
        self.assertTrue(group.oom_detected())

    def populated_group(self, fixture):
        group = resources.ResourceController(fixture.delegated).create("family", kLimits)
        (group.path / "cgroup.procs").write_text("101\n")
        (group.freezer_path / "cgroup.procs").write_text("101\n")
        fixture.process(101, memory=group.path, freezer=group.freezer_path)
        return group

    def test_v1_kill_freezes_only_its_generation_and_always_thaws(self):
        fixture = self.fixture()
        group = self.populated_group(fixture)
        child_memory, child_freezer = group.path / "child", group.freezer_path / "child"
        child_memory.mkdir()
        child_freezer.mkdir()
        (child_memory / "cgroup.procs").write_text("102")
        (child_freezer / "cgroup.procs").write_text("102\n103")
        fixture.process(102, memory=child_memory, freezer=child_freezer)
        fixture.process(103, memory=group.path, freezer=fixture.freezer / "session")
        with mock.patch.object(resources.os, "kill") as kill:
            group.kill()
        self.assertEqual({call[0] for call in kill.call_args_list}, {(101, signal.SIGKILL), (102, signal.SIGKILL)})
        self.assertEqual((group.freezer_path / "freezer.state").read_text(), "THAWED")
        self.assertIn((group.freezer_path / "freezer.state", "FROZEN"), fixture.writes)

    def test_v1_freezing_timeout_preserves_leaves_and_thaws_without_signalling(self):
        fixture = self.fixture()
        group = self.populated_group(fixture)
        fixture.freezing = True
        with mock.patch.object(resources, "kFreezeTimeoutSeconds", 0), \
             mock.patch.object(resources.os, "kill") as kill, self.assertRaisesRegex(ValueError, "冻结超时"):
            group.kill()
        kill.assert_not_called()
        self.assertEqual((group.freezer_path / "freezer.state").read_text(), "THAWED")
        self.assertTrue(group.path.exists())
        self.assertTrue(group.freezer_path.exists())

    def test_v1_signal_permission_failure_still_thaws(self):
        fixture = self.fixture()
        group = self.populated_group(fixture)
        with mock.patch.object(resources.os, "kill", side_effect=PermissionError("禁止发送信号")), \
             self.assertRaises(PermissionError):
            group.kill()
        self.assertEqual((group.freezer_path / "freezer.state").read_text(), "THAWED")

    def test_v1_concurrent_kill_calls_keep_the_entire_freeze_cycle_serial(self):
        fixture = self.fixture()
        group = self.populated_group(fixture)
        first_freeze, second_freeze, release = threading.Event(), threading.Event(), threading.Event()
        second_started = threading.Event()
        freezes = []
        failures = []

        def block_first_freeze(path, value):
            if path.name == "freezer.state" and value == "FROZEN":
                freezes.append(path)
                if len(freezes) == 1:
                    first_freeze.set()
                    release.wait(2)
                else:
                    second_freeze.set()
            fixture.write(path, value)

        def kill_generation(started=None):
            if started is not None:
                started.set()
            try:
                group.kill()
            except BaseException as error:
                failures.append(error)

        with mock.patch.object(resources, "_write", side_effect=block_first_freeze), \
             mock.patch.object(resources.os, "kill"):
            first = threading.Thread(target=kill_generation)
            second = threading.Thread(target=kill_generation, args=(second_started,))
            first.start()
            try:
                self.assertTrue(first_freeze.wait(2))
                second.start()
                self.assertTrue(second_started.wait(2))
                self.assertFalse(second_freeze.wait(.1))
            finally:
                release.set()
                first.join(3)
                if second.ident is not None:
                    second.join(3)
        self.assertFalse(first.is_alive())
        self.assertFalse(second.is_alive())
        self.assertEqual(failures, [])
        self.assertTrue(second_freeze.is_set())
        self.assertEqual((group.freezer_path / "freezer.state").read_text(), "THAWED")

    def test_v1_freeze_write_failure_still_attempts_to_thaw(self):
        fixture = self.fixture()
        group = self.populated_group(fixture)
        fixture.fail_write = lambda path, value: path.name == "freezer.state" and value == "FROZEN"
        with self.assertRaises(PermissionError):
            group.kill()
        self.assertEqual(fixture.writes[-1], (group.freezer_path / "freezer.state", "THAWED"))

    def test_v1_memory_members_outside_frozen_generation_are_not_signalled(self):
        fixture = self.fixture()
        group = self.populated_group(fixture)
        (group.path / "cgroup.procs").write_text("101\n104")
        with mock.patch.object(resources.os, "kill") as kill, \
             self.assertRaisesRegex(ValueError, "脱离本代 freezer"):
            group.kill()
        kill.assert_not_called()
        self.assertEqual((group.freezer_path / "freezer.state").read_text(), "THAWED")

    def test_v1_disappeared_pid_does_not_prevent_other_cleanup_or_thaw(self):
        fixture = self.fixture()
        group = self.populated_group(fixture)
        (fixture.root / "proc/101/cgroup").unlink()
        with mock.patch.object(resources.os, "kill") as kill:
            group.kill()
        kill.assert_not_called()
        self.assertEqual((group.freezer_path / "freezer.state").read_text(), "THAWED")

    def test_v1_remove_requires_both_memory_and_freezer_leaves_to_be_empty(self):
        fixture = self.fixture()
        group = resources.ResourceController(fixture.delegated).create("drain", kLimits)
        (group.freezer_path / "cgroup.procs").write_text("101")
        self.assertTrue(group.populated())
        with self.assertRaisesRegex(ValueError, "仍有进程"):
            group.remove()
        self.assertTrue(group.path.exists())
        self.assertTrue(group.freezer_path.exists())
        (group.freezer_path / "cgroup.procs").write_text("")
        group.remove()
        self.assertFalse(group.path.exists())
        self.assertFalse(group.freezer_path.exists())

    def test_v1_bootstrap_rolls_back_partial_freezer_entry_and_only_new_observers(self):
        fixture = self.fixture()
        observer = fixture.delegated / "watchdog"
        observer.mkdir()
        fixture.fail_write = lambda path, value: path == observer / "cgroup.procs"
        with self.assertRaisesRegex((OSError, ValueError), "注入控制文件写入失败"):
            resources.prepare_watchdog_root({"service_manager": "manual", "cgroup_root": str(fixture.delegated)})
        self.assertTrue(observer.exists(), "失败不得删除原有空 observer")
        self.assertEqual((observer / "cgroup.procs").read_text(), "")
        self.assertEqual(fixture.detect().current, fixture.memory / "session")
        self.assertEqual(fixture.detect("freezer").current, fixture.freezer / "session")
        self.assertFalse(any(path.name.startswith("dcp-") for path in fixture.freezer.iterdir()))
        observer.rmdir()
        with self.assertRaisesRegex((OSError, ValueError), "注入控制文件写入失败"):
            resources.prepare_watchdog_root({"service_manager": "manual", "cgroup_root": str(fixture.delegated)})
        self.assertFalse(observer.exists(), "失败应删除本次新建且已空的 observer")

    def test_v1_bootstrap_rejects_an_existing_observer_owned_by_another_process(self):
        fixture = self.fixture()
        observer = fixture.delegated / "watchdog"
        observer.mkdir()
        (observer / "cgroup.procs").write_text("999")
        with self.assertRaisesRegex(ValueError, "进程|observer|监督"):
            resources.prepare_watchdog_root({"service_manager": "manual", "cgroup_root": str(fixture.delegated)})
        self.assertEqual((observer / "cgroup.procs").read_text(), "999")
        self.assertEqual(fixture.detect().current, fixture.memory / "session")

    def test_v1_close_watchdog_restores_both_memberships_and_reclaims_owned_observers(self):
        fixture = self.fixture()
        controller = resources.prepare_watchdog_root(
            {"service_manager": "manual", "cgroup_root": str(fixture.delegated)})
        observer = fixture.delegated / "watchdog"
        freezer_observer = controller.freezer_root / "watchdog"
        self.assertEqual(fixture.detect().current, observer)
        self.assertEqual(fixture.detect("freezer").current, freezer_observer)
        controller.close_watchdog()
        self.assertEqual(fixture.detect().current, fixture.memory / "session")
        self.assertEqual(fixture.detect("freezer").current, fixture.freezer / "session")
        self.assertFalse(observer.exists())
        self.assertFalse(controller.freezer_root.exists())
        self.assertTrue(fixture.delegated.exists())
        controller.close_watchdog()

    def test_v1_watchdog_reuses_offline_verification_root_and_reclaims_it_on_close(self):
        fixture = self.fixture()
        state = {"service_manager": "manual", "cgroup_root": str(fixture.delegated)}
        process = mock.Mock()
        process.wait.return_value = 0
        with mock.patch.object(resources.subprocess, "Popen", return_value=process) as spawn:
            resources.verify_process(["native"], kLimits, state, cwd=self.root)
        spawn.assert_called_once()
        roots = [path for path in fixture.freezer.iterdir() if path.is_dir() and path.name.startswith("dcp-")]
        self.assertEqual(len(roots), 1)
        paired_root = roots[0]
        self.assertFalse(any(path.is_dir() for path in paired_root.iterdir()))
        self.assertEqual(fixture.detect().current, fixture.memory / "session")
        self.assertEqual(fixture.detect("freezer").current, fixture.freezer / "session")
        controller = resources.prepare_watchdog_root(state)
        self.assertEqual(controller.freezer_root, paired_root)
        self.assertTrue((paired_root / "watchdog").is_dir())
        controller.close_watchdog()
        self.assertEqual(fixture.detect().current, fixture.memory / "session")
        self.assertEqual(fixture.detect("freezer").current, fixture.freezer / "session")
        self.assertFalse((fixture.delegated / "watchdog").exists())
        self.assertFalse(paired_root.exists())
        self.assertTrue(fixture.delegated.exists())

    def test_v1_inner_watchdog_preserves_outer_runner_observers_until_outer_root_cleanup(self):
        fixture = self.fixture()
        state = {"service_manager": "manual", "cgroup_root": str(fixture.delegated)}
        runner = resources.prepare_watchdog_root(state, observer_name="test-runner")
        memory_observer = fixture.delegated / "test-runner"
        freezer_observer = runner.freezer_root / "test-runner"
        # 额外 PID 表示仍在外层 observer 中运行的 runner 父进程。
        occupants = str(os.getpid()) + "\n101"
        for observer in (memory_observer, freezer_observer):
            (observer / "cgroup.procs").write_text(occupants)
        fixture.process(101, memory=memory_observer, freezer=freezer_observer)
        watchdog = resources.prepare_watchdog_root(state)
        self.assertEqual(watchdog.freezer_root, runner.freezer_root)
        with mock.patch.object(resources.os, "kill") as kill:
            watchdog.close_watchdog()
        kill.assert_not_called()
        self.assertEqual(fixture.detect().current, memory_observer)
        self.assertEqual(fixture.detect("freezer").current, freezer_observer)
        for observer in (memory_observer, freezer_observer):
            self.assertTrue(observer.is_dir())
            self.assertEqual(set((observer / "cgroup.procs").read_text().split()), {str(os.getpid()), "101"})
            self.assertNotIn(observer, fixture.removed)
        self.assertFalse((fixture.delegated / "watchdog").exists())
        self.assertFalse((runner.freezer_root / "watchdog").exists())
        self.assertTrue(runner.freezer_root.is_dir())
        self.assertEqual((freezer_observer / "freezer.state").read_text(), "THAWED")
        # 外层父进程完成后，按 runner 的正式顺序回迁并删除两套独占测试根。
        for observer in (memory_observer, freezer_observer):
            (observer / "cgroup.procs").write_text(str(os.getpid()))
        runner.restore_current_process()
        with mock.patch.object(resources.os, "kill") as kill:
            runner.remove_root()
        kill.assert_not_called()
        self.assertEqual(fixture.detect().current, fixture.memory / "session")
        self.assertEqual(fixture.detect("freezer").current, fixture.freezer / "session")
        self.assertFalse(fixture.delegated.exists())
        self.assertFalse(runner.freezer_root.exists())

    def test_v1_close_watchdog_rejects_live_business_leaves_without_migrating_or_killing(self):
        fixture = self.fixture()
        controller = resources.prepare_watchdog_root(
            {"service_manager": "manual", "cgroup_root": str(fixture.delegated)})
        group = controller.create("live", kLimits)
        (group.path / "cgroup.procs").write_text("101")
        (group.freezer_path / "cgroup.procs").write_text("101")
        with mock.patch.object(resources.os, "kill") as kill, \
             self.assertRaisesRegex(ValueError, "进程|资源|业务"):
            controller.close_watchdog()
        kill.assert_not_called()
        self.assertEqual(fixture.detect().current, fixture.delegated / "watchdog")
        self.assertEqual(fixture.detect("freezer").current, controller.freezer_root / "watchdog")
        (group.path / "cgroup.procs").write_text("")
        (group.freezer_path / "cgroup.procs").write_text("")
        group.remove()
        controller.close_watchdog()

    def test_v2_retains_limit_swap_oom_and_atomic_kill_controls(self):
        fixture = self.fixture(version=2)
        group = resources.ResourceController(fixture.delegated).create("v2", kLimits)
        self.assertEqual((group.path / "memory.max").read_text(), str(kLimit))
        self.assertEqual((group.path / "memory.swap.max").read_text(), "0")
        self.assertEqual((group.path / "memory.oom.group").read_text(), "1")
        self.assertIsNone(group.freezer_path)
        (group.path / "cgroup.events").write_text("populated 1\n")
        with mock.patch.object(resources.os, "kill") as kill:
            group.kill()
        kill.assert_not_called()
        self.assertEqual((group.path / "cgroup.kill").read_text(), "1")
        self.assertEqual(group.snapshot()["cgroup_version"], 2)

    def test_v2_hidden_ancestors_are_rejected_when_no_complete_mount_is_visible(self):
        fixture = self.fixture(version=2, mount_root="/hidden")
        with self.assertRaisesRegex(ValueError, "祖先.*不可见"):
            resources.ResourceController(fixture.delegated).create("hidden-v2", kLimits)


if __name__ == "__main__":
    unittest.main()
