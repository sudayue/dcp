"""使用cbor2解码acoustic_cbor_v1；结果自带形状，记录保持分块列，按需取行。"""
from array import array
import io
import math
import sys
import time

import cbor2

MAX_RESULT_BYTES = 256 * 1024 * 1024
KINDS = ('tl', 'source_fields', 'array_field', 'rays', 'eigen_rays', 'arrivals',
         'events', 'broadband_intensity', 'array_weights', 'collisions', 'coordinates')
TAGS = {64: 'B', 70: 'I', 78: 'i', 85: 'f', 86: 'd'}
COORDINATES = ('sourceDepths', 'receiverDepths', 'receiverRanges', 'launchAngles', 'frequencies', 'weights')


def check_deadline(deadline):
    if deadline is not None and time.monotonic() >= deadline:
        raise TimeoutError("完整结果解码超过总期限")


def require(condition, message):
    if not condition:
        raise ValueError(message)


def numeric(value, code=None):
    require(isinstance(value, array) and (code is None or value.typecode == code), '数值数组标签或元素类型错误')
    return value


def record_count(blocks):
    return sum(len(next(iter(block.values()))) for block in blocks)


def iter_records(blocks):
    """仅在调用者迭代时生成所需记录，不展开全部声线或事件。"""
    for block in blocks:
        names = tuple(block)
        for index in range(len(block[names[0]])):
            yield {name: block[name][index] for name in names}


def group_ends(part):
    for chunk in part['groupEnds']:
        yield from chunk


def _blocks(value):
    require(isinstance(value, list), '记录块必须为数组')
    columns = None
    for block in value:
        require(isinstance(block, dict) and bool(block), '记录块必须是非空命名列对象')
        current = {name: numeric(values).typecode for name, values in block.items()}
        require(columns is None or columns == current, '各记录块列名或元素类型不一致')
        columns = current
        count = None
        for name, values in block.items():
            require(isinstance(name, str) and bool(name), '记录列名必须为非空字符串')
            numeric(values)
            if count is None:
                count = len(values)
            require(len(values) == count and 0 < count <= 4096, '同块列长度不一致或超过4096条')
    return record_count(value)


def _shape(part, rank, code):
    shape = part.get('shape')
    require(isinstance(shape, list) and len(shape) == rank, '结果shape维数错误')
    count = 1
    for size in shape:
        require(type(size) is int and 0 < size <= 0x7fffffff, '结果shape必须为正整数')
        count *= size
    values = numeric(part.get('values'), code)
    require(count == len(values), 'shape与数值数组长度不一致')
    return shape


def _ends(part, expected):
    chunks = part.get('groupEnds')
    require(isinstance(chunks, list), 'groupEnds必须为分块数组')
    previous = 0
    groups = 0
    for chunk in chunks:
        numeric(chunk, 'I')
        require(0 < len(chunk) <= 4096, '分组终点块长度错误')
        for end in chunk:
            require(previous <= end <= expected, '分组终点非单调或超出记录数量')
            previous = end
            groups += 1
    require(previous == expected, '分组最后终点与记录数量不一致')
    return groups


def decode_result(data, deadline=None):
    """返回与正文同形的dict；typed arrays为array.array，不依赖请求或网格猜测。"""
    check_deadline(deadline)
    require(isinstance(data, (bytes, bytearray, memoryview)) and len(data) <= MAX_RESULT_BYTES, '结果超过256MiB或正文类型错误')

    def typed_array(_decoder, tag):
        check_deadline(deadline)
        require(tag.tag in TAGS and isinstance(tag.value, bytes), '不支持的typed-array标签或载荷')
        values = array(TAGS[tag.tag])
        require(len(tag.value) % values.itemsize == 0, 'typed-array字节长度错误')
        values.frombytes(tag.value)
        if sys.byteorder != 'little' and values.itemsize > 1:
            values.byteswap()
        check_deadline(deadline)
        return values

    stream = io.BytesIO(data)
    try:
        result = cbor2.CBORDecoder(stream, tag_hook=typed_array).decode()
    except cbor2.CBORDecodeError as error:
        raise ValueError('CBOR正文无效或不完整') from error
    require(stream.tell() == len(data), 'CBOR正文存在尾随字节')
    require(isinstance(result, dict) and result.get('format') == 'acoustic_cbor_v1', '声学CBOR格式标识错误')
    require(result.get('runType') in MODES, '声学CBOR模式错误')
    parts = result.get('parts')
    require(isinstance(parts, dict) and bool(parts) and set(parts).issubset(KINDS), '声学结果集合无效')
    for name, part in parts.items():
        check_deadline(deadline)
        require(isinstance(part, dict) and part.get('status') in ('available', 'not_computed', 'not_retained'), '声学结果状态错误')
        if part['status'] != 'available':
            require(set(part) == {'status'}, '不可用结果不得携带伪造数据')
            continue
        if name in ('tl', 'broadband_intensity', 'source_fields', 'array_field'):
            rank = {'tl': 2, 'broadband_intensity': 2, 'source_fields': 5, 'array_field': 3}[name]
            shape = _shape(part, rank, 'd' if name == 'tl' else 'f')
            if name in ('source_fields', 'array_field'):
                require(shape[-1] == 2 and type(part.get('phaseAvailable')) is bool, '复数结果实虚维或相位事实错误')
            if name == 'tl':
                require(all(math.isfinite(value) for value in part['values']), 'TL含非有限数值')
        elif name == 'coordinates':
            for axis in COORDINATES:
                values = numeric(part.get(axis), 'd')
                require(all(math.isfinite(value) for value in values), '实际坐标含非有限数值')
            require(len(part['frequencies']) == len(part['weights']), '频率与权重长度不一致')
        elif name in ('rays', 'eigen_rays'):
            descriptors = _blocks(part.get('descriptorBlocks'))
            points = _blocks(part.get('pointBlocks'))
            require(_ends(part, points) == descriptors, '声线描述符与轨迹终点数量不同')
            if name == 'rays':
                sources = part.get('sourceCount')
                require(type(sources) is int and sources > 0, '实际声源数量错误')
                for block in part['descriptorBlocks']:
                    numeric(block.get('sourceIndex'), 'i')
                    numeric(block.get('angleIndex'), 'i')
                    numeric(block.get('launchAngleDeg'), 'd')
                    require(all(0 <= source < sources for source in block['sourceIndex']), '声线来源索引错误')
            else:
                require('sourceCount' not in part, '本征声线不能伪造来源关联')
                for block in part['descriptorBlocks']:
                    numeric(block.get('launchAngleDeg'), 'd')
        else:
            count = _blocks(part.get('blocks'))
            groups = _ends(part, count)
            if name == 'arrivals':
                shape = part.get('shape')
                require(isinstance(shape, list) and len(shape) == 3 and all(type(x) is int and x > 0 for x in shape), '到达shape错误')
                require(math.prod(shape) == groups, '到达接收网格与分组数量不同')
    check_deadline(deadline)
    return result


def tl_field(result):
    part = result['parts'].get('tl')
    require(part is not None and part['status'] == 'available', '结果必须包含可用TL场')
    return {'NRz': part['shape'][0], 'NRr': part['shape'][1], 'TLout': part['values']}


def summarize(result):
    parts = []
    for name, part in result['parts'].items():
        summary = {'name': name, 'status': part['status'], 'count': 0}
        if part['status'] == 'available':
            if name in ('tl', 'broadband_intensity'):
                summary['count'] = len(part['values'])
            elif name in ('source_fields', 'array_field'):
                summary['count'] = len(part['values']) // 2
            elif name == 'coordinates':
                summary['count'] = sum(len(part[axis]) for axis in COORDINATES)
            elif name in ('rays', 'eigen_rays'):
                summary['count'] = record_count(part['pointBlocks'])
            else:
                summary['count'] = record_count(part['blocks'])
            if 'shape' in part:
                summary['shape'] = part['shape']
        parts.append(summary)
    return {'format': result['format'], 'runType': result['runType'], 'parts': parts}


MODES = {name: index + 1 for index, name in enumerate((
    "Coherent", "Incoherent", "SemiCoherent", "CoherentReverb", "IncoherentReverb",
    "SemiCoherentReverb", "Ray", "LightRay", "ReverbRay", "HfmReverb", "Arrivals",
    "EigenRay", "EigenArrivals"))}
ALIASES = {"LightweightRay": "LightRay", "HFMReverb": "HfmReverb",
           "EigenRayArrivals": "EigenArrivals", "ArrivalsEigenRay": "EigenArrivals"}


def supported_parts(physical):
    """示例完整消费者显式选择模式支持的产物，不追加隐式求解。"""
    mode = ALIASES.get(physical.get("RunType", "Coherent"), physical.get("RunType", "Coherent"))
    if mode in MODES and MODES[mode] <= 6:
        wide = isinstance(physical.get("freq"), list) and len(physical["freq"]) > 1
        parts = ["broadband_intensity" if wide else "tl", "source_fields", "array_field", "array_weights"]
        if not wide:
            parts.append("collisions")
        if mode.endswith("Reverb"):
            parts.append("events")
    else:
        parts = {"Ray": ["rays"], "LightRay": ["rays"], "ReverbRay": ["rays", "events"],
                 "HfmReverb": ["rays", "events"], "Arrivals": ["arrivals"],
                 "EigenRay": ["eigen_rays"], "EigenArrivals": ["arrivals", "eigen_rays"]}.get(mode)
        if parts is None:
            raise ValueError("声学运行模式无效")
    return parts + ["coordinates"]
