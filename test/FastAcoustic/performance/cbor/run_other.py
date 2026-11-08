"""补充场景的固定五轮性能对照，可先只执行科学及失败恢复验证。"""
from pathlib import Path
import argparse
import hashlib
import json
import math
import os
import random
import statistics
import subprocess
import time

ROOT = Path(__file__).resolve().parents[4]
SOURCE = Path(__file__).resolve().parent
DEFAULT_DEST = ROOT / 'build/verification/cbor-phase1-20261105/production/other'
SCENARIOS = ('tl', 'multiple', 'rays', 'arrivals')


def parse_case(text):
    try:
        scenario, value = text.split(':')
        size = int(value)
    except ValueError as error:
        raise argparse.ArgumentTypeError('场景格式应为tl:15、rays:4096等') from error
    if scenario not in SCENARIOS or size < 0 or size > 4 * 1024 * 1024:
        raise argparse.ArgumentTypeError('场景或规模超出支持范围')
    if scenario in ('tl', 'multiple'):
        depth = 3 if size == 15 else (1024 if size >= 1024 * 1024 else 1)
        if size == 0 or size % depth:
            raise argparse.ArgumentTypeError('连续场规模与二维网格不匹配')
    return scenario, size


def percentile95(values):
    return sorted(values)[math.ceil(len(values) * .95) - 1]


def execute(destination, cases, science_only, cpu):
    manifest = json.loads((destination / 'manifest.json').read_text())
    for name, digest in manifest['sha256'].items():
        if hashlib.sha256((ROOT / name).read_bytes()).hexdigest() != digest:
            raise RuntimeError(f'补充原型源码或依赖已变，请重新prepare_other：{name}')
    if cpu not in os.sched_getaffinity(0):
        raise RuntimeError('指定CPU不在当前可用亲和性中')
    config = {'cases': cases, 'cpu': cpu, 'rounds': 5, 'samples': 200, 'warmup': 20,
              'backend': manifest.get('backend', 'prototype'),
              'time_rule': '大结果+20000us；小结果raw<1000us时+1000us，否则1.2倍',
              'rss_rule': '正文>=1MiB或记录>=4096时最多1.1倍，否则最多增加2MiB',
              'runner_sha256': hashlib.sha256(Path(__file__).read_bytes()).hexdigest(),
              'background': os.environ.get('DCP_CBOR_BACKGROUND', '未登记')}
    if not science_only:
        (destination / 'run-config.json').write_text(json.dumps(config, ensure_ascii=False, indent=2) + '\n')

    def command(scenario, size, backend, operation, prefix, samples=200, warmup=20):
        return ['taskset', '-c', str(cpu), str(destination / 'other-gate'), scenario, backend,
                operation, str(size), str(samples), str(warmup), str(prefix),
                str(destination / f'{scenario}-{size}.raw'), str(destination / f'{scenario}-{size}.cbor')]

    scientific = []
    for scenario, size in cases:
        prefix = destination / f'{scenario}-{size}'
        result = subprocess.run(command(scenario, size, 'cbor', 'fixture', prefix, 1, 0),
                                cwd=ROOT, text=True, capture_output=True)
        (destination / f'{scenario}-{size}-science.log').write_text(result.stdout + result.stderr)
        if result.returncode:
            raise RuntimeError(f'科学对照失败：{scenario}/{size}：{result.stderr}')
        report = json.loads(result.stdout)
        if report['actual_count'] != size or report['size'] != size:
            raise RuntimeError('实际记录或网格数与请求规模不同')
        scientific.append(report)
        print(f'科学及失败恢复通过：{scenario}/{size}', flush=True)
    (destination / ('science-only.json' if science_only else 'science-final.json')).write_text(
        json.dumps(scientific, ensure_ascii=False, indent=2) + '\n')
    if science_only:
        return 0
    started = time.monotonic()
    summaries = []
    randomizer = random.Random(4096)
    for scenario, size in cases:
        reports = []
        for round_index in range(5):
            operations = ['encode', 'view', 'full', 'decode']
            randomizer.shuffle(operations)
            for operation in operations:
                order = ['raw', 'cbor'] if round_index % 2 == 0 else ['cbor', 'raw']
                for backend in order:
                    prefix = destination / f'{scenario}-{size}-r{round_index}-{operation}-{backend}'
                    result = subprocess.run(command(scenario, size, backend, operation, prefix),
                                            cwd=ROOT, text=True, capture_output=True)
                    prefix.with_suffix('.log').write_text(result.stderr)
                    if result.returncode:
                        raise RuntimeError(f'性能进程失败：{prefix}：{result.stderr}')
                    report = json.loads(prefix.with_suffix('.json').read_text())
                    if report['size'] != size or report['actual_count'] != size or len(report['samples_us']) != 200:
                        raise RuntimeError('性能进程实际规模或样本数错误')
                    reports.append({'round': round_index, **report})
            print(f'完成{scenario}/{size}第{round_index+1}/5轮', flush=True)
        summary = {'scenario': scenario, 'size': size,
                   'unit': '接收网格单元' if scenario in ('tl', 'multiple') else ('RayPoint记录' if scenario == 'rays' else 'Arrival记录')}
        for operation in ['encode', 'view', 'full', 'decode']:
            metric = {}
            for backend in ['raw', 'cbor']:
                rows = [row for row in reports if row['operation'] == operation and row['backend'] == backend]
                values = [sample for row in rows for sample in row['samples_us']]
                metric[backend] = {'p50_us': statistics.median(values), 'p95_us': percentile95(values),
                                   'vmhwm_kib': max(row['vmhwm_kib'] for row in rows),
                                   'body_bytes': rows[0]['body_bytes'], 'samples': len(values),
                                   'round_p95_us': [row['p95_us'] for row in rows]}
            metric['p95_ratio'] = metric['cbor']['p95_us'] / metric['raw']['p95_us']
            metric['p95_increment_us'] = metric['cbor']['p95_us'] - metric['raw']['p95_us']
            metric['rss_ratio'] = metric['cbor']['vmhwm_kib'] / metric['raw']['vmhwm_kib']
            metric['rss_increment_kib'] = metric['cbor']['vmhwm_kib'] - metric['raw']['vmhwm_kib']
            summary[operation] = metric
        failures = []
        for operation in ['encode', 'full']:
            metric = summary[operation]
            large = metric['raw']['body_bytes'] >= 1024 * 1024 or (scenario in ('rays', 'arrivals') and size >= 4096)
            baseline = metric['raw']['p95_us']
            if large:
                limit = baseline + 20000
            elif baseline < 1000:
                limit = baseline + 1000
            else:
                limit = baseline * 1.2
            metric['p95_limit_us'] = limit
            if metric['cbor']['p95_us'] > limit:
                failures.append(f'{operation}超过时间门槛')
        large = summary['encode']['raw']['body_bytes'] >= 1024 * 1024 or (scenario in ('rays', 'arrivals') and size >= 4096)
        for operation in ['encode', 'decode']:
            metric = summary[operation]
            limit = metric['raw']['vmhwm_kib'] * 1.1 if large else metric['raw']['vmhwm_kib'] + 2048
            metric['rss_limit_kib'] = limit
            if metric['cbor']['vmhwm_kib'] > limit:
                failures.append(f'{operation}超过内存门槛')
        summary['failures'] = failures
        summary['gate_passed'] = not failures
        summaries.append(summary)
        (destination / f'{scenario}-{size}-summary.json').write_text(json.dumps(summary, ensure_ascii=False, indent=2) + '\n')
    result = {'backend': manifest.get('backend', 'prototype'), 'baseline_commit': manifest.get('baseline'),
              'cases': summaries, 'gate_passed': all(case['gate_passed'] for case in summaries),
              'elapsed_s': time.monotonic() - started}
    (destination / 'summary.json').write_text(json.dumps(result, ensure_ascii=False, indent=2) + '\n')
    return 0 if result['gate_passed'] else 2


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--evidence-dir', type=Path, default=DEFAULT_DEST)
    parser.add_argument('--case', type=parse_case, action='append')
    parser.add_argument('--science-only', action='store_true')
    parser.add_argument('--cpu', type=int, default=0)
    args = parser.parse_args()
    selected = args.case or [('tl', 15), ('tl', 1048576), ('multiple', 15), ('multiple', 1048576),
                             ('rays', 4096), ('rays', 131072), ('arrivals', 4096), ('arrivals', 131072)]
    raise SystemExit(execute(args.evidence_dir.resolve(), selected, args.science_only, args.cpu))
