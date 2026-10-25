#!/usr/bin/env python3
"""使用真实目录和 proc 文本验证 v1/v2 定位；支持直接由 Python 3.7 运行。"""

from pathlib import Path
import sys
import tempfile
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts/deploy"))

import cgroup_layout


def escaped(value):
    return (str(value).replace("\\", "\\134").replace(" ", "\\040")
            .replace("\t", "\\011").replace("\n", "\\012"))


class CgroupLayoutTest(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory(prefix="dcp-cgroup-layout-")
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)
        self.membership = self.root / "membership"
        self.mountinfo = self.root / "mountinfo"

    def mount(self, name, *, version=1, root="/", controllers="memory"):
        mount = self.root / name
        mount.mkdir(parents=True)
        filesystem = "cgroup" if version == 1 else "cgroup2"
        options = "rw," + controllers if version == 1 else "rw"
        line = "31 20 0:27 {} {} rw,nosuid - {} cgroup {}\n".format(
            escaped(root), escaped(mount), filesystem, options)
        return mount, line

    def detect(self, membership, lines, controller="memory"):
        self.membership.write_text(membership)
        self.mountinfo.write_text("".join(lines))
        return cgroup_layout.detect_hierarchy(controller, self.membership, self.mountinfo)

    def test_v1_memory_uses_actual_nonstandard_joint_mount(self):
        mount, line = self.mount("unusual/joint", controllers="cpu,memory,cpuacct")
        current = mount / "system.slice/dcp-watchdog.service"
        current.mkdir(parents=True)
        hierarchy = self.detect("5:cpu,memory,cpuacct:/system.slice/dcp-watchdog.service\n", [line])
        self.assertEqual(hierarchy, cgroup_layout.CgroupHierarchy(1, mount, Path("/"), current))

    def test_v2_locates_membership_without_claiming_controller_capabilities(self):
        mount, line = self.mount("unified", version=2)
        current = mount / "system.slice/service"
        current.mkdir(parents=True)
        hierarchy = self.detect("0::/system.slice/service\n", [line])
        self.assertEqual(hierarchy.version, 2)
        self.assertEqual(hierarchy.current, current)
        self.assertFalse((current / "memory.max").exists())

    def test_hybrid_prefers_memory_v1_even_when_unified_member_is_invisible(self):
        memory, first = self.mount("memory")
        unified, second = self.mount("unified", version=2)
        (memory / "service").mkdir()
        hierarchy = self.detect("0::/../outside\n7:memory:/service\n", [second, first])
        self.assertEqual(hierarchy.version, 1)
        self.assertEqual(hierarchy.current, memory / "service")
        self.assertNotEqual(hierarchy.mount, unified)

    def test_exact_controller_tokens_do_not_match_similar_names(self):
        mount, first = self.mount("not-memory", controllers="memory_extra")
        unified, second = self.mount("unified", version=2)
        (mount / "wrong").mkdir()
        (unified / "right").mkdir()
        hierarchy = self.detect("7:memory_extra:/wrong\n0::/right\n", [first, second])
        self.assertEqual(hierarchy.current, unified / "right")

    def test_mount_root_maps_subtree_and_decodes_escaped_mountpoint(self):
        mount, line = self.mount("directory with space\tand\\slash", root="/team space")
        (mount / "service").mkdir()
        hierarchy = self.detect("2:memory:/team space/service\n", [line])
        self.assertEqual(hierarchy.mount, mount)
        self.assertEqual(hierarchy.mount_root, Path("/team space"))
        self.assertEqual(hierarchy.current, mount / "service")

    def test_complete_visible_mount_preserves_ancestor_visibility_over_bind(self):
        broad, first = self.mount("broad")
        visible, second = self.mount("visible", root="/team")
        (broad / "team/service").mkdir(parents=True)
        (visible / "service").mkdir()
        hierarchy = self.detect("2:memory:/team/service\n", [second, first])
        self.assertEqual(hierarchy.mount, broad)

    def test_most_specific_visible_subtree_wins_and_invisible_bind_is_ignored(self):
        broad, first = self.mount("broad", root="/team")
        visible, second = self.mount("visible", root="/team/service")
        invisible, third = self.mount("invisible", root="/team/service/worker")
        (broad / "service/worker/child").mkdir(parents=True)
        (visible / "worker/child").mkdir(parents=True)
        hierarchy = self.detect("2:memory:/team/service/worker/child\n", [first, third, second])
        self.assertEqual(hierarchy.mount, visible)
        self.assertNotEqual(hierarchy.mount, invisible)

    def test_member_at_mount_root_is_valid_and_contains_new_child_paths(self):
        mount, line = self.mount("bound", root="/team/service")
        hierarchy = self.detect("2:memory:/team/service\n", [line])
        self.assertEqual(hierarchy.current, mount)
        self.assertTrue(hierarchy.contains(mount))
        self.assertTrue(hierarchy.contains(mount / "not-created-yet"))

    def test_missing_visible_v1_memory_never_falls_back_to_unified(self):
        _, first = self.mount("memory")
        unified, second = self.mount("unified", version=2)
        (unified / "service").mkdir()
        with self.assertRaisesRegex(ValueError, "没有匹配的可见挂载"):
            self.detect("2:memory:/service\n0::/service\n", [first, second])

    def test_unmatched_root_or_invisible_current_is_rejected(self):
        _, line = self.mount("memory", root="/different")
        with self.assertRaisesRegex(ValueError, "没有匹配的可见挂载"):
            self.detect("2:memory:/service\n", [line])
        _, other = self.mount("unified", version=2)
        with self.assertRaisesRegex(ValueError, "没有匹配的可见挂载"):
            self.detect("0::/missing\n", [other])

    def test_relative_and_parent_paths_are_rejected(self):
        mount, line = self.mount("memory")
        for member in ("relative/service", "/team/../service"):
            with self.subTest(member=member), self.assertRaisesRegex(ValueError, "绝对且不含"):
                self.detect("2:memory:" + member + "\n", [line])
        hierarchy = cgroup_layout.CgroupHierarchy(1, mount, Path("/"), mount)
        self.assertFalse(hierarchy.contains("relative/path"))
        self.assertFalse(hierarchy.contains(mount / ".." / mount.name))
        self.assertFalse(hierarchy.contains(Path(str(mount) + "-sibling")))

    def test_symlink_escape_does_not_count_as_a_visible_mount_member(self):
        mount, line = self.mount("memory")
        outside = self.root / "outside"
        outside.mkdir()
        (mount / "service").symlink_to(outside, target_is_directory=True)
        with self.assertRaisesRegex(ValueError, "没有匹配的可见挂载"):
            self.detect("2:memory:/service\n", [line])

    def test_freezer_requires_its_own_v1_controller(self):
        memory, first = self.mount("memory")
        freezer, second = self.mount("freezer", controllers="freezer")
        unified, third = self.mount("unified", version=2)
        (memory / "service").mkdir()
        (freezer / "jobs").mkdir()
        (unified / "service").mkdir()
        hierarchy = self.detect("2:memory:/service\n3:freezer:/jobs\n0::/service\n",
                                [first, second, third], "freezer")
        self.assertEqual(hierarchy.current, freezer / "jobs")
        with self.assertRaisesRegex(ValueError, "没有可定位"):
            self.detect("2:memory:/service\n0::/service\n", [first, third], "freezer")

    def test_read_errors_malformed_proc_and_missing_controller_are_clear(self):
        with self.assertRaisesRegex(ValueError, "无法读取.*成员信息"):
            cgroup_layout.detect_hierarchy(membership_path=self.membership, mountinfo_path=self.mountinfo)
        for membership in ("bad-record\n", "1:cpu:/service\n"):
            with self.subTest(membership=membership), self.assertRaises(ValueError):
                self.detect(membership, [])
        with self.assertRaisesRegex(ValueError, "挂载信息格式非法"):
            self.detect("0::/\n", ["invalid mountinfo\n"])

    def test_matching_controller_is_required_in_the_mount_options(self):
        mount, line = self.mount("similar-name", controllers="memory_extra")
        (mount / "service").mkdir()
        with self.assertRaisesRegex(ValueError, "没有匹配的可见挂载"):
            self.detect("2:memory:/service\n", [line])

    def test_invalid_mount_roots_and_conflicting_memberships_are_rejected(self):
        mount, line = self.mount("memory")
        (mount / "service").mkdir()
        for root in ("relative", "/team/../service"):
            invalid = line.replace("0:27 / ", "0:27 " + root + " ", 1)
            with self.subTest(root=root), self.assertRaisesRegex(ValueError, "绝对且不含"):
                self.detect("2:memory:/service\n", [invalid])
        with self.assertRaisesRegex(ValueError, "成员信息冲突"):
            self.detect("2:memory:/service\n3:memory:/another\n", [line])
        self.membership.write_text("2:memory:/service\n")
        self.mountinfo.unlink()
        with self.assertRaisesRegex(ValueError, "无法读取.*挂载信息"):
            cgroup_layout.detect_hierarchy(membership_path=self.membership, mountinfo_path=self.mountinfo)

    def test_default_proc_paths_can_be_patched_without_changing_standard_library(self):
        mount, line = self.mount("memory")
        self.membership.write_text("2:memory:/\n")
        self.mountinfo.write_text(line)
        with mock.patch.object(cgroup_layout, "kMembershipPath", self.membership), \
             mock.patch.object(cgroup_layout, "kMountinfoPath", self.mountinfo):
            self.assertEqual(cgroup_layout.detect_hierarchy().current, mount)


if __name__ == "__main__":
    unittest.main()
