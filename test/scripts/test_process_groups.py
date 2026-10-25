#!/usr/bin/env python3
"""无需 root 的真实 POSIX 进程组、RSS 观测与超时清理回归。"""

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

kRoot = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(kRoot / "scripts/deploy"))
sys.path.insert(0, str(kRoot / "test/support"))
import process_groups as resources
from process_group import ProcessBoundaries, run_bounded



class ProcessGroupTest(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory(prefix="dcp-process-group-")
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)
        self.boundaries = ProcessBoundaries()
        self.addCleanup(self.boundaries.close)

    def start(self, source):
        return self.boundaries.start([sys.executable, "-c", source],
                                     stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)

    def test_process_name_bytes_do_not_affect_group_identity_or_rss(self):
        fields = [b"0"] * 22
        fields[0], fields[2], fields[3], fields[19], fields[21] = b"S", b"123", b"123", b"987", b"4"
        raw = b"123 (foreign-\xff\nname) " + b" ".join(fields)
        with mock.patch.object(Path, "read_bytes", return_value=raw):
            self.assertEqual(resources._process(123), ("S", 123, 123, 987, 4))
    def test_group_is_a_new_session_and_rss_is_observational(self):
        process = self.start("import os,time;data=bytearray(4*1024*1024);"
                             "print(str(os.getpid())+':'+str(os.getsid(0)),flush=True);time.sleep(30)")
        pid, session = map(int, process.stdout.readline().split(":"))
        self.assertEqual(pid, process.pid)
        self.assertEqual(session, pid)
        self.assertNotEqual(os.getpgrp(), pid)
        group, _ = self.boundaries.groups[0]
        status = group.snapshot()
        self.assertGreater(status["memory_current_bytes"], 4 * 1024 * 1024)
        self.assertIsNone(process.poll())

    def test_kill_cleans_descendants_and_preserves_an_independent_sibling(self):
        family = self.start("import os,time;os.fork();print('ready',flush=True);time.sleep(30)")
        self.assertEqual(family.stdout.readline().strip(), "ready")
        sibling = self.start("import time;print('ready',flush=True);time.sleep(30)")
        self.assertEqual(sibling.stdout.readline().strip(), "ready")
        group, _ = self.boundaries.groups[0]
        self.assertGreaterEqual(len(group.snapshot()["processes"]), 2)
        group.kill()
        family.communicate(timeout=5)
        deadline = time.monotonic() + 2
        while group.populated() and time.monotonic() < deadline:
            time.sleep(.01)
        self.assertFalse(group.populated())
        self.assertIsNone(sibling.poll())

    def test_parent_exit_does_not_hide_a_still_running_descendant(self):
        process = self.start("import os,time;"
                             "pid=os.fork();"
                             "time.sleep(30) if pid==0 else None")
        process.wait(timeout=5)
        group, _ = self.boundaries.groups[0]
        self.assertTrue(group.populated())
        self.assertGreaterEqual(len(group.snapshot()["processes"]), 1)

    def test_reused_leader_pid_is_never_signalled_as_the_old_generation(self):
        group = resources.ProcessGroup("old")
        with mock.patch.object(resources, "_process", return_value=("S", 500000, 500000, 100, 1)):
            group.bind(500000)
        with mock.patch.object(resources, "_process", return_value=("S", 500000, 500000, 200, 1)), \
             mock.patch.object(os, "killpg") as kill:
            group.kill()
            self.assertFalse(group.populated())
        kill.assert_not_called()

    def test_group_binding_refuses_the_callers_group_and_duplicate_ownership(self):
        group = resources.ProcessGroup("invalid")
        with self.assertRaises(ValueError):
            group.bind(os.getpgrp())
        process = self.start("import time;print('ready',flush=True);time.sleep(30)")
        self.assertEqual(process.stdout.readline().strip(), "ready")
        owned, _ = self.boundaries.groups[0]
        with self.assertRaises(ValueError):
            owned.bind(process.pid)

    def test_timeout_closes_descendants_before_draining_their_inherited_output_pipes(self):
        before = time.monotonic()
        with self.assertRaises(subprocess.TimeoutExpired):
            run_bounded([sys.executable, "-c", "import os,time;os.fork();time.sleep(30)"],
                        capture_output=True, timeout=.1)
        self.assertLess(time.monotonic() - before, 3)

    def test_verify_cleans_descendants_after_success_and_timeout_without_install_state(self):
        for hang in (False, True):
            with self.subTest(hang=hang):
                child = self.root / ("child-" + str(hang))
                program = self.root / ("verify-" + str(hang) + ".py")
                program.write_text("import os,pathlib,time\n"
                                   "pid=os.fork()\n"
                                   "if pid == 0: time.sleep(30)\n"
                                   "else:\n"
                                   " pathlib.Path(" + repr(str(child)) + ").write_text(str(pid))\n"
                                   + (" time.sleep(30)\n" if hang else ""))
                if hang:
                    with self.assertRaises(subprocess.TimeoutExpired):
                        resources.verify_process([sys.executable, str(program)], cwd=self.root, timeout=.1)
                else:
                    resources.verify_process([sys.executable, str(program)], cwd=self.root)
                pid = int(child.read_text())
                status = resources._process(pid)
                self.assertTrue(status is None or status[0] == "Z")

    def test_foreground_launcher_preserves_arguments_and_needs_no_privileges(self):
        program = self.root / "native.py"
        program.write_text("import json,os,sys\n"
                           "assert '--describe_config' not in sys.argv\n"
                           "print(json.dumps({'pid':os.getpid(),'session':os.getsid(0),'arguments':sys.argv[1:]}))\n")
        result = subprocess.run([sys.executable, str(kRoot / "scripts/deploy/process_groups.py"),
                                 "--run-configured", "--", sys.executable, str(program), "argument with spaces"],
                                capture_output=True, text=True, timeout=5)
        self.assertEqual(result.returncode, 0, result.stderr)
        evidence = json.loads(result.stdout)
        self.assertEqual(evidence["pid"], evidence["session"])
        self.assertEqual(evidence["arguments"], ["argument with spaces"])


if __name__ == "__main__":
    unittest.main()