#!/usr/bin/env python3
"""只读复制完整原声学候选闭包；每项执行适配及变换前后摘要均留证。"""

import argparse
import hashlib
import json
from pathlib import Path
import subprocess

ROOT = Path(__file__).resolve().parent
WRAPPER = ["ncException", "ncFile", "ncShort", "ncVarAtt", "ncUint", "ncVar", "ncGroup", "ncUbyte",
           "ncUshort", "ncGroupAtt", "ncType", "ncVlenType", "ncString", "ncAtt", "ncDouble",
           "ncCompoundType", "ncInt64", "ncChar", "ncEnumType", "ncFloat", "ncCheck", "ncUint64",
           "ncOpaqueType", "ncInt", "ncByte", "ncDim"]
NC = ["NcCommon", "QuerySpace", "NcMetadataCache", "NcDataReader", "NcQueryInternal", "SedimentTypeTrans"]
ENGINE = ["util/util", "module/bhc_interface", "module/json_in_out", "algorithm/pchipMod",
          "algorithm/influence", "algorithm/AttenMod", "algorithm/bisection_arrivals", "algorithm/trace",
          "algorithm/run", "algorithm/arr", "algorithm/splinec", "algorithm/step", "algorithm/boundry",
          "algorithm/sspMod", "algorithm/tx_vertical_array"]


def digest(data):
    return hashlib.sha256(data).hexdigest()


def prepare(global_dir, output, baseline, resume=False):
    global_dir, output = global_dir.resolve(), output.resolve()
    if output == global_dir or global_dir in output.parents or output in global_dir.parents:
        raise ValueError("参考输出目录不能覆盖原 Global")
    output.mkdir(parents=True, exist_ok=resume)
    previous = output / "SourceManifest.json"
    if previous.exists():
        index = 1
        while (output / f"SourceManifest.previous-{index}.json").exists():
            index += 1
        (output / f"SourceManifest.previous-{index}.json").write_bytes(previous.read_bytes())
    source = output / "source"
    if baseline == "legacy":
        main = "1/3_basicService/1_acoustic/ScjsExeNew/ScjsExeNew.cpp"
        model = "1/2_dependencies/models/fastAfModel"
        files = "1/3_basicService/1_acoustic"
    else:
        main = "acoustic/ScjsExeNew/ScjsExeNew.cpp"
        model = "models/fastAfModel"
        files = "acoustic"
    compiled = [main, f"{files}/ScjsResIO.cpp", "1/1_libs/commuCommon/JsonPro.cpp",
                "1/1_libs/calCommon/Cal.cpp", "1/1_libs/calCommon/Geo.cpp", "1/1_libs/calCommon/CalDepthNum.cpp",
                f"{model}/CalTLFast.cpp"]
    compiled += [f"1/1_libs/ncCommon/{name}.cpp" for name in NC]
    compiled += [f"1/2_dependencies/nc/Common_NC/src/{name}.cpp" for name in WRAPPER]
    compiled += [f"{model}/src/{name}.cpp" for name in ENGINE]
    headers = ["1/0_include", "1/1_libs/calCommon", "1/1_libs/commuCommon", "1/1_libs/ncCommon",
               "1/2_dependencies/nc/Common_NC/Include", f"{model}/include", f"{model}/src",
               "1/1_libs/acousticFields"]
    paths = set(compiled)
    for directory in headers:
        for path in (global_dir / directory).rglob("*"):
            if path.is_file() and path.suffix in (".h", ".hpp"):
                paths.add(path.relative_to(global_dir).as_posix())
    for directory in (model, files):
        for path in (global_dir / directory).glob("*.h"):
            paths.add(path.relative_to(global_dir).as_posix())
    records, adaptations, staged = [], [], {}
    for relative in sorted(paths):
        original = (global_dir / relative).read_bytes()
        target = source / relative
        target.parent.mkdir(parents=True, exist_ok=True)
        staged[relative] = original
        records.append({"path": relative, "sha256": digest(original), "bytes": len(original),
                        "compiled": relative in compiled})

    def change(relative, before, after, reason, count=1):
        content = staged[relative].decode().replace("\r\n", "\n")
        found = content.count(before)
        if found != count:
            raise ValueError(f"执行适配锚点数量变化：{relative}，需要 {count}，实际 {found}")
        staged[relative] = content.replace(before, after).encode()
        adaptations.append({"path": relative, "reason": reason, "occurrences": count,
                            "before": before, "after": after})

    change(main, '#include "ScjsResIO.h"', '#include "ScjsResIO.h"\n#include "OriginalTrace.h"',
           "旁路记录解析参数和实际角色结果，不替换计算")
    change(main, '"/root/resources/tmpTaskResults/ScjsExeNew/"', 'OriginalOutputRoot()',
           "仅重定位原结果根，保留 taskId 和文件名正文")
    change(main, '    // 输入参数\n', '    RecordParsed(param2, dataOrigionType, array_mode, array_angle, param3);\n    // 输入参数\n',
           "记录原 JsonPro 全组默认、观测和阵列输入")
    change(main, '            MinDepNum = get_minBZ_int(DepVec, L_Dirs);',
           '            RecordResult("RX", TL_EightDir_1, MinVal_EightDir_1, DistVec, DepVec, L_Dirs, L_Range);\n'
           '            RecordResult("TX", TL_EightDir_2, MinVal_EightDir_2, DistVec, DepVec, L_Dirs, L_Range);\n'
           '            MinDepNum = get_minBZ_int(DepVec, L_Dirs);', "旁路记录双角色原场，原平均与文件输出不变")
    change(main, '            int MinDepNum = get_minBZ_int(DepVec, L_Dirs);',
           '            RecordResult("single", TL_EightDir, MinVal_EightDir, DistVec, DepVec, L_Dirs, L_Range);\n'
           '            int MinDepNum = get_minBZ_int(DepVec, L_Dirs);', "旁路记录单角色原场")
    model_source = f"{model}/CalTLFast.cpp"
    change(model_source, '#include "CalTLFast.h"', '#include "CalTLFast.h"\n#include "OriginalTrace.h"',
           "旁路记录原读取返回数组、轴和位置索引")
    content = staged[model_source].decode()
    begin = content.index("void CalTLByFastModelByPtr_Param(")
    end = content.find("void CalTL", begin + 1)
    if end == -1:
        end = len(content)
    before, body, after = content[:begin], content[begin:end], content[end:]
    for query, values in (("Sound", "CxSoundData"), ("Bathy", "CxBathy"),
                          ("Bathy_ssp", "CxBathy_ssp"), ("Bathy_attn", "CxBathy_attn"), ("Bathy_rho", "CxBathy_rho")):
        anchor = f"pAcModelQuery{query}->m_AcModelQuery({values});"
        if body.count(anchor) != 1:
            raise ValueError(f"ByPtr 查询记录锚点变化：{query}")
        replacement = anchor + f"\n    RecordQuery(*pAcModelQuery{query}, {values});"
        body = body.replace(anchor, replacement)
        adaptations.append({"path": model_source, "reason": "旁路完整记录原读取结果", "occurrences": 1,
                            "before": anchor, "after": replacement})
    anchor = "size_t flagjson = SimpleJsonGenerator::generateJsonConfig(params, argv);"
    if body.count(anchor) != 1:
        raise ValueError("ByPtr 物理输入记录锚点变化")
    replacement = anchor + "\n            RecordPhysicalInput(argv);"
    body = body.replace(anchor, replacement)
    adaptations.append({"path": model_source, "reason": "旁路记录每次完整物理JSON，避免原双角色同名文件覆盖后丢首角色输入",
                        "occurrences": 1, "before": anchor, "after": replacement})
    staged[model_source] = (before + body + after).encode()
    count = staged[model_source].decode().count("boost::thread::hardware_concurrency()")
    change(model_source, "boost::thread::hardware_concurrency()", "OriginalThreadBudget()",
           "只覆盖执行线程预算；原内外线程分配与所有科学表达式不变", count=count)
    count = staged[model_source].decode().count("num_threads(outer_thread)")
    change(model_source, "num_threads(outer_thread)", "num_threads(std::min(outer_thread, int(OriginalThreadBudget())))",
           "执行适配：原外层方位并行数不超过指定预算；每方位表达式、角色顺序与合成顺序不变", count=count)
    for relative in (model_source, "1/1_libs/ncCommon/QuerySpace.cpp"):
        content = staged[relative].decode()
        for prefix, replacement in (("/root/resources/Data/", "OriginalDataRoot()"),
                                    ("/root/resources/algorithms/Acoustics_TLCal/", "OriginalConfigRoot()")):
            # 原路径与文件名前缀在同一字面量中；只改变根，不改变后缀。
            anchor = '"' + prefix
            count = content.count(anchor)
            if count:
                if '#include "OriginalTrace.h"' not in content:
                    content = '#include "OriginalTrace.h"\n' + content
                content = content.replace(anchor, replacement + ' + "')
                adaptations.append({"path": relative, "reason": "执行路径重定位，保留全部原文件选择规则",
                                    "occurrences": count, "before": anchor, "after": replacement + ' + "'})
        staged[relative] = content.encode()
    definitions = "1/0_include/globalDefine.h"
    for macro, suffix in (("SEDIMENT_NC_SSS_PATH", "SedimetData/SSS/"),
                          ("SEDIMENT_NC_SSA_PATH", "SedimetData/SSA-Recalculate/"),
                          ("SEDIMENT_NC_SSD_PATH", "SedimetData/SD/")):
        change(definitions, f'#define {macro} "/root/resources/Data/{suffix}"',
               f'#define {macro} (OriginalDataRoot() + "{suffix}").c_str()', "仅重定位三类原底质资源目录")
    change(f"{model}/AcousticHttpBridge.h", '#include "../../nlohmann/json.hpp"',
           '#include <nlohmann/json.hpp>', "隔离目录 JSON include 适配；HTTP 声学不编译、不调用")
    change("1/1_libs/calCommon/Cal.h", "#include <boost/timer.hpp>", "",
           "原 Cal 源及声明没有使用 timer；移除 Boost 1.90 已拒绝的无用旧头，不改变计算")
    for record in records:
        content = staged[record["path"]]
        target = source / record["path"]
        if not target.exists() or target.read_bytes() != content:
            target.write_bytes(content)
        record["adaptedSha256"] = digest(content)
    revision = subprocess.run(["git", "-C", str(global_dir), "rev-parse", "HEAD"],
                              capture_output=True, text=True, check=False)
    manifest = {"globalHead": revision.stdout.strip() if revision.returncode == 0 else None,
                "revisionProbe": {"exitCode": revision.returncode, "diagnostic": revision.stderr.strip()},
                "globalDirectory": str(global_dir), "baseline": baseline, "sources": records,
                "adaptations": adaptations, "reader": "1/1_libs/ncCommon", "main": main, "model": model,
                "compiledSources": compiled, "scope": "原解析、读取、物理JSON、本地FastAcoustic、合成和文件；无DCP实现"}
    (output / "SourceManifest.json").write_text(json.dumps(manifest, ensure_ascii=False, indent=2) + "\n")
    (output / "Sources.cmake").write_text('set(ORIGINAL_SOURCES\n' + ''.join(
        f'    "${{DCP_ORIGINAL_SOURCE}}/{p}"\n' for p in compiled) + ')\n'
        + f'set(ORIGINAL_MODEL "${{DCP_ORIGINAL_SOURCE}}/{model}")\n'
        + f'set(ORIGINAL_FILES "${{DCP_ORIGINAL_SOURCE}}/{files}")\n')
    print(f"原参考源已登记：{len(compiled)} 个编译源、{len(records)} 个源码/头、{len(adaptations)} 项适配", flush=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--global-dir", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True, help="尚不存在的隔离目录")
    parser.add_argument("--baseline", choices=("legacy", "current"), required=True)
    parser.add_argument("--resume", action="store_true", help="仅重新生成本工具的隔离副本，保留旧摘要与失败证据")
    args = parser.parse_args()
    prepare(args.global_dir, args.output, args.baseline, args.resume)
