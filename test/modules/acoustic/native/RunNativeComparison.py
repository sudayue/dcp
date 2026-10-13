#!/usr/bin/env python3
"""用冻结原读取输出逐值验证原生会话；日常运行不依赖 Global 或旧 build 目录。"""

import argparse
import copy
import hashlib
import importlib.util
import json
from pathlib import Path
import subprocess
import time
import uuid


HERE = Path(__file__).resolve().parent
GENERATOR = HERE.parent / "reference/data/GenerateData.py"
QUANTITIES = {
    "sound": "sound_speed.m_per_s",
    "bathy": "water_depth.m",
    "sss": "bottom.sound_speed.m_per_s",
    "alpha": "bottom.attenuation.raw",
    "density": "bottom.density.g_per_cm3",
}


def sha256(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def write(path, value):
    path.write_text(json.dumps(value, ensure_ascii=False, indent=2, allow_nan=False) + "\n", encoding="utf-8")


def equal(actual, expected, name):
    """浮点数严格比较；NaN 只接受原明确字符串，不把 null/缺字段当作缺测。"""
    if isinstance(expected, list):
        if not isinstance(actual, list) or len(actual) != len(expected):
            raise ValueError(f"{name} 长度不一致")
        for index, (value, reference) in enumerate(zip(actual, expected)):
            equal(value, reference, f"{name}[{index}]")
    elif isinstance(expected, (int, float)) and not isinstance(expected, bool):
        if isinstance(actual, bool) or not isinstance(actual, (int, float)) or actual != expected:
            raise ValueError(f"{name} 数值不一致：{actual!r} != {expected!r}")
    elif type(actual) is not type(expected) or actual != expected:
        raise ValueError(f"{name} 不一致：{actual!r} != {expected!r}")


def verify(case, actual, data, negative_data=None):
    query, kind = case["query"], case["input"]["type"]
    source_root = negative_data if case["input"].get("shiftMaterialLatitude") else data
    selected = str(Path(actual["sourcePath"]).resolve().relative_to(source_root))
    equal(selected, query["path"], "实际来源")
    equal(actual["sourceQuantity"], QUANTITIES[kind], "来源物理量")
    equal(actual["regional"], query["source"] == 1, "实际布局")
    equal(actual["latitudeAxis"], query["latitudeAxis"], "纬度轴")
    equal(actual["longitudeAxis"], query["longitudeAxis"], "经度轴")
    equal(actual["depth"], query["depthAxisM"], "深度轴")
    if actual["planningSize"] <= 0 or not actual["verifiedSources"]:
        raise ValueError("规划计费或文件复核未完成")
    sources = actual["sources"]
    if len(sources) != 5 or {item["quantity"] for item in sources} != set(QUANTITIES.values()):
        raise ValueError("实际五来源不完整")
    for item in sources + actual["frozenSources"]:
        if not item["fingerprint"] or not Path(item["path"]).is_file():
            raise ValueError("实际新资源缺少文件身份")
    if case["input"].get("expectFallback"):
        frozen = {str(Path(item["path"]).resolve().relative_to(data)) for item in actual["frozenSources"]}
        if case["input"]["file"] not in frozen or query["path"] not in frozen:
            raise ValueError("整工况回退未冻结区域及全球选择资源")
    sections = actual["sections"]
    if len(sections) != query["directionCount"] or len(sections) == 0:
        raise ValueError("方位选择不完整")
    # 原 CalTL 在 km 标注步长上先乘点索引，再转换为米；禁止以 Geo 实际距离替代。
    label_step = query["latitudeResolutionDeg"] * 60 * 1.852
    labels = [label_step * index * 1000 for index in range(query["pointCount"])]
    raw_key = "rawDirectionPointDepth" if kind == "sound" else "rawDirectionPoint"
    processed_key = "valuesDirectionPointDepth" if kind == "sound" else "valuesDirectionPoint"
    for direction, section in enumerate(sections):
        equal(section["labelRange"], labels, f"方向{direction}物理标注轴")
        equal(section["fieldRange"], labels, f"方向{direction}字段标注轴")
        equal(section["geographicRange"], [value * 1000 for value in query["distanceKm"]], f"方向{direction}Geo距离轴")
        equal(section["geographicDistance"], query["queryDistanceKm"] * 1000, f"方向{direction}Geo总距离")
        equal(section["longitudeIndices"], query["longitudeIndices"][direction], f"方向{direction}经度索引")
        equal(section["latitudeIndices"], query["latitudeIndices"][direction], f"方向{direction}纬度索引")
        equal(section["longitude"], [item["longitude"] for item in case["positions"][direction]], f"方向{direction}经度位置")
        equal(section["latitude"], [item["latitude"] for item in case["positions"][direction]], f"方向{direction}纬度位置")
        equal(section["raw"], query[raw_key][direction], f"方向{direction}原值")
        equal(section["processed"], query[processed_key][direction], f"方向{direction}处理值")
        if kind == "sound":
            equal(section["depth"], query["depthAxisM"], f"方向{direction}声速深度轴")
            equal(section["validSoundDepthCounts"], query["validDepthCounts"][direction], f"方向{direction}首缺测索引")
    count = query["directionCount"] * query["pointCount"]
    if kind == "sound":
        count *= len(query["depthAxisM"])
    return {"name": case["input"]["name"], "directionCount": len(sections), "pointCount": query["pointCount"],
            "rawValueCount": count, "processedValueCount": count, "sourceFile": selected}


def check_rejections(case, actual, data):
    """以刚通过的真实消费者输出做故障注入，证明一格、一点、来源和 null 不能被吞。"""
    mutations = []
    changed = copy.deepcopy(actual)
    changed["sections"][0]["raw"][0][0] += 1
    mutations.append(("one-raw-cell", changed))
    changed = copy.deepcopy(actual)
    changed["sections"][0]["latitude"][0] += 1
    mutations.append(("one-position", changed))
    changed = copy.deepcopy(actual)
    changed["sourcePath"] = str(data / "sp_2.nc")
    mutations.append(("wrong-source", changed))
    changed = copy.deepcopy(actual)
    changed["sections"][0]["processed"][0][0] = None
    mutations.append(("null-is-not-value", changed))
    for name, changed in mutations:
        try:
            verify(case, changed, data)
        except (ValueError, KeyError):
            continue
        raise ValueError("检查器错误接受故障注入：" + name)
    return [name for name, _ in mutations]


def check_nan_rejection(case, actual, data):
    changed = copy.deepcopy(actual)
    for section in changed["sections"]:
        for point, value in enumerate(section["processed"]):
            if value == "NaN":
                section["processed"][point] = None
                try:
                    verify(case, changed, data)
                except ValueError:
                    return "null-is-not-material-nan"
                raise ValueError("检查器错误接受材料 NaN 被 null 替换")
    raise ValueError("材料缺测场景未保留原 NaN")


def netcdf_library(executable):
    completed = subprocess.run(["ldd", str(executable)], check=True, text=True, capture_output=True)
    libraries = []
    for line in completed.stdout.splitlines():
        if line.strip().startswith("libnetcdf.so") and "=>" in line:
            libraries.append(Path(line.split("=>", 1)[1].strip().split()[0]).resolve(strict=True))
    if len(libraries) != 1:
        raise ValueError("消费者未链接唯一 NetCDF 动态库")
    return libraries[0]


def generate(data, executable):
    spec = importlib.util.spec_from_file_location("frozen_gradient_generator", GENERATOR)
    generator = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(generator)
    data.mkdir()
    library = netcdf_library(executable)
    netcdf = generator.Netcdf(library)
    files = generator.generate(netcdf, data)
    write(data / "Manifest.json", {"generatorSha256": sha256(GENERATOR), "generatedFiles": files,
                                  "netcdfLibrary": str(library), "netcdfVersion": netcdf.version})
    if len(files) != 202:
        raise ValueError("完整梯度数据选择数量变化")
    return files


def negative_materials(data, destination, library):
    """复制三个原 float 材料，唯一数值适配为 LAT 轴减 2 度，不修改数据根。"""
    spec = importlib.util.spec_from_file_location("negative_gradient_generator", GENERATOR)
    generator = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(generator)
    netcdf = generator.Netcdf(library)
    destination.mkdir()
    for source in data.glob("sp_*.nc"):
        (destination / source.name).symlink_to(source)
    sources = [
        ("SedimetData/SSS/99990199999999_GLOBAL_from101_HJ_SSS.nc", "SSS"),
        ("SedimetData/SSA-Recalculate/99990199999999_GLOBAL_from101_HJ_SSA_freq1000.nc", "ALPHA"),
        ("SedimetData/SD/20250730000000_GLOBAL_from101_HJ_SSD.nc", "SD"),
    ]
    records = []
    for relative, name in sources:
        original = netcdf.inspect(data / relative, full_values=True)
        variables = {item["name"]: item for item in original["variables"]}
        axes = [("LAT", [value - 2.0 for value in variables["LAT"]["values"]], "degrees_north"),
                ("LON", variables["LON"]["values"], "degrees_east")]
        variable = variables[name]
        target = destination / relative
        netcdf.create(target, axes, name, 5, variable["values"], variable["attributes"]["units"]["values"],
                      "original float values; LAT axis minus 2 degrees for negative-index coverage")
        frozen = netcdf.inspect(target, full_values=True)
        actual = {item["name"]: item for item in frozen["variables"]}
        equal(actual[name]["values"], variable["values"], "负索引材料原值")
        equal(actual["LAT"]["values"], axes[0][1], "负索引材料纬度轴")
        records.append({"path": relative, "sourceSha256": sha256(data / relative), "sha256": sha256(target),
                        "latitudeShift": -2.0, "valueCount": len(variable["values"])})
    write(destination / "Manifest.json", {"files": records, "generatorSha256": sha256(GENERATOR)})
    return records


def request(case, data, directory, negative_data=None):
    original = case["input"]
    kind = original["type"]
    sound = data / "sp_1.nc"
    bathymetry = data / "GEBCO_2022.nc"
    regional = False
    month = 12 if "december" in original["name"] else 1
    frequency = 12800 if "12800" in original["name"] else 1000
    if kind == "sound":
        sound = data / original["file"]
        regional = original["source"] == 1
    elif kind == "bathy":
        bathymetry = data / original["file"]
    resources = data
    if original.get("shiftMaterialLatitude"):
        resources = negative_data
    elif kind in ("sss", "alpha", "density") and "nan" in original["name"]:
        resources = directory / "resources"
        resources.mkdir()
        for source in data.glob("sp_*.nc"):
            (resources / source.name).symlink_to(source)
        relative = {
            "sss": "SedimetData/SSS/99990199999999_GLOBAL_from101_HJ_SSS.nc",
            "alpha": "SedimetData/SSA-Recalculate/99990199999999_GLOBAL_from101_HJ_SSA_freq1000.nc",
            "density": "SedimetData/SD/20250730000000_GLOBAL_from101_HJ_SSD.nc",
        }
        for material in ("sss", "alpha", "density"):
            target = resources / relative[material]
            target.parent.mkdir(parents=True, exist_ok=True)
            source = data / (original["file"] if material == kind else relative[material])
            target.symlink_to(source)
    return {"type": kind, "request": {"soundPath": str(sound), "bathymetryPath": str(bathymetry),
            "resourceRoot": str(resources), "regional": regional, "longitude": original["longitude"],
            "latitude": original["latitude"], "queryRange": original["distanceKm"] * 1000,
            "bearings": original["directionsDeg"], "frequency": frequency, "calendarMonth": month}}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--executable", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--data-root", type=Path)
    args = parser.parse_args()
    executable = args.executable.resolve(strict=True)
    args.output.mkdir(parents=True, exist_ok=True)
    output = args.output.resolve() / ("run-" + uuid.uuid4().hex)
    output.mkdir()
    expected_path = HERE / "ExpectedCases.json"
    manifest = json.loads((HERE / "SourceManifest.json").read_text())
    result = {"command": [str(executable)], "output": str(output), "cases": [], "exitCode": 1}
    started = time.monotonic()
    try:
        if sha256(expected_path) != manifest["expectedSha256"] or sha256(GENERATOR) != manifest["generatorSha256"]:
            raise ValueError("冻结 oracle 或梯度生成器身份变化")
        cases = json.loads(expected_path.read_text())["cases"]
        if len(cases) != 15 or len({case["input"]["name"] for case in cases}) != 15:
            raise ValueError("冻结选择必须恰好为15个不同场景")
        data = args.data_root.resolve(strict=True) if args.data_root else output / "data"
        if not args.data_root:
            files = generate(data, executable)
            result["generatedFileCount"] = len(files)
        result["dataRoot"] = str(data)
        negative_path = HERE / "ExpectedNegativeMaterialCases.json"
        if sha256(negative_path) != manifest["negativeExpectedSha256"]:
            raise ValueError("冻结负索引 oracle 身份变化")
        negative_cases = json.loads(negative_path.read_text())["cases"]
        if len(negative_cases) != 3 or {case["input"]["type"] for case in negative_cases} != {"sss", "alpha", "density"}:
            raise ValueError("负索引材料选择必须恰好覆盖三种原材料")
        cases.extend(negative_cases)
        negative_data = output / "negative-data"
        result["negativeMaterialFiles"] = negative_materials(data, negative_data, netcdf_library(executable))
        result["sourceManifestSha256"] = sha256(HERE / "SourceManifest.json")
        result["executableSha256"] = sha256(executable)
        for case in cases:
            name = case["input"]["name"]
            directory = output / name
            directory.mkdir()
            input_path = directory / "request.json"
            write(input_path, request(case, data, directory, negative_data))
            command = [str(executable), str(input_path)]
            run_started = time.monotonic()
            completed = subprocess.run(command, text=True, capture_output=True, check=False)
            (directory / "stdout.json").write_text(completed.stdout)
            (directory / "stderr.log").write_text(completed.stderr)
            write(directory / "execution.json", {"command": command, "exitCode": completed.returncode,
                  "elapsedSeconds": time.monotonic() - run_started})
            if completed.returncode:
                raise ValueError("实际消费者失败：" + name + ": " + completed.stderr.strip())
            actual = json.loads(completed.stdout)
            result["cases"].append(verify(case, actual, data, negative_data))
            if name == "global-gradient":
                result["checkerRejections"] = check_rejections(case, actual, data)
            if name == "sss-nan":
                result["checkerRejections"].append(check_nan_rejection(case, actual, data))
        if len(result["cases"]) != 18:
            raise ValueError("实际消费者选择不完整")
        result["exitCode"] = 0
    except Exception as error:
        result["error"] = str(error)
        raise
    finally:
        result["selectedCaseCount"] = 18
        result["completedCaseCount"] = len(result["cases"])
        result["elapsedSeconds"] = time.monotonic() - started
        write(output / "Report.json", result)
        print(json.dumps({"report": str(output / "Report.json"), "exitCode": result["exitCode"],
                          "completedCaseCount": result["completedCaseCount"]}, ensure_ascii=False))


if __name__ == "__main__":
    main()
