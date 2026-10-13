#!/usr/bin/env python3
"""只提取原 JsonPro 的三个完整函数；不改写其解析、默认及异常处理。"""
import argparse
import hashlib
import json
from pathlib import Path


def extract(source, name):
    start = source.index("size_t " + name + "(")
    opening = source.index("{", start)
    depth, end = 1, opening + 1
    # 冻结来源的这三个函数没有字符串/注释中的花括号。
    while depth:
        if source[end] == "{":
            depth += 1
        elif source[end] == "}":
            depth -= 1
        end += 1
    return source[start:end], source.count("\n", 0, start) + 1


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--global-dir", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    manifest = json.loads(Path(__file__).with_name("SourceManifest.json").read_text())
    for entry in manifest["sources"]:
        path = args.global_dir / entry["path"]
        if hashlib.sha256(path.read_bytes()).hexdigest() != entry["sha256"]:
            raise ValueError(f"原来源摘要变化：{path}")
    path = args.global_dir / "1/1_libs/commuCommon/JsonPro.cpp"
    source = path.read_text()
    content = '#include "InterFace.h"\n#include <sstream>\n#include <boost/property_tree/json_parser.hpp>\n'
    sections = []
    for name in ("json2input_pAPData", "json2input_acoustics_scjsexe", "json2input_obsSound"):
        body, line = extract(source, name)
        content += f'\n#line {line} "{path}"\n{body}\n'
        sections.append({"name": name, "source": str(path), "line": line,
                         "bodySha256": hashlib.sha256(body.encode()).hexdigest()})
    args.output.write_text(content)
    args.output.with_suffix(".json").write_text(json.dumps(sections, ensure_ascii=False, indent=2) + "\n")


if __name__ == "__main__":
    main()
