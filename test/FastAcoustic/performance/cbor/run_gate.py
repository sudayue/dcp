"""对照真实生产CBOR与封存raw，固定五轮并按用户绝对耗时门槛报告。"""
from pathlib import Path
import argparse
import hashlib
import json
import math
import os
import platform
import random
import statistics
import subprocess
import time

ROOT = Path(__file__).resolve().parents[4]
SOURCE = Path(__file__).resolve().parent


def percentile95(values):
    return sorted(values)[math.ceil(len(values) * .95) - 1]



def event_time_limit_us(baseline_us, body_bytes, records, operation):
    """Event大结果full允许+60ms；编码和小结果维持此前门槛。"""
    large = body_bytes >= 1024 * 1024 or records >= 4096
    if large:
        return baseline_us + (60000 if operation == 'full' else 20000)
    if baseline_us < 1000:
        return baseline_us + 1000
    return baseline_us * 1.2


def evaluate_event_gate(summary):
    """只更新Event门槛及判定，不改动测量值；可用于冻结证据重判。"""
    failures = []
    for operation in ['encode', 'full']:
        entry = summary[operation]
        limit = event_time_limit_us(entry['raw']['p95_us'], entry['raw']['body_bytes'],
                                    summary['records'], operation)
        entry['p95_limit_us'] = limit
        if entry['cbor']['p95_us'] > limit:
            failures.append(f'{operation} p95超过用户确认的时间门槛')
    for operation in ['encode', 'decode']:
        entry = summary[operation]
        large = entry['raw']['body_bytes'] >= 1024 * 1024 or summary['records'] >= 4096
        limit = entry['raw']['vmhwm_kib'] * 1.1 if large else entry['raw']['vmhwm_kib'] + 2048
        entry['rss_limit_kib'] = limit
        if entry['cbor']['vmhwm_kib'] > limit:
            failures.append(f'{operation} VmHWM超过内存门槛')
    summary['gate_passed'] = not failures
    summary['failures'] = failures
    summary['time_policy'] = '大Event full+60000us、encode+20000us；小结果原<1000us时+1000us，否则1.2倍'
    return failures


def run(destination, count):
    manifest = json.loads((destination / 'frozen-manifest.json').read_text())
    for name, digest in manifest['sha256'].items():
        if hashlib.sha256((ROOT / name).read_bytes()).hexdigest() != digest:
            raise RuntimeError(f'冻结源码或依赖已变化，请重新prepare：{name}')
    binary = destination / 'event-gate'
    destination = destination / f'event-{count}'
    destination.mkdir(exist_ok=True)
    (destination / 'frozen-manifest.json').write_text(json.dumps(manifest, indent=2) + '\n')
    if not (destination / 'event-gate').exists():
        (destination / 'event-gate').symlink_to(binary)
    cpu = min(os.sched_getaffinity(0))
    config = {'cpu': cpu, 'rounds': 5, 'warmup': 20, 'samples': 200,
              'records': count, 'block_size': 4096,
              'operations': ['encode', 'view', 'full', 'decode'],
              'backend': manifest.get('backend', 'prototype'),
              'time_policy': '大Event full+60000us、encode+20000us；小结果raw<1000us时+1000us，否则1.2倍', 'rss_ratio_limit': 1.1,
              'runner_sha256': hashlib.sha256(Path(__file__).read_bytes()).hexdigest(),
              'platform': platform.platform(),
              'background': os.environ.get('DCP_CBOR_BACKGROUND', '未登记')}

    (destination / 'gate-config.json').write_text(json.dumps(config, indent=2) + '\n')

    def command(backend, operation, count, samples, warmup, prefix):
        return ['taskset', '-c', str(cpu), str(destination / 'event-gate'),
                backend, operation, str(count), str(samples), str(warmup), str(prefix),
                str(destination / f'reference-{count}.raw'),
                str(destination / f'fixture-{count}.cbor')]

    scientific = []
    for fixture_count in [0, 31, 4095, 4096, 4097, 131072]:
        result = subprocess.run(command('cbor', 'fixture', fixture_count, 1, 0,
                                destination / f'fixture-{fixture_count}'), cwd=ROOT,
                                capture_output=True, text=True)
        (destination / f'science-{fixture_count}.log').write_text(result.stdout + result.stderr)
        if result.returncode:
            raise RuntimeError(f'科学/失败恢复回归未通过：{fixture_count}，{result.stderr}')
        scientific.append(json.loads(result.stdout))
    (destination / 'science-final.json').write_text(json.dumps(scientific, indent=2) + '\n')
    print('科学与失败恢复回归：6组全部通过', flush=True)
    records = []
    start = time.monotonic()
    randomizer = random.Random(4096)
    for round_index in range(5):
        operations = list(config['operations'])
        randomizer.shuffle(operations)
        for operation in operations:
            order = ['raw', 'cbor'] if round_index % 2 == 0 else ['cbor', 'raw']
            for backend in order:
                prefix = destination / f'r{round_index}-{operation}-{backend}'
                result = subprocess.run(command(backend, operation, count, 200, 20, prefix),
                                        cwd=ROOT, capture_output=True, text=True)
                prefix.with_suffix('.log').write_text(result.stderr)
                if result.returncode:
                    raise RuntimeError(f'测量进程失败：{prefix}，{result.stderr}')
                report = json.loads(prefix.with_suffix('.json').read_text())
                if report['records'] != config['records']:
                    raise RuntimeError('测量记录数与场景配置不一致')
                records.append({'round': round_index, **report})
                print(f'已完成 {len(records)}/40：第{round_index+1}轮 {operation}/{backend}', flush=True)
    summary = {}
    for operation in config['operations']:
        stats = {}
        for backend in ['raw', 'cbor']:
            rows = [x for x in records if x['operation'] == operation and x['backend'] == backend]
            values = [sample for row in rows for sample in row['samples_us']]
            stats[backend] = {'p50_us': statistics.median(values), 'p95_us': percentile95(values),
                              'vmhwm_kib': max(x['vmhwm_kib'] for x in rows),
                              'round_p95_us': [x['p95_us'] for x in rows],
                              'body_bytes': rows[0]['body_bytes'], 'samples': len(values)}
        stats['p95_ratio'] = stats['cbor']['p95_us'] / stats['raw']['p95_us']
        stats['rss_ratio'] = stats['cbor']['vmhwm_kib'] / stats['raw']['vmhwm_kib']
        summary[operation] = stats
    summary['records'] = count
    summary['backend'] = manifest.get('backend', 'prototype')
    failures = evaluate_event_gate(summary)
    summary['elapsed_s'] = time.monotonic() - start
    summary['scope'] = f'{count}条Event；view为补充项，encode/full和独立内存是硬门槛'
    (destination / 'gate-summary.json').write_text(json.dumps(summary, ensure_ascii=False, indent=2) + '\n')
    for operation in config['operations']:
        value = summary[operation]
        print(operation, 'raw/cbor p95(us)', value['raw']['p95_us'], value['cbor']['p95_us'],
              '比例', value['p95_ratio'], 'RSS比例', value['rss_ratio'])
    print('门槛结果：', '通过' if not failures else '未通过：' + '；'.join(failures))
    return 0 if not failures else 2


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--evidence-dir', type=Path,
                        default=ROOT / 'build/verification/cbor-phase1-20261105/production')
    parser.add_argument('--records', type=int, default=4096)
    arguments = parser.parse_args()
    if arguments.records < 0 or arguments.records > 256 * 1024 * 1024 // 270:
        parser.error('记录数超出探针支持范围')
    raise SystemExit(run(arguments.evidence_dir.resolve(), arguments.records))
