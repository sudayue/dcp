"""用固定cbor2标准库核对Event原型；typed-array语义适配不解析CBOR字节布局。"""
from __future__ import annotations

import argparse
import array
import importlib.metadata
import io
import json
import math
from pathlib import Path
import struct
import subprocess
import sys
from typing import NamedTuple

ROOT = Path(__file__).resolve().parents[4]
COUNTS = [0, 31, 4095, 4096, 4097, 131072]
# RFC 8746：小端binary32/binary64分别为85/86，87是binary128，禁止误认成double。
TAGS = {'i32': 78, 'u8': 64, 'f32': 85, 'f64': 86}
ARRAY_CODES = {64: 'B', 70: 'I', 78: 'i', 85: 'f', 86: 'd'}
STRUCT_CODES = {'i32': 'i', 'u8': 'B', 'f32': 'f', 'f64': 'd'}


class TypedColumn(NamedTuple):
    tag: int
    values: array.array


def require(condition: bool, message: str) -> None:
    if not condition:
        raise ValueError(message)


def typed_array_hook(_decoder, tagged):
    require(tagged.tag in ARRAY_CODES, f'不支持的CBOR语义标签：{tagged.tag}')
    require(isinstance(tagged.value, bytes), 'typed array必须使用CBOR字节串')
    values = array.array(ARRAY_CODES[tagged.tag])
    require(len(tagged.value) % values.itemsize == 0, 'typed array字节长度不能整除元素宽度')
    values.frombytes(tagged.value)
    if sys.byteorder != 'little' and values.itemsize > 1:
        values.byteswap()
    return TypedColumn(tagged.tag, values)


def same_value(actual, expected) -> bool:
    if isinstance(expected, float):
        if math.isnan(expected):
            return math.isnan(actual)
        return actual == expected and math.copysign(1.0, actual) == math.copysign(1.0, expected)
    return actual == expected


def compare_fixture(evidence: Path, count: int, layout: dict, decoder_type) -> dict:
    raw = (evidence / f'reference-{count}.raw').read_bytes()
    body = (evidence / f'fixture-{count}.cbor').read_bytes()
    stream = io.BytesIO(body)
    decoded = decoder_type(stream, tag_hook=typed_array_hook).decode()
    require(stream.tell() == len(body), 'CBOR正文含尾随字节')
    require(decoded.get('format') == 'acoustic_cbor_v1', 'CBOR格式标识错误')
    require(decoded.get('runType') == 'CoherentReverb', 'CBOR模式错误')
    part = decoded['parts']['events']
    require(part['status'] == 'available', 'Event状态错误')

    fields = layout['fields']
    names = {name for name, _kind in fields}
    raw_record = struct.Struct('<' + ''.join(STRUCT_CODES[kind] for _name, kind in fields))
    require(raw_record.size == layout['size'], '独立raw字段表宽度不匹配')
    require(len(raw) >= 4, 'raw分组头截断')
    group_count = struct.unpack_from('<I', raw)[0]
    start = 4 + group_count * 4
    require(len(raw) >= start, 'raw分组终点截断')
    ends = list(struct.unpack_from(f'<{group_count}I', raw, 4))
    require((len(raw) - start) == count * raw_record.size, 'raw记录数量错误')
    require((ends[-1] if ends else 0) == count, 'raw最后终点错误')
    require(all(a <= b for a, b in zip([0] + ends, ends)), 'raw分组终点非单调')
    decoded_ends = []
    for chunk in part['groupEnds']:
        require(isinstance(chunk, TypedColumn) and chunk.tag == 70, 'CBOR终点块类型错误')
        require(len(chunk.values) <= 4096, 'CBOR终点块超过4096个')
        decoded_ends.extend(chunk.values)
    require(decoded_ends == ends, '跨语言分组终点不一致')

    records = iter(raw_record.iter_unpack(memoryview(raw)[start:]))
    compared = 0
    nan_values = 0
    negative_zero_values = 0
    signed_negative_values = 0
    blocks = part['blocks']
    for block_index, block in enumerate(blocks):
        require(set(block) == names, f'第{block_index}块的列名不完整或有额外列')
        columns = []
        for name, kind in fields:
            column = block[name]
            require(isinstance(column, TypedColumn) and column.tag == TAGS[kind], f'列{name}的typed-array标签错误')
            columns.append(column.values)
        size = len(columns[0])
        require(0 < size <= 4096, 'CBOR记录块长度错误')
        require(all(len(column) == size for column in columns), 'CBOR同块列长度不一致')
        for index in range(size):
            expected = next(records)
            for field_index, (name, kind) in enumerate(fields):
                value = expected[field_index]
                require(same_value(columns[field_index][index], value), f'第{compared}条的{name}值不同')
                if isinstance(value, float):
                    nan_values += math.isnan(value)
                    negative_zero_values += value == 0 and math.copysign(1.0, value) < 0
                elif kind == 'i32':
                    signed_negative_values += value < 0
            compared += 1
    require(compared == count and next(records, None) is None, 'CBOR记录总数不一致')
    require(len(blocks) == (count + 4095) // 4096, 'CBOR块数量错误')
    return {'records': compared, 'fields': len(fields), 'blocks': len(blocks),
            'groups': len(ends), 'empty_groups': sum(a == b for a, b in zip([0] + ends, ends)),
            'nan_values': nan_values, 'negative_zero_values': negative_zero_values,
            'signed_negative_values': signed_negative_values, 'raw_bytes': len(raw), 'cbor_bytes': len(body)}


def run(evidence: Path) -> None:
    dependencies = evidence / 'cross-language/python'
    require(dependencies.is_dir(), '隔离cbor2依赖不存在，请先按说明安装5.6.5')
    sys.path.insert(0, str(dependencies))
    import cbor2
    require(importlib.metadata.version('cbor2') == '5.6.5', 'cbor2版本必须为5.6.5')
    require(Path(cbor2.__file__).resolve().is_relative_to(dependencies.resolve()), 'cbor2未从隔离目录载入')
    code = getattr(cbor2.CBORDecoder.__init__, '__code__', None)
    require(code is not None and Path(code.co_filename).resolve().is_relative_to(dependencies.resolve()),
            '本次固定使用已安装的纯Python解码后端，禁止静默混入全局C扩展')
    layout = json.loads(subprocess.check_output(
        ['git', 'show', 'b89bf3d9:docs/dar1-layout.json'], cwd=ROOT, text=True))['records']['Event']
    report = {'library': 'cbor2', 'version': '5.6.5', 'backend': '纯Python（py3-none-any）',
              'python': sys.version, 'rfc8746_tags': TAGS,
              'cases': [compare_fixture(evidence, count, layout, cbor2.CBORDecoder) for count in COUNTS]}
    report_path = evidence / 'cross-language/python-results.json'
    report_path.write_text(json.dumps(report, ensure_ascii=False, indent=2) + '\n')
    print(json.dumps(report, ensure_ascii=False))


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--evidence-dir', type=Path, default=ROOT / 'build/verification/cbor-phase1-20261105')
    args = parser.parse_args()
    try:
        run(args.evidence_dir.resolve())
    except Exception as error:
        print(f'跨语言Event核对失败：{error}', file=sys.stderr)
        raise SystemExit(1)
