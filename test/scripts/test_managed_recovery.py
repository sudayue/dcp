#!/usr/bin/env python3
"""真实原生进程的冻结配置、看门狗崩溃接管、日志与在途调用回归。"""

import argparse
from concurrent.futures import ThreadPoolExecutor
import ctypes
import errno
import json
import os
from pathlib import Path
import shutil
import signal
import socket
import sqlite3
import statistics
import subprocess
import sys
import tempfile
import time
import unittest
from unittest import mock
import uuid
import urllib.request
import urllib.error

sys.dont_write_bytecode = True
ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / 'scripts/deploy'))
from deployment_state import ProcessRecord, process_stat, save_state, alive_record
from managed_process import ManagedRun, atomic_record, boot_id, current_runs, stop_runs
from maintenance import FileJournal, recover_files
import process_control as control
from watchdog import request

PARSER = argparse.ArgumentParser(add_help=False)
PARSER.add_argument('--build-dir', type=Path, required=True)
PARSER.add_argument('--benchmark', action='store_true')
ARGS, REMAINING = PARSER.parse_known_args()


def free_ports(count, excluded=()):
    sockets = []
    ports = []
    try:
        while len(ports) < count:
            channel = socket.socket()
            channel.bind(('127.0.0.1', 0))
            sockets.append(channel)
            port = channel.getsockname()[1]
            if port not in excluded:
                ports.append(port)
        return ports
    finally:
        for channel in sockets:
            channel.close()


def deny_pidfd():
    """仅在测试子进程安装 seccomp，使真实原生工具的 pidfd_open 返回 ENOSYS。"""
    class Filter(ctypes.Structure):
        _fields_ = [('code', ctypes.c_ushort), ('jt', ctypes.c_ubyte), ('jf', ctypes.c_ubyte), ('k', ctypes.c_uint)]
    class Program(ctypes.Structure):
        _fields_ = [('length', ctypes.c_ushort), ('filter', ctypes.POINTER(Filter))]
    # Linux x86_64/aarch64 的 pidfd_open 号均为 434；其他系统不在本验收范围。
    filters = (Filter * 4)(Filter(0x20, 0, 0, 0), Filter(0x15, 0, 1, 434),
                           Filter(0x06, 0, 0, 0x00050000 | errno.ENOSYS), Filter(0x06, 0, 0, 0x7fff0000))
    program = Program(4, filters)
    libc = ctypes.CDLL(None, use_errno=True)
    if libc.prctl(38, 1, 0, 0, 0) or libc.prctl(22, 2, ctypes.byref(program), 0, 0):
        raise OSError(ctypes.get_errno(), '测试 seccomp 安装失败')


class ManagedRecoveryTest(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory(prefix='dcp-managed-')
        self.prefix = Path(self.temporary.name)
        self.daemons = []
        self.children = []
        self.addCleanup(self.cleanup)
        for directory in ('bin', 'tools', 'conf', 'manifests', 'data/db', 'plugins/model/conf', 'plugins/model/lib'):
            (self.prefix / directory).mkdir(parents=True)
        programs = {'bin/dcp_platform': 'dcp_platform', 'tools/dcp_process_signal': 'dcp_process_signal',
                    'bin/dcp_plugin_host': 'dcp_plugin_host'}
        for target, name in programs.items():
            (self.prefix / target).symlink_to(ARGS.build_dir / 'bin' / name)
        shutil.copytree(ARGS.build_dir / 'abi-packages/model', self.prefix / 'plugins/model', dirs_exist_ok=True)
        self.rpc, self.http = free_ports(2)
        self.config = self.prefix / 'conf/platform.yaml'
        self.original_config = json.dumps({'platform': {'role': 'combined',
                                                       'rpc_endpoint': '127.0.0.1:' + str(self.rpc),
                                                       'http_port': self.http}})
        self.config.write_text(self.original_config)

    def cleanup(self):
        try:
            for run in current_runs(self.prefix):
                try:
                    run.request('stop')
                except (OSError, ValueError):
                    pass
            for daemon in self.daemons:
                if daemon.poll() is None:
                    try:
                        request(self.prefix, 'shutdown', timeout=2)
                    except (OSError, ValueError):
                        daemon.terminate()
            for daemon in self.daemons:
                try:
                    daemon.wait(timeout=10)
                except subprocess.TimeoutExpired:
                    daemon.kill()
                    daemon.wait()
            for child in self.children:
                if child.poll() is None:
                    child.terminate()
                child.wait(timeout=10)
            stop_runs(self.prefix, timeout=2)
        finally:
            self.temporary.cleanup()

    def wait(self, predicate, seconds=15):
        deadline = time.monotonic() + seconds
        while time.monotonic() < deadline:
            try:
                result = predicate()
                if result:
                    return result
            except (OSError, ValueError):
                pass
            time.sleep(.02)
        log = self.prefix / 'logs/console/watchdog.console.log'
        diagnostics = [log.read_text()[-6000:] if log.exists() else str(self.prefix)]
        for path in (self.prefix / 'logs/console').glob('plugin-*.log'):
            diagnostics.append(path.name + ':' + path.read_text(errors='replace')[-3000:])
        self.fail('等待真实受管状态超时：' + '\n'.join(diagnostics))

    def start(self, phase='running', describe_calls=None, seconds=15):
        command = [sys.executable, '-B', str(ROOT / 'scripts/deploy/process_control.py'), '--prefix', str(self.prefix),
                   'watchdog', 'run']
        if describe_calls is not None:
            # 在真实 daemon 进程记录实际描述调用，计时仍经过完整 CLI/IPC/投影路径。
            launcher = '\n'.join([
                'import sys, json', 'from pathlib import Path',
                'sys.path.insert(0, ' + repr(str(ROOT / 'scripts/deploy')) + ')',
                'import process_control as control',
                'trace = Path(' + repr(str(describe_calls)) + ')', "trace.write_text('ready\\n')",
                'original = control.subprocess.check_output',
                'def observed(command, *args, **kwargs):',
                "    if '--describe_config' in command:",
                "        with trace.open('a') as output: output.write(json.dumps(command) + '\\n')",
                '    return original(command, *args, **kwargs)',
                'control.subprocess.check_output = observed', 'raise SystemExit(control.main())'])
            command = [sys.executable, '-B', '-c', launcher, *command[3:]]
        daemon = subprocess.Popen(command, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        self.daemons.append(daemon)
        def ready():
            value = request(self.prefix, 'status', timeout=1)
            return value if value['phase'] == phase else None
        return daemon, self.wait(ready, seconds)

    def model(self, function='SolveGatedStringRef', instances=1):
        package = self.prefix / 'external-model'
        (package / 'lib').mkdir(parents=True)
        shutil.copy2(ARGS.build_dir / 'test/plugins/model/libtest_algo.so', package / 'lib/libtest_algo.so')
        (package / 'model_info.json').write_text(json.dumps({
            'name': 'managed_test', 'model_version': 'V1.5', 'version': 'V1.1', 'function_type': 'TEST',
            'dynamic_link_lib_name': 'libtest_algo.so', 'calc_function_name': function,
            'calc_func_signature': 'string_ref'}))
        with sqlite3.connect(self.prefix / 'data/db/plugin.db') as connection:
            connection.executescript((ROOT / 'resources/db/plugin_schema.sql').read_text())
            connection.execute("INSERT INTO plugin VALUES('model.test.1','测试','model','test','1','managed_test')")
        manifest = {'plugin_executable': 'bin/dcp_plugin_host', 'plugin_package': 'plugins/model',
                    'config_root': 'plugins/model/conf'}
        (self.prefix / 'manifests/model.json').write_text(json.dumps(manifest))
        names = []
        ports = free_ports(instances, (self.rpc, self.http))
        for index in range(instances):
            name = 'model_%02d' % index
            names.append(name)
            (self.prefix / 'plugins/model/conf' / (name + '.yaml')).write_text(json.dumps({
                'instance_name': name, 'plugin_config': {'model_dir': str(package)},
                'endpoint': '127.0.0.1:' + str(ports[index]), 'platform_endpoint': '127.0.0.1:' + str(self.rpc)}))
        save_state(self.prefix, {'bundle_installed': True, 'service_manager': 'manual', 'enabled_instances': names,
                                'removed_components': []})

    def test_adopts_original_process_and_frozen_configuration_without_describe(self):
        first, original = self.start()
        identity = original['children'][0]['pid'], original['children'][0]['start_ticks']
        self.config.write_text('platform: {role: control, invocation_timeout: 3600}')
        first.kill()
        first.wait()
        second, recovered = self.start()
        self.assertEqual((recovered['children'][0]['pid'], recovered['children'][0]['start_ticks']), identity)
        self.assertEqual(recovered['children'][0]['supervision'], 'adopted')
        self.assertEqual(recovered['role'], 'combined')
        self.assertEqual(recovered['children'][0]['configuration_state'], 'modified')
        self.assertEqual(recovered['children'][0]['description']['invocation_timeout'], 1800)
        with mock.patch.object(control.subprocess, 'check_output', side_effect=AssertionError('禁止启动描述进程')):
            result = control.read_status_query(self.prefix, {'include_display': True}, recovered)
        self.assertEqual(result['result']['processes'][0]['description_source'], 'running')
        self.config.write_text(self.original_config)
        self.assertEqual(request(self.prefix, 'status')['children'][0]['configuration_state'], 'unchanged')
        self.config.unlink()
        self.assertEqual(request(self.prefix, 'status')['children'][0]['configuration_state'], 'missing')
        request(self.prefix, 'shutdown')
        self.assertEqual(second.wait(timeout=15), 0)
        self.wait(lambda: process_stat(identity[0]) is None)

    def test_inflight_model_and_console_continue_across_watchdog_crash(self):
        self.model()
        first, before = self.start()
        identities = {row['instance_name']: (row['pid'], row['start_ticks'], row['description']['instance_id'])
                      for row in before['children']}
        gate = self.prefix / 'gate'
        def calculate():
            opener = urllib.request.build_opener(urllib.request.ProxyHandler({}))
            message = urllib.request.Request('http://127.0.0.1:' + str(self.http) +
                                             '/api/dcp/v4/plugins/model.test.1/calculate',
                                             data=json.dumps(str(gate)).encode(),
                                             headers={'Content-Type': 'application/json'})
            with opener.open(message, timeout=12) as response:
                return response.status, json.loads(response.read())
        with ThreadPoolExecutor(max_workers=1) as executor:
            result = executor.submit(calculate)
            self.wait(lambda: Path(str(gate) + '.started').is_file())
            first.kill()
            first.wait()
            second, after = self.start()
            self.assertEqual({row['instance_name']: (row['pid'], row['start_ticks'], row['description']['instance_id'])
                              for row in after['children']}, identities)
            Path(str(gate) + '.release').write_text('完成')
            self.assertEqual(result.result(timeout=10), (200, {'echo': str(gate)}))
        console = self.prefix / 'logs/console/plugin-model_00.console.log'
        self.wait(lambda: console.is_file() and '受管计算完成' in console.read_text())
        self.assertIn('受管计算进入', console.read_text())
        request(self.prefix, 'shutdown')
        self.assertEqual(second.wait(timeout=15), 0)

    def test_plugin_crash_releases_inflight_task_without_restarting_platform(self):
        self.check_inflight_plugin_exit(restart_watchdog=False)

    def test_watchdog_recovery_releases_inflight_task_of_dead_plugin(self):
        self.check_inflight_plugin_exit(restart_watchdog=True)

    def check_inflight_plugin_exit(self, *, restart_watchdog):
        self.model()
        daemon, before = self.start()
        plugin = next(row for row in before['children'] if row['kind'] == 'plugin')
        platform = next(row for row in before['children'] if row['kind'] == 'platform')
        base_url = 'http://127.0.0.1:' + str(self.http) + '/api/dcp/v4/'
        opener = urllib.request.build_opener(urllib.request.ProxyHandler({}))

        def calculate(gate):
            invocation = urllib.request.Request(base_url + 'plugins/model.test.1/calculate',
                                                data=json.dumps(str(gate)).encode(),
                                                headers={'Content-Type': 'application/json'})
            with opener.open(invocation, timeout=10) as response:
                return json.loads(response.read())

        gate = self.prefix / 'crashed'
        with ThreadPoolExecutor(max_workers=1) as executor:
            result = executor.submit(calculate, gate)
            self.wait(lambda: Path(str(gate) + '.started').is_file())
            if restart_watchdog:
                daemon.kill()
                daemon.wait()
            os.kill(plugin['pid'], signal.SIGKILL)
            with self.assertRaises(urllib.error.HTTPError) as failure:
                result.result(timeout=10)
            failure.exception.close()
        if restart_watchdog:
            self.wait(lambda: process_stat(plugin['pid']) is None)
            daemon, _ = self.start(seconds=30)

        def reclaimed():
            with opener.open(base_url + 'metrics', timeout=1) as response:
                return json.load(response)['tasks']['records'] == 0

        def replacement():
            state = request(self.prefix, 'status', timeout=1)
            return state if state['phase'] == 'running' and any(
                row['kind'] == 'plugin' and row['pid'] != plugin['pid'] for row in state['children']) else None

        self.wait(reclaimed)
        after = self.wait(replacement, seconds=30)
        self.assertEqual(next(row['pid'] for row in after['children'] if row['kind'] == 'platform'), platform['pid'])
        gate = self.prefix / 'replacement'
        Path(str(gate) + '.release').write_text('继续')
        self.assertEqual(calculate(gate), {'echo': str(gate)})
        request(self.prefix, 'shutdown')
        self.assertEqual(daemon.wait(timeout=15), 0)

    def test_recovers_only_the_missing_plugin(self):
        self.model(instances=2)
        first, before = self.start()
        selected = next(row for row in before['children'] if row['instance_name'] == 'model_00')
        first.kill()
        first.wait()
        os.kill(selected['pid'], signal.SIGKILL)
        self.wait(lambda: process_stat(selected['pid']) is None)
        _, after = self.start(seconds=40)
        recovered = {row['instance_name']: row for row in after['children']}
        for previous in before['children']:
            current = recovered[previous['instance_name']]
            if previous['instance_name'] == 'model_00':
                self.assertNotEqual(previous['generation_id'], current['generation_id'])
                self.assertNotEqual(previous['description']['instance_id'], current['description']['instance_id'])
            else:
                self.assertEqual(previous['pid'], current['pid'], json.dumps({'before': before, 'after': after}))

    def test_missing_platform_converges_old_plugins_before_rebuilding(self):
        self.model()
        first, before = self.start()
        first.kill()
        first.wait()
        os.kill(before['children'][0]['pid'], signal.SIGKILL)
        self.wait(lambda: process_stat(before['children'][0]['pid']) is None)
        _, after = self.start(seconds=40)
        for previous, current in zip(before['children'], after['children']):
            self.assertNotEqual(previous['generation_id'], current['generation_id'])
            self.assertIsNone(process_stat(previous['pid']))

    def test_projection_unavailable_does_not_end_adopted_business(self):
        self.model()
        first, before = self.start()
        first.kill()
        first.wait()
        path = self.prefix / 'data/platform_runtime_v15.db'
        backup = path.with_suffix('.unavailable')
        path.rename(backup)
        try:
            _, after = self.start()
            self.assertEqual([row['pid'] for row in before['children']], [row['pid'] for row in after['children']])
            result = control.read_status_query(self.prefix, {}, after)
            self.assertEqual(result['result']['runtime']['state'], 'missing')
        finally:
            backup.rename(path)

    def test_recovers_native_waiting_for_authorization_without_pid_summary(self):
        target = control.managed_target(self.prefix, 'platform')
        run = ManagedRun.prepare(self.prefix, target, 'platform', 'platform')
        child = subprocess.Popen(run.command, cwd=self.prefix,
                                 env={**os.environ, 'DCP_MANAGED_LAUNCH': str(run.path)}, start_new_session=True,
                                 stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        self.children.append(child)
        self.wait(lambda: run.request()['phase'] == 'waiting')
        self.assertFalse((self.prefix / 'run/platform.pid').exists())
        self.assertIsNotNone(alive_record(self.prefix))
        _, status = self.start()
        self.assertEqual(status['children'][0]['pid'], child.pid)

    def test_recovers_authorized_native_before_supervisor_records_it(self):
        target = control.managed_target(self.prefix, 'platform')
        run = ManagedRun.prepare(self.prefix, target, 'platform', 'platform')
        child = subprocess.Popen(run.command, cwd=self.prefix,
                                 env={**os.environ, 'DCP_MANAGED_LAUNCH': str(run.path)}, start_new_session=True,
                                 stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        self.children.append(child)
        self.wait(lambda: run.request()['phase'] == 'waiting')
        run.request('activate')
        self.wait(lambda: run.request()['phase'] == 'running')
        self.assertFalse((self.prefix / 'run/platform.pid').exists())
        _, status = self.start()
        self.assertEqual(status['children'][0]['pid'], child.pid)

    def test_duplicate_native_cannot_initialize_with_another_configuration(self):
        target = control.managed_target(self.prefix, 'platform')
        run = ManagedRun.prepare(self.prefix, target, 'platform', 'platform')
        attempt = subprocess.run([run.launch['program'], '--config=' + str(self.config)], cwd=self.prefix,
                                 env={**os.environ, 'DCP_MANAGED_LAUNCH': str(run.path)},
                                 stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, timeout=5)
        self.assertNotEqual(attempt.returncode, 0)
        self.assertIn('不可变配置快照', attempt.stderr)

    def test_prepared_launch_without_a_process_can_be_replaced(self):
        target = control.managed_target(self.prefix, 'platform')
        pending = ManagedRun.prepare(self.prefix, target, 'platform', 'platform')
        _, status = self.start()
        self.assertNotEqual(status['children'][0]['generation_id'], pending.launch['generation_id'])

    def test_stale_managed_pointer_cannot_hide_an_unconfirmed_living_process(self):
        target = control.managed_target(self.prefix, 'platform')
        ManagedRun.prepare(self.prefix, target, 'platform', 'platform')
        unrelated = subprocess.Popen(['/bin/sleep', '60'])
        self.children.append(unrelated)
        atomic_record(self.prefix / 'run/platform.pid', {'version': 1, 'pid': unrelated.pid,
                      'start_ticks': process_stat(unrelated.pid), 'executable': '/bin/sleep', 'name': 'platform'})
        _, after = self.start('degraded')
        self.assertEqual(after['children'][0]['phase'], 'blocked')
        self.assertIsNone(after['children'][0]['pid'])
        self.assertIsNone(unrelated.poll())
        self.assertEqual(len(current_runs(self.prefix)), 1)
        self.assertIsNotNone(alive_record(self.prefix, assets={target.program.resolve()}))
        with self.assertRaisesRegex(ValueError, '停止未完成'):
            request(self.prefix, 'stop', kind='all')
        self.assertEqual(request(self.prefix, 'status')['phase'], 'degraded')
        self.assertIsNone(unrelated.poll())

    def interrupt_model_operation(self, action):
        self.model()
        first, before = self.start()
        previous = next(row for row in before['children'] if row['kind'] == 'plugin')
        gate = self.prefix / 'interrupted'
        def calculate():
            opener = urllib.request.build_opener(urllib.request.ProxyHandler({}))
            message = urllib.request.Request('http://127.0.0.1:' + str(self.http) +
                                             '/api/dcp/v4/plugins/model.test.1/calculate',
                                             data=json.dumps(str(gate)).encode(),
                                             headers={'Content-Type': 'application/json'})
            try:
                with opener.open(message, timeout=12) as response:
                    return response.status
            except urllib.error.HTTPError as error:
                code = error.code
                error.close()
                return code
        with ThreadPoolExecutor(max_workers=2) as executor:
            calculation = executor.submit(calculate)
            self.wait(lambda: Path(str(gate) + '.started').is_file())
            operation = executor.submit(request, self.prefix, action, kind='plugin', name='model_00', timeout=15)
            self.wait(lambda: next(row for row in request(self.prefix, 'status')['children']
                                   if row['kind'] == 'plugin')['phase'] == 'stopping')
            first.kill()
            first.wait()
            Path(str(gate) + '.release').write_text('真实退出')
            _, after = self.start()
            with self.assertRaises((OSError, ValueError)):
                operation.result(timeout=15)
            self.assertIsInstance(calculation.result(timeout=12), int)
        current = next(row for row in after['children'] if row['kind'] == 'plugin')
        root_before = next(row for row in before['children'] if row['kind'] == 'platform')
        root_after = next(row for row in after['children'] if row['kind'] == 'platform')
        self.assertEqual((root_after['pid'], root_after['start_ticks']),
                         (root_before['pid'], root_before['start_ticks']))
        if action == 'stop':
            self.assertFalse(current['desired_running'])
            self.assertIsNone(current['pid'])
        else:
            self.assertTrue(current['desired_running'])
            self.assertNotEqual((current['pid'], current['start_ticks']), (previous['pid'], previous['start_ticks']))
            self.assertNotEqual(current['generation_id'], previous['generation_id'])
        self.assertIsNone(process_stat(previous['pid']))

    def test_resumes_stop_interrupted_by_supervisor_crash(self):
        self.interrupt_model_operation('stop')

    def test_resumes_restart_without_stopping_the_new_generation_twice(self):
        self.interrupt_model_operation('restart')

    def test_stable_signal_rejects_wrong_identity_and_unavailable_kernel(self):
        self.start()
        run = current_runs(self.prefix)[0]
        state = run.request()
        wrong = [{'pid': state['pid'], 'start_ticks': str(int(state['start_ticks']) + 1)}]
        with self.assertRaisesRegex(ValueError, '代次不匹配'):
            run.kill_group(wrong)
        self.assertEqual(run.request()['pid'], state['pid'])
        result = subprocess.run([str(self.prefix / 'tools/dcp_process_signal')],
                                input=json.dumps({'boot_id': boot_id(), 'processes': [
                                    {'pid': state['pid'], 'start_ticks': state['start_ticks']}]}),
                                stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, preexec_fn=deny_pidfd)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn('拒绝裸 PID 强杀', result.stderr)
        self.assertEqual(run.request()['pid'], state['pid'])
        failure = subprocess.CompletedProcess([], 1, '', '内核不支持稳定进程句柄')
        with mock.patch('managed_process.subprocess.run', return_value=failure):
            with self.assertRaisesRegex(ValueError, '保留未排空记录'):
                run.kill_group([{'pid': state['pid'], 'start_ticks': state['start_ticks']}])
        self.assertEqual(run.request()['pid'], state['pid'])

    def test_recovers_remaining_group_after_native_leader_has_exited(self):
        self.model('SolveSpawnDescendantStringRef')
        first, before = self.start()
        previous = next(row for row in before['children'] if row['kind'] == 'plugin')
        gate = self.prefix / 'descendant'
        opener = urllib.request.build_opener(urllib.request.ProxyHandler({}))
        message = urllib.request.Request('http://127.0.0.1:' + str(self.http) +
                                         '/api/dcp/v4/plugins/model.test.1/calculate',
                                         data=json.dumps(str(gate)).encode(), headers={'Content-Type': 'application/json'})
        with opener.open(message, timeout=5) as response:
            self.assertEqual(response.status, 200)
        child_file = Path(str(gate) + '.child')
        self.wait(child_file.is_file)
        child_pid = int(child_file.read_text())
        self.assertEqual(os.getpgid(child_pid), child_pid)
        self.assertEqual(os.getsid(child_pid), previous['pid'])
        first.kill()
        first.wait()
        os.kill(previous['pid'], signal.SIGKILL)
        self.wait(lambda: process_stat(previous['pid']) is None)
        self.assertIsNotNone(alive_record(self.prefix))
        command = [sys.executable, '-B', str(ROOT / 'scripts/deploy/process_control.py'), '--prefix', str(self.prefix),
                   'watchdog', 'run']
        second = subprocess.Popen(command, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        self.daemons.append(second)
        self.wait(lambda: any(row['pid'] == previous['pid'] for row in request(self.prefix, 'status')['children']))
        self.assertIsNotNone(process_stat(child_pid))
        stopped = request(self.prefix, 'stop', kind='plugin', name='model_00', operation_timeout=.2, timeout=10)
        self.assertIsNone(process_stat(child_pid))
        current = next(row for row in stopped['children'] if row['kind'] == 'plugin')
        self.assertIsNone(current['pid'])
        self.assertIsNone(current['last_exit_code'])

    def test_failed_description_cache_tracks_declared_external_metadata(self):
        self.model('SolveTestStringRef')
        config = self.prefix / 'plugins/model/conf/model_00.yaml'
        program = self.prefix / 'bin/dcp_plugin_host'
        metadata = self.prefix / 'external-model/model_info.json'
        original = metadata.read_bytes()
        metadata.write_text('{}')
        cache = {}
        native = subprocess.check_output
        with mock.patch.object(control.subprocess, 'check_output', wraps=native) as describe:
            for _ in range(2):
                with self.assertRaisesRegex(ValueError, '配置描述失败'):
                    control.describe_configuration(self.prefix, program, config, cache, package=self.prefix / 'plugins/model')
            self.assertEqual(describe.call_count, 1)
            metadata.write_bytes(original)
            self.assertEqual(control.describe_configuration(self.prefix, program, config, cache, package=self.prefix / 'plugins/model')['plugin_id'], 'model.test.1')
            self.assertEqual(control.describe_configuration(self.prefix, program, config, cache, package=self.prefix / 'plugins/model')['plugin_id'], 'model.test.1')
            self.assertEqual(describe.call_count, 2)

    def test_wrong_generation_and_pid_start_are_rejected(self):
        self.start()
        run = current_runs(self.prefix)[0]
        state = run.request()
        with mock.patch.dict(run.launch, generation_id='0' * 32):
            with self.assertRaisesRegex(ValueError, '代次'):
                run.request()
        state['start_ticks'] = str(int(state['start_ticks']) + 1)
        with self.assertRaisesRegex(ValueError, '启动代次'):
            run.verify(state)
        with mock.patch.dict(run.launch, boot_id='other-boot'):
            with self.assertRaisesRegex(ValueError, '系统启动'):
                run.request()

    def test_budget_and_stopped_project_survive_supervisor_crash(self):
        first, _ = self.start()
        request(self.prefix, 'stop', kind='all')
        saved = json.loads((self.prefix / 'run/supervision.json').read_text())
        saved['children']['platform']['budget_exhausted'] = True
        atomic_record(self.prefix / 'run/supervision.json', saved)
        first.kill()
        first.wait()
        command = [sys.executable, '-B', str(ROOT / 'scripts/deploy/process_control.py'), '--prefix', str(self.prefix),
                   'watchdog', 'run']
        second = subprocess.Popen(command, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        self.daemons.append(second)
        def stopped():
            value = request(self.prefix, 'status')
            return value if value['phase'] == 'stopped' else None
        status = self.wait(stopped)
        self.assertFalse(status['desired_running'])
        self.assertTrue(status['children'][0]['budget_exhausted'])
        self.assertIsNone(status['children'][0]['pid'])

    def test_normal_supervisor_stop_keeps_exhaustion_and_explicit_restart_recovers(self):
        first, _ = self.start()
        request(self.prefix, 'stop', kind='all')
        saved_path = self.prefix / 'run/supervision.json'
        saved = json.loads(saved_path.read_text())
        saved['children']['platform']['budget_exhausted'] = True
        atomic_record(saved_path, saved)
        # 先接管持久额度，再走正常 shutdown；不以测试内存对象替代监督恢复。
        first.kill()
        first.wait()
        second, _ = self.start(phase='stopped')
        request(self.prefix, 'shutdown')
        second.wait(timeout=10)
        self.assertTrue(json.loads(saved_path.read_text())['daemon_stopped'])
        third, status = self.start(phase='degraded')
        platform = next(child for child in status['children'] if child['kind'] == 'platform')
        self.assertTrue(platform['budget_exhausted'])
        self.assertIsNone(platform['pid'])
        with self.assertRaises(ValueError):
            request(self.prefix, 'start', kind='all')
        restarted = request(self.prefix, 'restart', kind='all')
        self.assertEqual(restarted['phase'], 'running')
        self.assertFalse(restarted['children'][0]['budget_exhausted'])
        self.assertIsNone(third.poll())

    def test_durable_files_restore_before_commit_and_keep_committed_files(self):
        path = self.prefix / 'conf/operator.yaml'
        path.write_text('旧配置')
        journal = FileJournal(self.prefix)
        journal.remember(path)
        path.write_text('未提交配置')
        self.assertEqual(recover_files(self.prefix), 'rolled_back')
        self.assertEqual(path.read_text(), '旧配置')
        journal = FileJournal(self.prefix)
        journal.remember(path)
        path.write_text('新配置')
        journal.commit()
        self.assertEqual(recover_files(self.prefix), 'committed')
        self.assertEqual(path.read_text(), '新配置')

    def interrupt_role_maintenance(self, committed):
        first, before = self.start()
        request(self.prefix, 'stop', kind='all')
        path = self.prefix / 'run/supervision.json'
        saved = json.loads(path.read_text())
        saved['operation'] = {'id': uuid.uuid4().hex, 'operation': 'role_set', 'arguments': {'role': 'control'},
                              'phase': 'preparing', 'generations': {'platform': before['children'][0]['generation_id']},
                              'snapshot': {'project_running': True, 'desired_instances': [],
                                           'platform_paused': True, 'paused_instances': []}}
        atomic_record(path, saved)
        journal = FileJournal(self.prefix)
        journal.remember(self.config)
        changed = json.loads(self.original_config)
        changed['platform']['role'] = 'control'
        self.config.write_text(json.dumps(changed))
        if committed:
            journal.commit()
        first.kill()
        first.wait()
        _, after = self.start()
        self.assertEqual(after['role'], 'control' if committed else 'combined')
        self.assertNotEqual(after['children'][0]['generation_id'], before['children'][0]['generation_id'])
        self.assertIsNone(json.loads(path.read_text())['operation'])

    def test_role_maintenance_crash_before_commit_restores_original_configuration(self):
        self.interrupt_role_maintenance(False)

    def test_role_maintenance_crash_after_commit_uses_committed_configuration(self):
        self.interrupt_role_maintenance(True)

    def test_offline_stop_persists_intent_without_stopping_other_instances(self):
        self.model(instances=2)
        first, before = self.start()
        platform_pid = before['children'][0]['pid']
        first.kill()
        first.wait()
        control.offline_operation(self.prefix, 'stop', {'kind': 'plugin', 'name': 'model_00'})
        _, after = self.start()
        self.assertEqual(after['children'][0]['pid'], platform_pid)
        selected = next(row for row in after['children'] if row['instance_name'] == 'model_00')
        other = next(row for row in after['children'] if row['instance_name'] == 'model_01')
        self.assertIsNone(selected['pid'])
        self.assertFalse(selected['desired_running'])
        self.assertIsNotNone(other['pid'])

    def test_plugins_group_restart_keeps_platform_and_replaces_plugins(self):
        self.model(instances=2)
        _, before = self.start()
        after = request(self.prefix, 'restart', kind='plugins')
        self.assertEqual(before['children'][0]['pid'], after['children'][0]['pid'])
        self.assertNotEqual([row['pid'] for row in before['children'][1:]],
                            [row['pid'] for row in after['children'][1:]])

    def test_corrupt_supervision_is_preserved_and_does_not_kill_running_business(self):
        first, before = self.start()
        run = current_runs(self.prefix)[0]
        path = self.prefix / 'run/supervision.json'
        saved = json.loads(path.read_text())
        first.kill()
        first.wait()
        corrupt = dict(saved, project_running='false')
        atomic_record(path, corrupt)
        try:
            result = subprocess.run([sys.executable, '-B', str(ROOT / 'scripts/deploy/process_control.py'),
                                     '--prefix', str(self.prefix), 'watchdog', 'run'],
                                    stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, timeout=10)
            self.assertNotEqual(result.returncode, 0)
            self.assertIn('监督记录的运行意图非法',
                          (self.prefix / 'logs/console/watchdog.console.log').read_text())
            self.assertEqual(run.request()['pid'], before['children'][0]['pid'])
            self.assertEqual(json.loads(path.read_text()), corrupt)
        finally:
            atomic_record(path, saved)

    def test_maintenance_invalid_phase_preserves_backups(self):
        journal = FileJournal(self.prefix)
        journal.remember(self.config)
        self.config.write_text('未提交')
        record = dict(journal.value, phase='unknown')
        atomic_record(journal.record, record)
        try:
            with self.assertRaisesRegex(ValueError, '维护记录阶段'):
                recover_files(self.prefix)
            self.assertTrue(journal.directory.is_dir())
            self.assertEqual(self.config.read_text(), '未提交')
        finally:
            atomic_record(journal.record, journal.value)
            recover_files(self.prefix)

    def test_corrupt_instance_record_blocks_only_that_instance(self):
        self.model(instances=2)
        first, before = self.start()
        pointer = self.prefix / 'run/instances/plugin-model_00/current.json'
        saved = json.loads(pointer.read_text())
        first.kill()
        first.wait()
        atomic_record(pointer, {'version': 1, 'generation_id': 'invalid'})
        try:
            _, after = self.start('degraded')
            self.assertEqual(before['children'][0]['pid'], after['children'][0]['pid'])
            blocked = next(row for row in after['children'] if row['instance_name'] == 'model_00')
            healthy = next(row for row in after['children'] if row['instance_name'] == 'model_01')
            self.assertEqual(blocked['phase'], 'blocked')
            self.assertEqual(healthy['pid'], before['children'][2]['pid'])
            with mock.patch.object(control.subprocess, 'check_output', side_effect=AssertionError('禁止描述子进程')):
                result = control.read_status_query(self.prefix, {}, after)
            uncertain = next(row for row in result['result']['processes'] if row['instance_name'] == 'model_00')
            self.assertEqual(uncertain['status'], 'unknown')
            self.assertEqual(uncertain['description_source'], 'unknown')
        finally:
            atomic_record(pointer, saved)


if __name__ == '__main__':
    if ARGS.benchmark:
        fixture = ManagedRecoveryTest()
        fixture.setUp()
        try:
            fixture.model('SolveTestStringRef', instances=28)
            calls = fixture.prefix / 'description-calls.log'
            daemon, state = fixture.start(describe_calls=calls)
            with mock.patch.object(control.subprocess, 'check_output', side_effect=AssertionError('禁止描述子进程')):
                control.read_status_query(fixture.prefix, {'include_display': True}, state)
            samples = []
            for _ in range(15):
                started = time.perf_counter()
                result = subprocess.run([sys.executable, '-B', str(ROOT / 'scripts/deploy/process_control.py'),
                                         '--prefix', str(fixture.prefix), 'status', '--format=json'],
                                        stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, timeout=10)
                assert result.returncode == 0, result.stderr
                assert len(json.loads(result.stdout)['processes']) == 29
                samples.append(time.perf_counter() - started)
            lines = calls.read_text().splitlines()
            assert lines[0] == 'ready' and len(lines) == 1, lines
            print(json.dumps({'models': 28, 'samples': samples, 'median_seconds': statistics.median(samples),
                              'p95_seconds': sorted(samples)[14], 'native_description_calls': len(lines) - 1}, indent=2))
        finally:
            fixture.cleanup()
    else:
        unittest.main(argv=[sys.argv[0], *REMAINING])
