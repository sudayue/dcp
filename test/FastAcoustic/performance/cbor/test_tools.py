"""隔离探针的参数失败路径与门槛报告合同，不注册为生产依赖测试。"""
from pathlib import Path
import copy
import json
import os
import subprocess
import tempfile
import unittest

from run_gate import evaluate_event_gate, event_time_limit_us

ROOT = Path(__file__).resolve().parents[4]
EVIDENCE = Path(os.environ.get('DCP_CBOR_EVIDENCE', ROOT / 'build/verification/cbor-phase1-20261105/production/event-131072'))


class GateToolTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.binary = EVIDENCE / 'event-gate'
        if not cls.binary.is_file():
            raise RuntimeError('缺少隔离探针，请先运行prepare.py')

    def test_missing_arguments_fail(self):
        result = subprocess.run([str(self.binary)], cwd=ROOT, capture_output=True, text=True)
        self.assertEqual(result.returncode, 1)
        self.assertIn('参数', result.stderr)

    def test_invalid_selection_or_missing_reference_does_not_write_result(self):
        with tempfile.TemporaryDirectory(dir=EVIDENCE) as folder:
            prefix = Path(folder) / 'result'
            missing = Path(folder) / 'missing.raw'
            cases = [('wrong', 'encode', '1'), ('raw', 'unknown', '1'),
                     ('raw', 'encode', '0'), ('raw', 'encode', '1'),
                     ('cbor', 'decode', '1')]
            for backend, operation, samples in cases:
                with self.subTest(backend=backend, operation=operation, samples=samples):
                    result = subprocess.run([str(self.binary), backend, operation, '31', samples, '0',
                                             str(prefix), str(missing), str(missing)],
                                            cwd=ROOT, capture_output=True, text=True)
                    self.assertEqual(result.returncode, 1)
                    self.assertFalse(prefix.with_suffix('.json').exists())

    def test_report_is_consistent_with_its_recorded_limits(self):
        summary = json.loads((EVIDENCE / 'gate-summary.json').read_text())
        failed = False
        for operation in ['encode', 'view', 'full', 'decode']:
            with self.subTest(operation=operation):
                entry = summary[operation]
                for backend in ['raw', 'cbor']:
                    report = entry[backend]
                    self.assertEqual(report['samples'], 1000)
                    self.assertEqual(len(report['round_p95_us']), 5)
                    self.assertGreater(report['body_bytes'], 1024 * 1024)
                if operation in ['encode', 'full']:
                    # 历史报告按当时记录的门槛自洽，不能静默套用新规则覆盖旧结论。
                    failed |= entry['cbor']['p95_us'] > entry['p95_limit_us']
                if operation in ['encode', 'decode']:
                    failed |= entry['rss_ratio'] > 1.1
        self.assertEqual(summary['gate_passed'], not failed)
        self.assertEqual(bool(summary['failures']), failed)


class EventTimePolicyTest(unittest.TestCase):
    @staticmethod
    def summary():
        metric = {'raw': {'p95_us': 3000, 'body_bytes': 2 * 1024 * 1024, 'vmhwm_kib': 1000},
                  'cbor': {'p95_us': 3000, 'body_bytes': 2 * 1024 * 1024, 'vmhwm_kib': 1000}}
        return {'records': 131072, **{name: copy.deepcopy(metric) for name in ['encode', 'full', 'decode']}}

    def test_large_event_full_accepts_exactly_sixty_ms_and_rejects_more(self):
        report = self.summary()
        report['full']['cbor']['p95_us'] = 63000
        self.assertEqual(evaluate_event_gate(report), [])
        self.assertEqual(report['full']['p95_limit_us'], 63000)
        report['full']['cbor']['p95_us'] = 63000.001
        self.assertIn('full p95超过用户确认的时间门槛', evaluate_event_gate(report))
        self.assertFalse(report['gate_passed'])

    def test_large_event_encoding_still_has_twenty_ms_limit(self):
        report = self.summary()
        report['encode']['cbor']['p95_us'] = 23000
        self.assertEqual(evaluate_event_gate(report), [])
        report['encode']['cbor']['p95_us'] = 23000.001
        self.assertIn('encode p95超过用户确认的时间门槛', evaluate_event_gate(report))
        self.assertEqual(report['encode']['p95_limit_us'], 23000)

    def test_either_large_size_condition_enables_full_exception(self):
        self.assertEqual(event_time_limit_us(3000, 1024 * 1024, 31, 'full'), 63000)
        self.assertEqual(event_time_limit_us(3000, 1024 * 1024 - 1, 4096, 'full'), 63000)

    def test_small_event_keeps_original_absolute_and_relative_limits(self):
        self.assertEqual(event_time_limit_us(500, 1024 * 1024 - 1, 4095, 'full'), 1500)
        self.assertEqual(event_time_limit_us(1000, 1024 * 1024 - 1, 4095, 'full'), 1200)
        self.assertEqual(event_time_limit_us(500, 1024 * 1024 - 1, 4095, 'encode'), 1500)

    def test_memory_limits_are_not_relaxed(self):
        for operation in ['encode', 'decode']:
            report = self.summary()
            report[operation]['cbor']['vmhwm_kib'] = 1100
            self.assertEqual(evaluate_event_gate(report), [])
            report[operation]['cbor']['vmhwm_kib'] = 1101
            self.assertIn(f'{operation} VmHWM超过内存门槛', evaluate_event_gate(report))



class OtherToolTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.evidence = EVIDENCE.parent / 'other'
        cls.binary = cls.evidence / 'other-gate'
        if not cls.binary.is_file():
            raise RuntimeError('缺少补充性能工具，请先运行prepare_other.py')

    def test_invalid_cli_selection(self):
        runner = Path(__file__).with_name('run_other.py')
        cases = [['--case', 'wrong:1'], ['--case', 'tl:0'], ['--case', 'rays:-1'],
                 ['--case', 'tl:1048577'], ['--cpu', '999999', '--science-only']]
        for args in cases:
            with self.subTest(args=args):
                result = subprocess.run(['python3', '-B', str(runner), '--evidence-dir', str(self.evidence), *args],
                                        cwd=ROOT, capture_output=True, text=True)
                self.assertNotEqual(result.returncode, 0)

    def test_invalid_binary_selection_does_not_write_report(self):
        for scenario, operation in [('wrong', 'encode'), ('tl', 'unknown')]:
            with self.subTest(scenario=scenario, operation=operation):
                with tempfile.TemporaryDirectory(dir=self.evidence) as folder:
                    prefix = Path(folder) / 'missing'
                    result = subprocess.run([str(self.binary), scenario, 'cbor', operation, '15', '1', '0',
                                             str(prefix), str(prefix), str(prefix)],
                                            cwd=ROOT, capture_output=True, text=True)
                    self.assertEqual(result.returncode, 1)
                    self.assertFalse(prefix.with_suffix('.json').exists())


if __name__ == '__main__':
    unittest.main()
