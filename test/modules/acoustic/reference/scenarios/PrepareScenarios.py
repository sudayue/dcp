#!/usr/bin/env python3
"""在独立目录准备原完整驱动的分支输入和数据，不修改冻结来源。"""

import argparse
import copy
import ctypes as c
import importlib.util
import json
from pathlib import Path
import shutil

ROOT = Path(__file__).resolve().parent


def load_module(path, name):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


DATA = load_module(ROOT.parent / "data/GenerateData.py", "original_data")
FULL = load_module(ROOT.parent / "full/RunReference.py", "original_full")


def replace_values(netcdf, path, variable, value):
    """只修改已经复制到独立目录的文件；坐标、dtype、维序和属性保持。"""
    handle = c.c_int()
    netcdf.call("nc_open", str(path).encode(), 1, c.byref(handle))
    try:
        var = c.c_int()
        netcdf.call("nc_inq_varid", handle, variable.encode(), c.byref(var))
        rank = c.c_int()
        netcdf.call("nc_inq_varndims", handle, var, c.byref(rank))
        dims = (c.c_int * rank.value)()
        netcdf.call("nc_inq_vardimid", handle, var, dims)
        shape = []
        for dim in dims:
            size = c.c_size_t()
            netcdf.call("nc_inq_dimlen", handle, dim, c.byref(size))
            shape.append(size.value)
        count = 1
        for size in shape:
            count *= size
        values = (c.c_double * count)()
        if value == "crop":
            lat = (c.c_double * shape[0])()
            coord = c.c_int()
            netcdf.call("nc_inq_varid", handle, b"lat", c.byref(coord))
            netcdf.call("nc_get_var_double", handle, coord, lat)
            for index in range(count):
                values[index] = -1000.0 if lat[index // shape[1]] > 20.5 else -800.0
        elif isinstance(value, list):
            if len(value) != count:
                raise ValueError("坐标变体长度必须保持原维度")
            for index in range(count):
                values[index] = value[index]
        else:
            for index in range(count):
                values[index] = value
        netcdf.call("nc_put_var_double", handle, var, values)
    finally:
        netcdf.call("nc_close", handle)
    return {"variable": variable, "shape": shape, "operation": DATA.finite_json(value), "valueCount": count}


def prepare_data(base, destination, kind, netcdf, manifest):
    destination.mkdir(parents=True, exist_ok=False)
    replacements = {"GEBCO_2022.nc": ("elevation", -1000.0)}
    if kind == "crop":
        replacements["GEBCO_2022.nc"] = ("elevation", "crop")
    if kind == "land":
        replacements["GEBCO_2022.nc"] = ("elevation", 10.0)
    if kind == "nan-materials":
        replacements.update({
            "SedimetData/SSS/99990199999999_GLOBAL_from101_HJ_SSS.nc": ("SSS", float("nan")),
            "SedimetData/SSA-Recalculate/99990199999999_GLOBAL_from101_HJ_SSA_freq1000.nc": ("ALPHA", float("nan")),
            "SedimetData/SD/20250730000000_GLOBAL_from101_HJ_SSD.nc": ("SD", float("nan")),
        })
    if kind == "depth-short":
        replacements["sp_1.nc"] = ("depth", [0, 10, 25, 50, 100, 150, 200, 350, 500])
    if kind == "depth-low-box":
        replacements["sp_1.nc"] = ("depth", [0, 1, 2.5, 5, 10, 15, 20, 35, 100])
    if kind == "range-short":
        span = 0.008985 * 81
        latitude = [20.5 - span / 2 + index * span / 80 for index in range(81)]
        replacements["sp_1.nc"] = ("lat", latitude)
    files, mutations = [], []
    for item in manifest["generatedFiles"]:
        relative = item["relativePath"]
        source, target = base / relative, destination / relative
        if kind == "negative-global" and relative == "sp_1.nc":
            source = base / "variants/sp_1_missing.nc"
        target.parent.mkdir(parents=True, exist_ok=True)
        if relative in replacements or (kind == "negative-global" and relative == "sp_1.nc"):
            shutil.copyfile(source, target)
            if target.is_symlink() or not target.resolve().is_relative_to(destination.resolve()):
                raise ValueError("拒绝修改独立目录以外的原夹具")
            if relative in replacements:
                variable, value = replacements[relative]
                mutations.append({"path": relative, "sourceSha256": FULL.digest(source),
                                  **replace_values(netcdf, target, variable, value)})
                if kind == "range-short" and relative == "GEBCO_2022.nc":
                    mutations.append({"path": relative, "sourceSha256": FULL.digest(source),
                                      **replace_values(netcdf, target, "lat", latitude)})
            else:
                mutations.append({"path": relative, "sourceSha256": FULL.digest(source),
                                  "operation": "原全球缺测/负值夹具复制至短sp_1.nc文件名"})
        else:
            target.symlink_to(source)
        identity = DATA.identity(target, True)
        # 原 runner 按访问路径复核文件身份；symlink 的 stat/SHA 仍对应只读目标，路径不能替换成目标名。
        identity["path"] = str(target)
        files.append({"relativePath": relative, "identity": identity,
                      "sourceSha256": FULL.digest(source), "privateCopy": not target.is_symlink()})
    result = {"schema": "original-scenario-data/v1", "generatedFiles": files,
              "kind": kind, "mutations": mutations, "netcdfLibrary": netcdf.library_path,
              "sourceManifestSha256": FULL.digest(base / "Manifest.json")}
    DATA.write_json(destination / "Manifest.json", result)


def case_list():
    base = json.loads((ROOT.parent / "full/SingleCase.json").read_text())
    base["argv"][5] = "0.5"
    base["argv"][3:5] = ["1", "0"]
    result = []

    def add(name, group="branches", data="normal", argv=None, parameters=None):
        case = copy.deepcopy(base)
        case.update({"taskId": name, "group": group, "dataKind": data})
        for index, value in (argv or {}).items():
            case["argv"][index] = str(value)
        if parameters is not None:
            case["parameters"] = parameters
        result.append(case)
        return case

    add("control-single")
    add("control-act", argv={8: 4})
    missing = copy.deepcopy(base["parameters"])
    del missing["AcousticParamsData"]
    add("whole-default", parameters=missing)
    partial = copy.deepcopy(base["parameters"])
    del partial["AcousticParamsData"]["beamType"]
    add("last-required-default", parameters=partial)
    strings = copy.deepcopy(base["parameters"])
    for block in strings.values():
        for key, value in block.items():
            if isinstance(value, (int, float)):
                block[key] = str(value)
    add("numeric-strings", parameters=strings)
    for mode in (1, 2):
        p = copy.deepcopy(base["parameters"])
        p["acoustics"].update(arraymode=mode, arrayangle=12.5)
        add("array-5" if mode == 1 else "array-18", argv={8: 4}, parameters=p)
    observation = copy.deepcopy(base["parameters"])
    observation["acoustics"]["dataOrigionType"] = 7
    observation["ObsDataParam"] = {"l": 5.0, "beta": 0.7, "lengthObs": 9,
        "zObs": [0, 10, 25, 50, 100, 200, 400, 700, 1000],
        "cObs": [1500, 1501, 1502, 1503, 1504, 1505, 1506, 1507, 1508]}
    add("observation-act", argv={8: 4}, parameters=observation)
    add("observation-single-gate", parameters=observation)
    add("nan-materials", data="nan-materials")
    add("rx70-tx101", argv={8: 4, 11: 30, 12: 1100})
    add("rx101-tx70", argv={8: 4, 11: 1100, 12: 50})
    add("land-no-propagation", data="land", argv={3: 2, 4: "0,180", 8: 4})
    add("direction-crop-81", data="crop", argv={3: 2, 4: "0,180"})
    add("not-calculated", argv={3: 4, 4: "0,90,180,270", 7: 1})
    for rays in (999, 1000):
        p = copy.deepcopy(base["parameters"])
        p["AcousticParamsData"]["anglesNumRays"] = rays
        add("statistics-" + str(rays), parameters=p)
    add("original-frequency-rejection", argv={6: 0.001})
    add("global-negative-calculation", data="negative-global", argv={4: "90"})
    add("source-zero", argv={12: 0})
    add("source-at-water-depth", argv={12: 1000})
    edge = copy.deepcopy(base["parameters"])
    edge["acoustics"].update(arraymode=2, arrayangle=12.5)
    add("array-18-surface-crossing", argv={12: 2}, parameters=edge)
    add("ssp-depth-tail-extrapolation", data="depth-short")
    add("ssp-box-shorter-than-receiver", data="depth-low-box")
    add("ssp-range-tail-extrapolation", data="range-short")
    add("source-negative-one", argv={12: -1})
    for mode in ("Ray", "Arrivals", "EigenRay", "SemiCoherent"):
        p = copy.deepcopy(base["parameters"])
        p["AcousticParamsData"]["runType"] = mode
        add("mode-" + mode, group="modes", parameters=p)
    p = copy.deepcopy(base["parameters"])
    p["AcousticParamsData"]["runType"] = "Ray"
    add("nonfast-ray", group="modes", argv={3: 4, 4: "0,90,180,270", 7: 1}, parameters=p)
    for unit in ("dB/m/kHz", "Params_Lose", "dB/m", "Nepers/m", "Quality_Factor", "dB/lambda"):
        for model in ("None", "Thorp", "Franc_Garr"):
            p = copy.deepcopy(base["parameters"])
            p["AcousticParamsData"].update(attnUnit=unit, attn=model)
            name = "attenuation-" + unit.replace("/", "-") + "-" + model
            add(name, group="attenuation", parameters=p)
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--data-root", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    base, output = args.data_root.resolve(), args.output.resolve()
    frozen = FULL.data_identity(base)
    manifest = json.loads((base / "Manifest.json").read_text())
    netcdf = DATA.Netcdf(Path(manifest["netcdfLibrary"]))
    output.mkdir(parents=True, exist_ok=False)
    for kind in ("normal", "nan-materials", "crop", "land", "negative-global", "depth-short", "depth-low-box", "range-short"):
        prepare_data(base, output / "data" / kind, kind, netcdf, manifest)
    cases = case_list()
    DATA.write_json(output / "Cases.json", {"schema": "original-scenarios/v1", "cases": cases})
    if FULL.data_identity(base) != frozen:
        raise ValueError("原冻结数据身份变化")
    DATA.write_json(output / "Preparation.json", {"selectedCaseCount": len(cases),
        "branchCount": sum(case["group"] == "branches" for case in cases),
        "attenuationCount": sum(case["group"] == "attenuation" for case in cases),
        "baseManifestSha256": FULL.digest(base / "Manifest.json"),
        "scripts": {path.name: FULL.digest(path) for path in ROOT.glob("*.py")}})
    print(f"准备{len(cases)}个独立场景；原冻结数据身份保持")


if __name__ == "__main__":
    main()
