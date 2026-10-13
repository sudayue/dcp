#!/usr/bin/env python3
"""通过冻结原 AcModelQuery 可执行程序逐值核对完整采样和原布局矩阵。"""

import argparse
import json
import math
import os
from pathlib import Path
import subprocess
import time

from GenerateData import finite_json, process_column, verify_identity, write_json


def decode(value):
    return float("nan") if value == "NaN" else value


def close(actual, expected):
    if not math.isclose(actual, expected, rel_tol=1e-13, abs_tol=1e-12):
        raise ValueError(f"数值不一致: {actual} != {expected}")


def read_expected(root, relative):
    frozen = json.loads((root / "expected" / (relative + ".json")).read_text())
    variables = {item["name"]: item for item in frozen["variables"]}
    return variables


def verify_case(root, case, query, positions):
    selected_file = Path(query["path"]).resolve()
    relative = str(selected_file.relative_to(root))
    expected = read_expected(root, relative)
    latitude_name = "lat" if query["source"] == 0 else "LAT"
    longitude_name = "lon" if query["source"] == 0 else "LON"
    for output, variable in [("latitudeAxis", latitude_name), ("longitudeAxis", longitude_name)]:
        if query[output] != expected[variable]["values"]:
            raise ValueError("原轴不一致: " + output)
    lat_axis, lon_axis = query["latitudeAxis"], query["longitudeAxis"]
    resolution_lat = (lat_axis[-1] - lat_axis[0]) / len(lat_axis)
    resolution_lon = (lon_axis[-1] - lon_axis[0]) / len(lon_axis)
    close(query["latitudeResolutionDeg"], resolution_lat)
    close(query["longitudeResolutionDeg"], resolution_lon)
    points, directions = query["pointCount"], query["directionCount"]
    if points < 2 or directions != len(case["directionsDeg"]):
        raise ValueError("原读取选择为空或方向数错误")
    if case.get("expectFallback"):
        if relative != case["expectFallback"] or query["source"] != 0:
            raise ValueError("区域部分越界没有整断面回退全球月度文件")
    elif selected_file != Path(case["file"]).resolve() or query["source"] != case["source"]:
        raise ValueError("有效区域被意外改换来源")
    if len(query["distanceKm"]) != points or len(positions["positions"]) != directions:
        raise ValueError("原距离/位置矩阵尺寸错误")
    for point, distance in enumerate(query["distanceKm"]):
        close(distance, query["queryDistanceKm"] / (points - 1) * point)
    is_sound = case["type"] == "sound"
    variable = "sp_array" if is_sound and query["source"] == 0 else "SVEL" if is_sound else {
        "bathy": "elevation", "sss": "SSS", "alpha": "ALPHA", "density": "SD"}[case["type"]]
    data = expected[variable]
    lat_count, lon_count = len(lat_axis), len(lon_axis)
    values_checked = 0
    variants = set()
    if is_sound:
        depth_name = "depth" if query["source"] == 0 else "DEPTH"
        if query["depthAxisM"] != expected[depth_name]["values"]:
            raise ValueError("原深度轴不一致")
    for direction in range(directions):
        if len(positions["positions"][direction]) != points:
            raise ValueError("原位置选择不足")
        for point in range(points):
            position = positions["positions"][direction][point]
            close(position["distanceKm"], query["distanceKm"][point])
            lat, lon = position["latitude"], position["longitude"]
            outside = lat <= math.floor(lat_axis[0]) or lat >= math.ceil(lat_axis[-1]) or lon < math.floor(lon_axis[0]) or lon > math.ceil(lon_axis[-1])
            lat_index = -1 if outside else min(int(math.floor(abs(lat - lat_axis[0]) / resolution_lat + 0.5)), lat_count - 1)
            lon_index = -1 if outside else min(int(math.floor(abs(lon - lon_axis[0]) / resolution_lon + 0.5)), lon_count - 1)
            if query["latitudeIndices"][direction][point] != lat_index or query["longitudeIndices"][direction][point] != lon_index:
                raise ValueError("原 round/clamp/floor/ceil 索引规则不一致")
            if outside:
                raise ValueError("本场景不应在最终来源保留越界列")
            variants.add(lon_index % 6)
            if is_sound:
                raw = [decode(data["values"][(depth * lat_count + lat_index) * lon_count + lon_index])
                       for depth in range(len(query["depthAxisM"]))]
                processed = process_column(raw, "OPENSOURCE" if query["source"] == 0 else "FIO", "legacy1")
                if query["rawDirectionPointDepth"][direction][point] != finite_json(raw):
                    raise ValueError("原索引读取 raw 声速矩阵不一致")
                if query["valuesDirectionPointDepth"][direction][point] != finite_json(processed["values"]):
                    raise ValueError("原缺测/尾部填补后声速矩阵不一致")
                if query["validDepthCounts"][direction][point] != processed["maxDepthCount"]:
                    raise ValueError("原首缺测深度索引不一致")
                values_checked += len(raw)
            else:
                raw = decode(data["values"][lat_index * lon_count + lon_index])
                processed = raw
                if case["type"] == "bathy":
                    processed = abs(raw) if raw <= -10 else 0
                if query["rawDirectionPoint"][direction][point] != finite_json(raw):
                    raise ValueError("原索引读取 raw 表面矩阵不一致")
                if query["valuesDirectionPoint"][direction][point] != finite_json(processed):
                    raise ValueError("原地形/材料处理后矩阵不一致")
                values_checked += 1
    return {"name": case["name"], "pointCount": points, "directionCount": directions,
            "actualFile": relative, "source": query["source"], "queryDistanceKm": query["queryDistanceKm"],
            "rawAndProcessedValueCount": values_checked, "longitudeModulo6Coverage": sorted(variants)}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--data-root", type=Path, required=True)
    parser.add_argument("--probe", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    root, output, probe = args.data_root.resolve(), args.output.resolve(), args.probe.resolve()
    output.mkdir(parents=True, exist_ok=False)
    manifest = json.loads((root / "Manifest.json").read_text())
    input_cases = json.loads((root / "ReaderCases.json").read_text())["cases"]
    cases = []
    for original in input_cases:
        case = dict(original)
        case.update({"type": "sound", "source": 0 if original["source"] == "OPENSOURCE" else 1,
                     "file": str(root / original["file"]), "directionsDeg": original["directions"]})
        cases.append(case)
    surfaces = [("bathy-gradient", "GEBCO_2022.nc", "bathy", 0),
                ("bathy-boundaries", "variants/GEBCO_boundaries.nc", "bathy", 0),
                ("sss-january", "SedimetData/SSS/99990199999999_GLOBAL_from101_HJ_SSS.nc", "sss", 1),
                ("alpha-1000-january", "SedimetData/SSA-Recalculate/99990199999999_GLOBAL_from101_HJ_SSA_freq1000.nc", "alpha", 1),
                ("density-fixed", "SedimetData/SD/20250730000000_GLOBAL_from101_HJ_SSD.nc", "density", 1),
                ("sss-december", "SedimetData/SSS/99991299999999_GLOBAL_from101_HJ_SSS.nc", "sss", 1),
                ("alpha-12800-december", "SedimetData/SSA-Recalculate/99991299999999_GLOBAL_from101_HJ_SSA_freq12800.nc", "alpha", 1),
                ("sss-nan", "variants/material_SSS_missing.nc", "sss", 1),
                ("alpha-nan", "variants/material_ALPHA_missing.nc", "alpha", 1),
                ("density-nan", "variants/material_SD_missing.nc", "density", 1)]
    for name, file, kind, source in surfaces:
        cases.append({"name": name, "file": str(root / file), "type": kind, "source": source,
                      "longitude": 120.5, "latitude": 20.5, "distanceKm": 6, "directionsDeg": [0, 90, 180, 270]})
    environment = os.environ.copy()
    environment["DCP_ORIGINAL_DATA_ROOT"] = str(root)
    result = {"selectedReader": manifest["selectedReader"], "probe": str(probe), "cases": [], "exitCode": 1}
    write_json(output / "Selection.json", cases)
    bathymetry_sampling = None
    try:
        for case in cases:
            if case["type"] in ("sss", "alpha", "density"):
                if bathymetry_sampling is None:
                    raise ValueError("材料读取必须先取得原地形完整采样")
                case["pointCount"] = bathymetry_sampling["pointCount"]
                case["distanceKm"] = bathymetry_sampling["queryDistanceKm"]
            case_file = output / (case["name"] + ".json")
            write_json(case_file, case)
            trace = output / (case["name"] + ".jsonl")
            environment["DCP_ORIGINAL_TRACE"] = str(trace)
            command = [str(probe), str(case_file)]
            start = time.monotonic()
            with (output / (case["name"] + ".log")).open("w") as stream:
                completed = subprocess.run(command, cwd=root, env=environment, stdout=stream, stderr=subprocess.STDOUT, check=False)
            command_result = {"command": command, "cwd": str(root), "exitCode": completed.returncode, "elapsedSeconds": time.monotonic() - start}
            write_json(output / (case["name"] + "-execution.json"), command_result)
            if completed.returncode:
                raise RuntimeError("原 reader 执行失败: " + case["name"])
            events = [json.loads(line) for line in trace.read_text().splitlines()]
            query, positions = [event for event in events if event["kind"] == "query"], [event for event in events if event["kind"] == "positions"]
            if len(query) != 1 or len(positions) != 1:
                raise ValueError("原 reader 未产生唯一非空查询和位置记录")
            result["cases"].append(verify_case(root, case, query[0], positions[0]))
            if case["name"] == "bathy-gradient":
                bathymetry_sampling = query[0]
        for frozen in manifest["generatedFiles"]:
            verify_identity(frozen["identity"])
        for frozen in manifest["realFilesReadOnly"]:
            verify_identity(frozen["identity"])
        result["exitCode"] = 0
    except Exception as error:
        result["error"] = str(error)
        raise
    finally:
        result["selectedCaseCount"] = len(cases)
        result["completedCaseCount"] = len(result["cases"])
        write_json(output / "Report.json", result)
    print(json.dumps(result, ensure_ascii=False))


if __name__ == "__main__":
    main()
