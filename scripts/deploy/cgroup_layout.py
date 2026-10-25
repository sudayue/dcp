"""按进程成员信息和实际挂载定位 cgroup；控制文件能力由资源控制器核验。"""

from dataclasses import dataclass
from pathlib import Path
import re

kMembershipPath = Path("/proc/self/cgroup")
kMountinfoPath = Path("/proc/self/mountinfo")


def _absolute_path(value, description):
    path = Path(value)
    if not path.is_absolute() or ".." in path.parts or "\x00" in str(path):
        raise ValueError(description + "必须是绝对且不含 .. 的可见路径")
    return path


def _read_text(path, description):
    try:
        return path.read_text(encoding="utf-8")
    except (OSError, UnicodeError) as error:
        raise ValueError("无法读取" + description + "：" + str(path) + "：" + str(error)) from error


def _membership(text, controller):
    selected = None
    unified = None
    for line in text.splitlines():
        if not line:
            continue
        fields = line.split(":", 2)
        if len(fields) != 3 or not fields[0].isdigit():
            raise ValueError("cgroup 进程成员信息格式非法")
        hierarchy, controllers, member = fields
        if controller in controllers.split(","):
            if hierarchy == "0" or (selected is not None and selected != member):
                raise ValueError("cgroup v1 控制器成员信息冲突：" + controller)
            selected = member
        if hierarchy == "0" and not controllers:
            if unified is not None and unified != member:
                raise ValueError("cgroup v2 成员信息冲突")
            unified = member
    if selected is not None:
        return 1, _absolute_path(selected, "cgroup v1 成员路径")
    if controller != "freezer" and unified is not None:
        return 2, _absolute_path(unified, "cgroup v2 成员路径")
    raise ValueError("当前进程没有可定位的 cgroup 控制器层级：" + controller)


def _unescape(value):
    return re.sub(r"\\([0-7]{3})", lambda match: chr(int(match[1], 8)), value)


def _mounts(text, version, controller):
    for line in text.splitlines():
        if not line:
            continue
        fields = line.split()
        try:
            separator = fields.index("-")
        except ValueError as error:
            raise ValueError("cgroup 挂载信息格式非法") from error
        if separator < 6 or len(fields) < separator + 4:
            raise ValueError("cgroup 挂载信息格式非法")
        filesystem = fields[separator + 1]
        if version == 1:
            if filesystem != "cgroup" or controller not in fields[separator + 3].split(","):
                continue
        elif filesystem != "cgroup2":
            continue
        mount_root = _absolute_path(_unescape(fields[3]), "cgroup mount root")
        mount = _absolute_path(_unescape(fields[4]), "cgroup 挂载点")
        yield mount, mount_root


@dataclass(frozen=True)
class CgroupHierarchy:
    """同一控制器的可见挂载和当前进程位置；不代表已取得委派写权限。"""

    version: int
    mount: Path
    mount_root: Path
    current: Path

    def contains(self, path):
        """允许挂载根和待创建子路径；拒绝相对路径、.. 及符号链接逃逸。"""
        path = Path(path)
        if not path.is_absolute() or ".." in path.parts or "\x00" in str(path):
            return False
        try:
            path.relative_to(self.mount)
            path.resolve().relative_to(self.mount.resolve())
            return True
        except (ValueError, OSError, RuntimeError):
            return False


def detect_hierarchy(controller="memory", membership_path=None, mountinfo_path=None):
    """优先选择进程实际所属的 v1 控制器，否则选择 v2；freezer 仅接受 v1。

    通过 mount root 映射成员路径，优先选择可见的完整挂载，再选最具体的子树挂载。不猜测固定挂载目录，
    也不核验或回退控制文件能力；选定 v2 后缺少必要文件应由控制器明确拒绝启动。
    可传入独立的 proc 文本路径进行验证，默认读取当前进程的 proc 信息。
    """
    if not isinstance(controller, str) or not controller or any(
            value in controller for value in (":", ",", "/", " ", "\t", "\n", "\r", "\x00")):
        raise ValueError("cgroup 控制器名称非法")
    membership_path = Path(kMembershipPath if membership_path is None else membership_path)
    mountinfo_path = Path(kMountinfoPath if mountinfo_path is None else mountinfo_path)
    version, member = _membership(_read_text(membership_path, " cgroup 成员信息"), controller)
    candidates = []
    for mount, mount_root in _mounts(_read_text(mountinfo_path, " cgroup 挂载信息"), version, controller):
        try:
            relative = member.relative_to(mount_root)
        except ValueError:
            continue
        current = mount / relative
        hierarchy = CgroupHierarchy(version, mount, mount_root, current)
        if current.is_dir() and hierarchy.contains(current):
            candidates.append(hierarchy)
    if not candidates:
        raise ValueError("cgroup " + controller + " 成员路径没有匹配的可见挂载：" + str(member))
    return max(candidates, key=lambda value: (value.mount_root == Path("/"), len(value.mount_root.parts),
                                              len(value.mount.parts), str(value.mount)))
