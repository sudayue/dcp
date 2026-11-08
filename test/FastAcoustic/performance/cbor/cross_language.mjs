/** 使用固定cbor-x公开解码API核对Event原型，不手写CBOR解析器。 */
import { readFileSync, writeFileSync, realpathSync } from 'node:fs';
import { execFileSync } from 'node:child_process';
import { createRequire } from 'node:module';
import { dirname, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';

const root = resolve(dirname(fileURLToPath(import.meta.url)), '../../../..');
const counts = [0, 31, 4095, 4096, 4097, 131072];
const numericTypes = { i32: Int32Array, u8: Uint8Array, f32: Float32Array, f64: Float64Array };
const widths = { i32: 4, u8: 1, f32: 4, f64: 8 };

function requireValue(condition, message) {
    if (!condition) throw new Error(message);
}

function rawNumber(view, type, offset) {
    if (type === 'i32') return view.getInt32(offset, true);
    if (type === 'u8') return view.getUint8(offset);
    if (type === 'f32') return view.getFloat32(offset, true);
    if (type === 'f64') return view.getFloat64(offset, true);
    throw new Error(`独立raw字段表含未知类型：${type}`);
}

function compareFixture(evidence, count, layout, decoder) {
    const raw = readFileSync(resolve(evidence, `reference-${count}.raw`));
    const encoded = readFileSync(resolve(evidence, `fixture-${count}.cbor`));
    const document = decoder.decode(encoded);
    requireValue(document.format === 'acoustic_cbor_v1', 'CBOR格式标识错误');
    requireValue(document.runType === 'CoherentReverb', 'CBOR模式错误');
    const part = document.parts.events;
    requireValue(part.status === 'available', 'Event状态错误');
    const view = new DataView(raw.buffer, raw.byteOffset, raw.byteLength);
    requireValue(raw.length >= 4, 'raw分组头截断');
    const groupCount = view.getUint32(0, true);
    const start = 4 + groupCount * 4;
    requireValue(raw.length >= start && raw.length - start === count * layout.size, 'raw记录数量错误');
    const ends = [];
    let previous = 0;
    for (let i = 0; i < groupCount; ++i) {
        const next = view.getUint32(4 + i * 4, true);
        requireValue(next >= previous, 'raw分组终点非单调');
        ends.push(next);
        previous = next;
    }
    requireValue(previous === count, 'raw最后终点错误');
    const decodedEnds = [];
    for (const chunk of part.groupEnds) {
        requireValue(chunk instanceof Uint32Array && chunk.length <= 4096, 'CBOR终点块类型或长度错误');
        for (const end of chunk) decodedEnds.push(end);
    }
    requireValue(decodedEnds.length === ends.length && decodedEnds.every((value, i) => value === ends[i]),
        '跨语言分组终点不一致');

    let compared = 0;
    let nanValues = 0;
    let negativeZeroValues = 0;
    let signedNegativeValues = 0;
    const names = layout.fields.map(([name]) => name).sort();
    for (let blockIndex = 0; blockIndex < part.blocks.length; ++blockIndex) {
        const block = part.blocks[blockIndex];
        const actualNames = Object.keys(block).sort();
        requireValue(actualNames.length === names.length && actualNames.every((name, i) => name === names[i]),
            `第${blockIndex}块列名不完整或有额外列`);
        const columns = layout.fields.map(([name, kind]) => {
            const column = block[name];
            requireValue(column instanceof numericTypes[kind], `列${name}的typed-array类型错误`);
            return column;
        });
        const size = columns[0].length;
        requireValue(size > 0 && size <= 4096 && columns.every(column => column.length === size),
            'CBOR记录块长度错误');
        for (let index = 0; index < size; ++index) {
            let offset = start + compared * layout.size;
            for (let fieldIndex = 0; fieldIndex < layout.fields.length; ++fieldIndex) {
                const [name, kind] = layout.fields[fieldIndex];
                const expected = rawNumber(view, kind, offset);
                const actual = columns[fieldIndex][index];
                requireValue(Object.is(actual, expected), `第${compared}条的${name}值不同`);
                if (Number.isNaN(expected)) ++nanValues;
                if (Object.is(expected, -0)) ++negativeZeroValues;
                if (kind === 'i32' && expected < 0) ++signedNegativeValues;
                offset += widths[kind];
            }
            ++compared;
        }
    }
    requireValue(compared === count, 'CBOR记录总数错误');
    requireValue(part.blocks.length === Math.ceil(count / 4096), 'CBOR记录块数量错误');
    let emptyGroups = 0;
    previous = 0;
    for (const end of ends) {
        if (end === previous) ++emptyGroups;
        previous = end;
    }
    return { records: compared, fields: layout.fields.length, blocks: part.blocks.length,
        groups: groupCount, empty_groups: emptyGroups, nan_values: nanValues,
        negative_zero_values: negativeZeroValues, signed_negative_values: signedNegativeValues,
        raw_bytes: raw.length, cbor_bytes: encoded.length };
}

function run() {
    const args = process.argv.slice(2);
    requireValue(args.length === 0 || args.length === 2 && args[0] === '--evidence-dir',
        '参数：可选 --evidence-dir <隔离证据目录>');
    const evidence = args.length ? resolve(args[1]) : resolve(root, 'build/verification/cbor-phase1-20261105');
    const dependencies = resolve(evidence, 'cross-language/node');
    const libraryRequire = createRequire(resolve(dependencies, 'package.json'));
    const metadata = libraryRequire('cbor-x/package.json');
    requireValue(metadata.version === '1.6.9', 'cbor-x版本必须为1.6.9');
    requireValue(libraryRequire.resolve('cbor-x').startsWith(realpathSync(dependencies) + '/'), 'cbor-x未从隔离目录载入');
    const cbor = libraryRequire('cbor-x');
    const decoder = new cbor.Decoder({ useRecords: false, mapsAsObjects: true, copyBuffers: false });
    const layout = JSON.parse(execFileSync('git', ['show', 'b89bf3d9:docs/dar1-layout.json'],
        { cwd: root, encoding: 'utf8' })).records.Event;
    requireValue(layout.fields.reduce((size, [, kind]) => size + widths[kind], 0) === layout.size,
        '独立raw字段表宽度不匹配');
    const report = { library: 'cbor-x', version: metadata.version, node: process.version,
        backend: '标准Node入口', native_string_acceleration: cbor.isNativeAccelerationEnabled ?? null,
        rfc8746_tags: { i32: 78, u8: 64, f32: 85, f64: 86 },
        cases: counts.map(count => compareFixture(evidence, count, layout, decoder)) };
    writeFileSync(resolve(evidence, 'cross-language/node-results.json'), JSON.stringify(report, null, 2) + '\n');
    console.log(JSON.stringify(report));
}

try {
    run();
} catch (error) {
    console.error(`跨语言Event核对失败：${error.message}`);
    process.exitCode = 1;
}
