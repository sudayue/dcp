"""仅从冻结raw测试表生成科学回填/种子；不生成或维护CBOR编码器。"""
from pathlib import Path
import json
import subprocess

ROOT = Path(__file__).resolve().parents[4]


def generate(destination):
    layout = json.loads(subprocess.check_output(
        ['git', 'show', 'b89bf3d9:docs/dar1-layout.json'], cwd=ROOT, text=True))['records']['Event']
    types = {'i32': 'std::int32_t', 'u8': 'std::uint8_t', 'f32': 'float', 'f64': 'double'}
    widths = {'i32': 4, 'u8': 1, 'f32': 4, 'f64': 8}
    fields = layout['fields']
    out = ['struct EventRow {']
    out += [f'    {types[kind]} {name};' for name, kind in fields]
    out += ['};', f'constexpr std::size_t kColumnCount = {len(fields)};',
            'inline EventRow RawRow(std::string_view bytes, std::size_t i) {',
            '    EventRow row;', f'    const auto base = i * {layout["size"]};']
    offset = 0
    for name, kind in fields:
        out += [f'    row.{name} = Load<{types[kind]}>(bytes, base + {offset});']
        offset += widths[kind]
    out += ['    return row;', '}',
            'inline EventRow ColumnRow(const std::array<std::string_view, kColumnCount>& columns, std::size_t i) {',
            '    EventRow row;']
    for index, (name, kind) in enumerate(fields):
        out += [f'    row.{name} = Load<{types[kind]}>(columns[{index}], i * sizeof({types[kind]}));']
    out += ['    return row;', '}', 'inline bool EqualRows(const EventRow& a, const EventRow& b) {',
            '    return ' + ' &&\n        '.join(f'Same(a.{name}, b.{name})' for name, kind in fields) + ';', '}']
    out += ['inline void SeedEvent(ReverbRayEvent& event, std::size_t i) {']
    for index, (name, kind) in enumerate(fields):
        if name in ['boundaryMediumValid', 'source', 'boundaryType']:
            continue
        if kind == 'f64':
            expression = f'static_cast<double>(i % 10007) * .03125 - {index}.0'
        else:
            expression = f'static_cast<{types[kind]}>(i % 23)'
        out += [f'    event.{name} = {expression};']
    out += ["    event.boundaryType = i % 2 ? 'S' : 'B';", '    event.source = ReverbEventSource::MODE_TL;',
            '    if (i % 71 == 0) event.ampBefore = -0.0;',
            '    if (i % 97 == 0) event.rayQ2 = std::numeric_limits<double>::quiet_NaN();', '}']
    destination.write_text('\n'.join(out) + '\n')


if __name__ == '__main__':
    import sys
    generate(Path(sys.argv[1]))
