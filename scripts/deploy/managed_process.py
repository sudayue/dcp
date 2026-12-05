#!/usr/bin/env python3
"""受管原生代次的启动资料、身份核验、本机控制及非子进程观察。"""

import asyncio
import errno
import hashlib
import json
import math
import os
from pathlib import Path
import signal
import socket
import stat
import struct
import subprocess
import tempfile
import time
import uuid

from deployment_state import ProcessRecord, instance_name, native_command, process_stat

RECORD_LIMIT = 64 * 1024


def boot_id():
    return Path('/proc/sys/kernel/random/boot_id').read_text().strip()


def atomic_record(path, value, *, limit=RECORD_LIMIT):
    """运行事实使用同步的原子发布，不跟随记录文件链接。"""
    path = Path(path)
    data = (json.dumps(value, ensure_ascii=False, allow_nan=False) + '\n').encode()
    if len(data) > limit:
        raise ValueError('记录超过容量：' + str(limit) + ' 字节')
    path.parent.mkdir(parents=True, exist_ok=True)
    if path.is_symlink() or (path.exists() and not path.is_file()):
        raise ValueError('运行记录必须为普通文件：' + str(path))
    temporary = None
    try:
        with tempfile.NamedTemporaryFile(dir=path.parent, delete=False) as stream:
            temporary = Path(stream.name)
            os.chmod(str(temporary), 0o600)
            stream.write(data)
            stream.flush()
            os.fsync(stream.fileno())
        temporary.replace(path)
        directory = os.open(str(path.parent), os.O_RDONLY | os.O_DIRECTORY)
        try:
            os.fsync(directory)
        finally:
            os.close(directory)
    finally:
        if temporary is not None and temporary.exists():
            temporary.unlink()


def read_record(path, *, limit=RECORD_LIMIT):
    path = Path(path)
    descriptor = os.open(str(path), os.O_RDONLY | os.O_NOFOLLOW | os.O_CLOEXEC)
    with os.fdopen(descriptor, 'rb') as stream:
        info = os.fstat(stream.fileno())
        if not stat.S_ISREG(info.st_mode) or info.st_size > limit:
            raise ValueError('运行记录不是有界普通文件')
        if (os.geteuid() != 0 and info.st_uid not in {0, os.geteuid()}) or info.st_mode & 0o022:
            raise PermissionError('运行记录归属或写权限不可信')
        data = stream.read(limit + 1)
        if len(data) > limit:
            raise ValueError('运行记录超过容量')
    def invalid_constant(value):
        raise ValueError('运行记录不允许非有限数：' + value)
    value = json.loads(data.decode('utf-8'), parse_constant=invalid_constant)
    if not isinstance(value, dict) or type(value.get('version')) is not int or value['version'] != 1:
        raise ValueError('运行记录版本不兼容')
    return value


def read_supervision(prefix):
    """校验监督记录整体不变量；损坏时保留原件，不能按缺省运行意图覆盖。"""
    value = read_record(prefix / 'run/supervision.json')
    if (not isinstance(value.get('boot_id'), str) or type(value.get('project_running')) is not bool
            or type(value.get('daemon_stopped')) is not bool or not isinstance(value.get('children'), dict)):
        raise ValueError('监督记录的运行意图非法')
    for key, child in value['children'].items():
        if not isinstance(child, dict) or child.get('kind') not in {'platform', 'plugin'}:
            raise ValueError('监督记录中的实例类型非法')
        instance_name(child.get('name'))
        expected = 'platform' if child['kind'] == 'platform' else 'plugin-' + child['name']
        if (key != expected or (child['kind'] == 'platform' and child['name'] != 'platform')
                or type(child.get('desired_running')) is not bool or type(child.get('budget_exhausted')) is not bool):
            raise ValueError('监督记录中的实例意图非法')
        starts = child.get('starts')
        retry = child.get('retry_at')
        if (not isinstance(starts, list) or len(starts) > 3
                or any(type(stamp) not in {float, int} or not math.isfinite(stamp) or stamp < 0 for stamp in starts)
                or starts != sorted(starts) or type(retry) not in {float, int}
                or not math.isfinite(retry) or retry < 0):
            raise ValueError('监督记录中的启动预算非法')
    operation = value.get('operation')
    if operation is not None:
        if (not isinstance(operation, dict) or not isinstance(operation.get('id'), str)
                or operation.get('operation') not in {'start', 'stop', 'restart', 'role_set', 'plugin_enable',
                                                    'plugin_disable', 'plugin_install', 'plugin_uninstall'}
                or not isinstance(operation.get('arguments'), dict)
                or operation.get('phase') not in {'preparing', 'stopping', 'starting', 'committed'}
                or not isinstance(operation.get('generations'), dict)):
            raise ValueError('监督记录中的未完成操作非法')
        for key, generation in operation['generations'].items():
            if key not in value['children'] or not _generation_valid(generation):
                raise ValueError('监督操作目标代次非法')
    return value


def _generation_valid(value):
    return isinstance(value, str) and len(value) == 32 and all(char in '0123456789abcdef' for char in value)


class ManagedRun:
    """一个不可变启动代次；运行事实仍由原生进程维护，文件存在不代表进程存活。"""

    def __init__(self, prefix, path):
        self.prefix = Path(prefix).resolve()
        self.path = Path(path)
        self.launch = read_record(self.path)
        if self.launch.get('prefix') != str(self.prefix):
            raise ValueError('启动记录不属于本安装根')
        generation = self.launch.get('generation_id')
        if not _generation_valid(generation):
            raise ValueError('启动代次非法')
        instance_name(self.launch.get('name'))
        kind = self.launch.get('kind')
        if kind not in {'platform', 'plugin'} or (kind == 'platform' and self.launch['name'] != 'platform'):
            raise ValueError('启动记录实例类型非法')
        key = 'platform' if kind == 'platform' else 'plugin-' + self.launch['name']
        expected = self.prefix / 'run/instances' / key / generation / 'launch.json'
        if self.path != expected:
            raise ValueError('启动记录位置与实例代次不一致')
        digest = self.launch.get('config_sha256')
        if (not isinstance(digest, str) or len(digest) != 64 or any(c not in '0123456789abcdef' for c in digest)
                or any(not isinstance(self.launch.get(field), str) or not Path(self.launch[field]).is_absolute()
                       for field in ('source_config', 'program')) or not isinstance(self.launch.get('boot_id'), str)):
            raise ValueError('启动记录的配置或程序身份非法')
        install_id = hashlib.sha256(str(self.prefix).encode()).hexdigest()[:16]
        if (self.launch.get('control') != '@dcp.' + str(self.path.stat().st_uid) + '.' + install_id + '.' + generation
                or self.launch.get('scope') not in {None, 'dcp-' + install_id + '-' + generation + '.scope'}):
            raise ValueError('启动记录中的本机控制端口或 scope 不属于本代')
        package = self.launch.get('plugin_package')
        if package is not None and (kind != 'plugin' or not isinstance(package, str) or
                                    not Path(package).is_absolute() or self.prefix not in Path(package).parents):
            raise ValueError('启动记录中的插件包目录非法')
        self.state = None
        self.scope = self.launch.get('scope')

    @classmethod
    def prepare(cls, prefix, target, kind, name):
        generation = uuid.uuid4().hex
        key = 'platform' if kind == 'platform' else 'plugin-' + name
        instance_name(key)
        directory = prefix / 'run/instances' / key / generation
        directory.mkdir(parents=True, mode=0o700)
        os.chmod(str(directory.parent), 0o700)
        content = target.config_path.read_bytes()
        if len(content) > RECORD_LIMIT:
            raise ValueError('实例配置超过 64 KiB')
        snapshot = directory / 'config.yaml'
        with snapshot.open('xb') as stream:
            os.chmod(str(snapshot), 0o400)
            stream.write(content)
            stream.flush()
            os.fsync(stream.fileno())
        install_id = hashlib.sha256(str(prefix).encode()).hexdigest()[:16]
        from deployment_state import load_state
        systemd = load_state(prefix)['service_manager'] == 'systemd'
        launch = {'version': 1, 'prefix': str(prefix), 'generation_id': generation,
                  'name': name or 'platform', 'kind': kind, 'boot_id': boot_id(),
                  'program': str(target.program.resolve()), 'source_config': str(target.config_path),
                  'config_sha256': hashlib.sha256(content).hexdigest(),
                  'control': '@dcp.' + str(os.geteuid()) + '.' + install_id + '.' + generation,
                  'console': str(prefix / 'logs/console' / (key + '.console.log')),
                  'scope': 'dcp-' + install_id + '-' + generation + '.scope' if systemd else None}
        if target.plugin_package is not None:
            launch['plugin_package'] = str(target.plugin_package.resolve())
        path = directory / 'launch.json'
        atomic_record(path, launch)
        atomic_record(directory.parent / 'current.json', {'version': 1, 'generation_id': generation})
        return cls(prefix, path)

    @property
    def command(self):
        return native_command(self.launch['program'], self.path.parent / 'config.yaml',
                              self.launch.get('plugin_package'))

    def request(self, operation='query', **fields):
        if self.launch['boot_id'] != boot_id():
            raise ValueError('启动记录属于另一次系统启动')
        with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as channel:
            channel.settimeout(1)
            channel.connect('\0' + self.launch['control'][1:])
            credentials = channel.getsockopt(socket.SOL_SOCKET, socket.SO_PEERCRED, struct.calcsize('3i'))
            peer_pid, peer_uid, _ = struct.unpack('3i', credentials)
            if os.geteuid() != 0 and peer_uid not in {0, os.geteuid()}:
                raise PermissionError('原生管理端口归属不可信')
            channel.sendall((json.dumps({'version': 1, 'generation_id': self.launch['generation_id'],
                                         'operation': operation, **fields}) + '\n').encode())
            with channel.makefile('rb') as stream:
                data = stream.readline(RECORD_LIMIT + 1)
            if len(data) > RECORD_LIMIT or not data.endswith(b'\n'):
                raise ValueError('原生管理回复超过容量或被截断')
            reply = json.loads(data.decode('utf-8'))
            if reply.get('ok') is not True:
                raise ValueError(reply.get('error', '原生管理请求失败'))
            state = reply['result']
            try:
                self.verify(state)
            except ValueError:
                if (operation != 'stop' or process_stat(peer_pid) is not None or self.state is None
                        or state.get('generation_id') != self.state.get('generation_id')
                        or state.get('pid') != self.state.get('pid')):
                    raise
            if state['pid'] != peer_pid or state['uid'] != peer_uid:
                raise ValueError('原生管理端口与运行记录进程不一致')
            self.state = state
            return state

    def verify(self, state):
        self.verify_record(state)
        pid = state['pid']
        if process_stat(pid) != state['start_ticks']:
            raise ValueError('受管进程 PID 或启动代次不匹配')
        proc = Path('/proc') / str(pid)
        executable = (proc / 'exe').stat()
        if (os.readlink(str(proc / 'ns/pid')) != state['pid_namespace']
                or executable.st_dev != state['executable_device']
                or executable.st_ino != state['executable_inode']
                or proc.stat().st_uid != state['uid']):
            raise ValueError('受管进程程序、用户或 PID 命名空间不匹配')

    def verify_record(self, state):
        """校验记录身份；主进程已退出时仍可据此确认原代次残留会话。"""
        if (state.get('version') != 1 or state.get('generation_id') != self.launch['generation_id']
                or state.get('prefix') != str(self.prefix) or state.get('name') != self.launch['name']
                or state.get('kind') != self.launch['kind'] or state.get('boot_id') != boot_id()
                or state.get('config_sha256') != self.launch['config_sha256']):
            raise ValueError('受管进程记录身份不匹配')
        executable_path = state.get('executable', '')
        if executable_path.endswith(' (deleted)'):
            executable_path = executable_path[:-10]
        if executable_path != self.launch['program']:
            raise ValueError('受管进程程序不是本次启动目标')
        pid = state.get('pid')
        if (type(pid) is not int or pid <= 1 or not isinstance(state.get('start_ticks'), str)
                or not state['start_ticks'].isdecimal() or int(state['start_ticks']) <= 0):
            raise ValueError('受管进程 PID 或启动代次不匹配')
        if (state.get('pid_namespace') != os.readlink('/proc/self/ns/pid')
                or state.get('uid') != self.path.stat().st_uid
                or any(type(state.get(field)) is not int or state[field] < 0
                       for field in ('uid', 'executable_device', 'executable_inode'))
                or state.get('phase') not in {'waiting', 'initializing', 'running', 'exited', 'failed'}
                or not isinstance(state.get('description', {}), dict)):
            raise ValueError('受管进程运行记录非法')

    def read_state(self):
        return read_record(self.path.parent / 'process.json')

    def configuration_state(self):
        try:
            with Path(self.launch['source_config']).open('rb') as stream:
                content = stream.read(RECORD_LIMIT + 1)
            return 'unchanged' if hashlib.sha256(content).hexdigest() == self.launch['config_sha256'] else 'modified'
        except FileNotFoundError:
            return 'missing'
        except OSError:
            return 'unreadable'

    def ensure_scope(self):
        if not self.scope:
            return
        state = self.state
        command = ['busctl', 'call', 'org.freedesktop.systemd1', '/org/freedesktop/systemd1',
                   'org.freedesktop.systemd1.Manager', 'StartTransientUnit', 'ssa(sv)a(sa(sv))',
                   self.scope, 'fail', '2', 'PIDs', 'au', '1', str(state['pid']),
                   'Description', 's', 'DCP ' + self.launch['name'], '0']
        existing = subprocess.run(['systemctl', 'show', self.scope, '--property=ControlGroup', '--value'],
                                  stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, timeout=5)
        group = existing.stdout.strip()
        if not group:
            subprocess.run(command, check=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=10)
            group = subprocess.check_output(['systemctl', 'show', self.scope, '--property=ControlGroup', '--value'],
                                             text=True, timeout=5).strip()
        deadline = time.monotonic() + 10
        while time.monotonic() < deadline:
            group = subprocess.check_output(['systemctl', 'show', self.scope, '--property=ControlGroup', '--value'],
                                             text=True, timeout=5).strip()
            memberships = Path('/proc', str(state['pid']), 'cgroup').read_text().splitlines()
            if group and any(line.split(':', 2)[-1] == group for line in memberships):
                return
            time.sleep(.02)
        raise ValueError('业务进程尚未进入本代独立 systemd scope')

    def kill_group(self, members):
        if self.scope:
            self.scope_members()
            subprocess.run(['systemctl', 'kill', '--kill-who=all', '--signal=KILL', self.scope],
                           check=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=5)
            return
        helper = self.prefix / 'tools/dcp_process_signal'
        if not helper.is_file():
            raise ValueError('缺少安全强制终止工具，保留未排空记录')
        packet = {'boot_id': self.launch['boot_id'], 'processes': members}
        result = subprocess.run([str(helper)], input=json.dumps(packet), text=True,
                                stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=5)
        if result.returncode:
            raise ValueError('安全强制终止失败，保留未排空记录：' + result.stderr.strip())

    def scope_members(self):
        """按核验后的 scope cgroup 观察全部成员，覆盖同代派生进程的独立进程组。"""
        group = subprocess.check_output(['systemctl', 'show', self.scope, '--property=ControlGroup', '--value'],
                                         text=True, timeout=5).strip()
        if not group:
            return None
        if not group.endswith('/' + self.scope) or '..' in group.split('/'):
            raise ValueError('systemd scope 资源路径不属于本代')
        root = Path('/sys/fs/cgroup' + group)
        members = set()
        for path in root.rglob('cgroup.procs'):
            try:
                members.update(int(pid) for pid in path.read_text().split())
            except FileNotFoundError:
                continue
        return members


def current_runs(prefix):
    result = []
    for pointer in sorted((prefix / 'run/instances').glob('*/current.json')):
        value = read_record(pointer)
        generation = value['generation_id']
        if not isinstance(generation, str) or len(generation) != 32 or any(c not in '0123456789abcdef' for c in generation):
            raise ValueError('当前运行代次指针非法')
        run = ManagedRun(prefix, pointer.parent / generation / 'launch.json')
        if run.launch['boot_id'] == boot_id():
            result.append(run)
    return result


class ObservedProcess:
    """对同一原生代次的观察；已接管进程的未知退出码不冒充成功。"""

    def __init__(self, run, owned=None):
        self.run = run
        self.owned = owned
        self.pid = run.state['pid']
        self.start_ticks = run.state['start_ticks']

    @property
    def returncode(self):
        if self.owned is not None:
            return self.owned.returncode
        if process_stat(self.pid) == self.start_ticks:
            return None
        # 只用于表示已经退出；对外的真实退出码由 wait() 返回，未知为 None。
        return -255

    async def wait(self):
        if self.owned is not None:
            return await self.owned.wait()
        while self.returncode is None:
            await asyncio.sleep(.1)
        try:
            state = self.run.read_state()
            self.run.verify_record(state)
            if (state.get('phase') == 'exited' and state.get('pid') == self.pid
                    and state.get('start_ticks') == self.start_ticks and type(state.get('exit_code')) is int):
                return state['exit_code']
        except (OSError, ValueError):
            pass
        return None

    def send_signal(self, signum):
        if signum != signal.SIGTERM:
            raise ValueError('原生进程停止须经过本代控制端口')
        self.run.request('stop')

    def kill(self):
        self.run.kill_group([{'pid': self.pid, 'start_ticks': self.start_ticks}])


def request_project_stop(prefix, kind='all', name=None):
    """外层服务停止先发布意图；只操作本安装根中可核验的受管代次。"""
    path = prefix / 'run/supervision.json'
    try:
        state = read_supervision(prefix)
    except FileNotFoundError:
        state = {'version': 1, 'boot_id': boot_id(), 'children': {}, 'project_running': True}
    if state['boot_id'] != boot_id():
        state['boot_id'] = boot_id()
        for child in state['children'].values():
            child['starts'] = []
            child['retry_at'] = 0
        # 单调时间不跨 boot；耗尽是持久事实，外层停止也不能解除。
    if kind not in {'all', 'platform', 'plugins', 'plugin'}:
        raise ValueError('服务目标非法')
    if kind == 'plugin':
        instance_name(name)
    runs = [run for run in current_runs(prefix) if kind in {'all', 'platform'} or
            (run.launch['kind'] == 'plugin' and (kind == 'plugins' or run.launch['name'] == name))]
    if kind in {'all', 'platform'}:
        state['project_running'] = False
    for run in runs:
        key = 'platform' if run.launch['kind'] == 'platform' else 'plugin-' + run.launch['name']
        state['children'].setdefault(key, {'kind': run.launch['kind'], 'name': run.launch['name'],
                                          'starts': [], 'budget_exhausted': False, 'retry_at': 0})
    for child in state['children'].values():
        if kind in {'all', 'platform'} or (child['kind'] == 'plugin' and (kind == 'plugins' or child['name'] == name)):
            child['desired_running'] = False
    state['daemon_stopped'] = False
    state['operation'] = {'id': uuid.uuid4().hex, 'operation': 'stop', 'arguments': {'kind': kind, 'name': name},
                          'phase': 'stopping',
                          'generations': {('platform' if run.launch['kind'] == 'platform' else
                                           'plugin-' + run.launch['name']): run.launch['generation_id'] for run in runs}}
    atomic_record(path, state)
    return runs


def stop_runs(prefix, timeout=60, publish=True, kind='all', name=None):
    from process_groups import ProcessGroup
    runs = request_project_stop(prefix, kind, name) if publish else current_runs(prefix)
    groups = []
    for run in sorted(runs, key=lambda value: value.launch['kind'] != 'platform'):
        try:
            state = run.request()
            run.request('stop')
        except (OSError, ValueError):
            try:
                state = run.read_state()
            except FileNotFoundError:
                key = 'platform' if run.launch['kind'] == 'platform' else 'plugin-' + run.launch['name']
                summary = ProcessRecord.read(prefix / 'run' / (key + '.pid'))
                marker = ('DCP_MANAGED_LAUNCH=' + str(run.path)).encode()
                pending = False
                for directory in Path('/proc').iterdir():
                    if directory.name.isdecimal():
                        try:
                            if marker in (directory / 'environ').read_bytes().split(b'\0'):
                                pending = True
                                break
                        except (OSError, ValueError):
                            continue
                if pending or (summary is not None and summary.is_same_process()):
                    raise ValueError('停止未完成，存活进程尚无可核验的原生运行身份')
                continue
            run.verify_record(state)
            if process_stat(state['pid']) is not None:
                try:
                    run.verify(state)
                except (OSError, ValueError):
                    # 核验 /proc/exe 期间主进程可能刚好退出；仍存活或 PID 已复用则保持拒绝。
                    if process_stat(state['pid']) is not None:
                        raise
        group = ProcessGroup(run.launch['name'])
        group.pid = state['pid']
        group._leader_start = int(state['start_ticks'])
        group._managed_run = run
        groups.append(group)
    deadline = time.monotonic() + timeout
    while any(group.populated() for group in groups) and time.monotonic() < deadline:
        time.sleep(.05)
    for group in groups:
        if group.populated():
            group.kill()
    deadline = time.monotonic() + 5
    while any(group.populated() for group in groups) and time.monotonic() < deadline:
        time.sleep(.05)
    if any(group.populated() for group in groups):
        raise ValueError('受管代次仍有进程，停止未完成')
    for pidfile in (prefix / 'run').glob('*.pid'):
        if pidfile.name != 'watchdog.pid':
            record = ProcessRecord.read(pidfile)
            if record is not None and not record.is_same_process():
                pidfile.unlink()
