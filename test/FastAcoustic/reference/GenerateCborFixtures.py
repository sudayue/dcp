"""将封存raw科学夹具转换为独立CBOR参考；仅测试使用，不参与生产识别。"""
from array import array
from pathlib import Path
import hashlib
import json
import subprocess
import sys
import types

import cbor2

ROOT = Path(__file__).resolve().parents[3]
BASELINE = 'b89bf3d9'
source = subprocess.check_output(['git', 'show', BASELINE + ':examples/FastAcoustic/AcousticResult.py'], cwd=ROOT, text=True)
legacy = types.ModuleType('frozen_raw_fixture_reader')
exec(compile(source, 'frozen_raw_fixture_reader', 'exec'), legacy.__dict__)
LAYOUT = json.loads(subprocess.check_output(
    ['git', 'show', BASELINE + ':docs/dar1-layout.json'], cwd=ROOT, text=True))['records']
TYPES = {'i32': ('i', 78), 'u32': ('I', 70), 'u8': ('B', 64), 'f32': ('f', 85), 'f64': ('d', 86)}


def typed(values, kind):
    code, tag = TYPES[kind]
    data = array(code, values)
    if sys.byteorder != 'little':
        data.byteswap()
    return cbor2.CBORTag(tag, data.tobytes())


def chunks(values, kind):
    return [typed(values[i:i+4096], kind) for i in range(0, len(values), 4096)]


def records(rows, layout):
    rows = list(rows)
    return [{name: typed([row[name] for row in rows[start:start+4096]], kind)
             for name, kind in LAYOUT[layout]['fields']}
            for start in range(0, len(rows), 4096)]


def convert(decoded):
    context = decoded['context']
    result = {'format': 'acoustic_cbor_v1', 'runType': context['modeName'], 'parts': {}}
    kinds = {value: key for key, value in legacy.KINDS.items()}
    states = ['available', 'not_computed', 'not_retained']
    depth, width = context['depthCount'], context['rangeCount']
    coherent = context['modeName'] in ('Coherent', 'CoherentReverb')
    for old in decoded['parts']:
        name = kinds[old['kind']]
        part = {'status': states[old['status']]}
        result['parts'][name] = part
        if old['status']:
            continue
        if name in ('tl', 'broadband_intensity', 'source_fields', 'array_field'):
            part['shape'] = [depth, width]
            if name == 'source_fields':
                part['shape'] = [old['frequencyCount'], old['sourceCount'], depth, width, 2]
            elif name == 'array_field':
                part['shape'].append(2)
            part['values'] = typed(old['values'], 'f64' if name == 'tl' else 'f32')
            if name in ('source_fields', 'array_field'):
                part['phaseAvailable'] = coherent and (name == 'source_fields' or context['frequencyCount'] == 1)
        elif name == 'coordinates':
            part.update({key: typed(value, 'f64') for key, value in old['coordinates'].items()})
        elif name in ('rays', 'eigen_rays'):
            if name == 'rays':
                part['sourceCount'] = old['sourceCount']
                part['descriptorBlocks'] = records(old['descriptors'], 'RayDescriptor')
            else:
                angles = old['launchAngles']
                part['descriptorBlocks'] = [{'launchAngleDeg': typed(angles[i:i+4096], 'f64')}
                                            for i in range(0, len(angles), 4096)]
            part['pointBlocks'] = records(old['records'], 'RayPoint')
            part['groupEnds'] = chunks(old['offsets'][1:], 'u32')
        elif name == 'array_weights':
            flattened = []
            ends = []
            for frequency in old['frequencies']:
                flattened.extend(frequency)
                ends.append(len(flattened))
            part['blocks'] = records(flattened, 'ArrayWeight')
            part['groupEnds'] = chunks(ends, 'u32')
        else:
            record = {'events': 'Event', 'arrivals': 'Arrival', 'collisions': 'Collision'}[name]
            part['blocks'] = records(old['records'], record)
            part['groupEnds'] = chunks(old['offsets'][1:], 'u32')
            if name == 'arrivals':
                part['shape'] = [old['sourceCount'], depth, width]
    return result


def main():
    target = ROOT / 'test/FastAcoustic/reference/cbor'
    target.mkdir(exist_ok=True)
    manifest = {'baseline': BASELINE, 'encoder': 'cbor2==5.6.5', 'files': {}}
    for path in sorted((ROOT / 'test/FastAcoustic/reference/compact').glob('*.bin')):
        request = json.loads(path.with_suffix('.request.json').read_text())
        document = convert(legacy.decode_result(path.read_bytes(), request))
        encoded = cbor2.dumps(document)
        destination = target / (path.stem + '.cbor')
        destination.write_bytes(encoded)
        manifest['files'][destination.name] = hashlib.sha256(encoded).hexdigest()
    (target / 'Manifest.json').write_text(json.dumps(manifest, indent=2) + '\n')
    print('独立CBOR夹具：', len(manifest['files']))


if __name__ == '__main__':
    main()
