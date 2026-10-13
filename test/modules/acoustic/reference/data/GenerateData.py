#!/usr/bin/env python3
"""生成原布局梯度夹具并冻结只读数据身份；不触碰生产数据或科学夹具。"""

import argparse
import ctypes as c
import hashlib
import itertools
import json
import math
from pathlib import Path
import struct

NC_TYPES = {1: "NC_BYTE", 2: "NC_CHAR", 3: "NC_SHORT", 4: "NC_INT", 5: "NC_FLOAT", 6: "NC_DOUBLE"}
FREQUENCIES = [50, 100, 200, 400, 500, 800, 1000, 1600, 2000, 3200, 5000, 6400, 10000, 12800]
DEPTH = [0.0, 10.0, 25.0, 50.0, 100.0, 200.0, 400.0, 700.0, 1000.0]


def finite_json(value):
    if isinstance(value, float) and not math.isfinite(value):
        return "NaN" if math.isnan(value) else ("Infinity" if value > 0 else "-Infinity")
    if isinstance(value, (tuple, list)):
        return [finite_json(item) for item in value]
    if isinstance(value, dict):
        return {key: finite_json(item) for key, item in value.items()}
    return value


def write_json(path, value):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(finite_json(value), ensure_ascii=False, indent=2, allow_nan=False) + "\n", encoding="utf-8")


def identity(path, include_hash=False):
    stat = path.stat()
    result = {"path": str(path.resolve()), "device": stat.st_dev, "inode": stat.st_ino,
              "size": stat.st_size, "mtimeNs": stat.st_mtime_ns, "ctimeNs": stat.st_ctime_ns}
    if include_hash:
        digest = hashlib.sha256()
        with path.open("rb") as stream:
            for chunk in iter(lambda: stream.read(1024 * 1024), b""):
                digest.update(chunk)
        result["sha256"] = digest.hexdigest()
    return result


def verify_identity(expected):
    """独立复核输入身份；不表示原 reader cache 已具备该保证。"""
    if identity(Path(expected["path"]), "sha256" in expected) != expected:
        raise RuntimeError("DatasetChanged: 输入文件身份发生变化")


class Netcdf:
    """仅依赖已安装 NetCDF C 4.9.2；真实数据以 NC_NOWRITE 打开。"""

    def __init__(self, library):
        self.library_path = str(library.resolve())
        self.lib = c.CDLL(self.library_path)
        self.lib.nc_inq_libvers.restype = c.c_char_p
        self.lib.nc_strerror.restype = c.c_char_p
        self.version = self.lib.nc_inq_libvers().decode()
        if not self.version.startswith("4.9.2"):
            raise RuntimeError("需要 NetCDF C 4.9.2，实际版本: " + self.version)

    def call(self, name, *args):
        code = getattr(self.lib, name)(*args)
        if code:
            raise RuntimeError(name + ": " + self.lib.nc_strerror(code).decode())

    def text_attribute(self, handle, variable, name, text):
        raw = text.encode()
        self.call("nc_put_att_text", handle, variable, name.encode(), c.c_size_t(len(raw)), raw)

    def create(self, path, axes, variable, nc_type, values, units, formula):
        path.parent.mkdir(parents=True, exist_ok=True)
        handle = c.c_int()
        # classic 64-bit offset 保留原类型与维序，不走 CF 自动解包。
        self.call("nc_create", str(path).encode(), 0x0200, c.byref(handle))
        ids, variables = [], []
        try:
            for name, axis, axis_units in axes:
                dim_id, var_id = c.c_int(), c.c_int()
                self.call("nc_def_dim", handle, name.encode(), c.c_size_t(len(axis)), c.byref(dim_id))
                self.call("nc_def_var", handle, name.encode(), 6, 1, c.byref(dim_id), c.byref(var_id))
                self.text_attribute(handle, var_id, "units", axis_units)
                ids.append(dim_id.value)
                variables.append((var_id.value, axis))
            dim_ids = (c.c_int * len(ids))(*ids)
            var_id = c.c_int()
            self.call("nc_def_var", handle, variable.encode(), nc_type, len(ids), dim_ids, c.byref(var_id))
            self.text_attribute(handle, var_id, "units", units)
            self.text_attribute(handle, -1, "reference_layout", "original-layout-gradient")
            self.text_attribute(handle, -1, "value_formula", formula)
            fill = c.c_double(float("nan")) if nc_type != 3 else c.c_double(-32768)
            self.call("nc_put_att_double", handle, var_id, b"_FillValue", nc_type, c.c_size_t(1), c.byref(fill))
            self.call("nc_enddef", handle)
            for axis_id, axis in variables:
                self.call("nc_put_var_double", handle, axis_id, (c.c_double * len(axis))(*axis))
            self.call("nc_put_var_double", handle, var_id, (c.c_double * len(values))(*values))
        finally:
            self.call("nc_close", handle)

    def attributes(self, handle, var_id, count):
        result = {}
        for attr_index in range(count):
            name = c.create_string_buffer(257)
            self.call("nc_inq_attname", handle, var_id, attr_index, name)
            dtype, length = c.c_int(), c.c_size_t()
            self.call("nc_inq_att", handle, var_id, name, c.byref(dtype), c.byref(length))
            if dtype.value == 2:
                raw = c.create_string_buffer(length.value + 1)
                self.call("nc_get_att_text", handle, var_id, name, raw)
                values = raw.raw[:length.value].decode("utf-8", errors="replace")
            elif dtype.value in NC_TYPES:
                raw = (c.c_double * length.value)()
                self.call("nc_get_att_double", handle, var_id, name, raw)
                values = list(raw)
            else:
                values = {"notDecodedType": dtype.value}
            result[name.value.decode()] = {"dtype": NC_TYPES.get(dtype.value, str(dtype.value)), "values": values}
        return result

    def inspect(self, path, full_values=False):
        before = identity(path)
        handle = c.c_int()
        self.call("nc_open", str(path).encode(), 0, c.byref(handle))
        result = {"openMode": "NC_NOWRITE", "dimensions": [], "variables": []}
        try:
            ndims, nvars, ngatts = c.c_int(), c.c_int(), c.c_int()
            self.call("nc_inq", handle, c.byref(ndims), c.byref(nvars), c.byref(ngatts), None)
            result["attributes"] = self.attributes(handle, -1, ngatts.value)
            dimensions = []
            for dim_id in range(ndims.value):
                name, length = c.create_string_buffer(257), c.c_size_t()
                self.call("nc_inq_dim", handle, dim_id, name, c.byref(length))
                dim = {"name": name.value.decode(), "size": length.value}
                result["dimensions"].append(dim)
                dimensions.append(dim)
            for var_id in range(nvars.value):
                name, dtype, rank, nattrs = c.create_string_buffer(257), c.c_int(), c.c_int(), c.c_int()
                dim_ids = (c.c_int * 1024)()
                self.call("nc_inq_var", handle, var_id, name, c.byref(dtype), c.byref(rank), dim_ids, c.byref(nattrs))
                shape = [dimensions[dim_ids[index]]["size"] for index in range(rank.value)]
                variable = {"name": name.value.decode(), "dtype": NC_TYPES.get(dtype.value, str(dtype.value)),
                            "dimensions": [dimensions[dim_ids[index]]["name"] for index in range(rank.value)],
                            "shape": shape, "attributes": self.attributes(handle, var_id, nattrs.value)}
                if dtype.value == 2:
                    values = c.create_string_buffer(math.prod(shape) + 1)
                    self.call("nc_get_var_text", handle, var_id, values)
                    variable["values"] = values.raw[:math.prod(shape)].decode("utf-8", errors="replace")
                elif full_values or rank.value == 1:
                    values = (c.c_double * math.prod(shape))()
                    self.call("nc_get_var_double", handle, var_id, values)
                    variable["values"] = list(values)
                else:
                    samples = []
                    for index in sorted(set([tuple(0 for _ in shape), tuple(size // 2 for size in shape),
                                             tuple(size - 1 for size in shape)])):
                        raw = c.c_double()
                        start, count = (c.c_size_t * len(shape))(*index), (c.c_size_t * len(shape))(*([1] * len(shape)))
                        self.call("nc_get_vara_double", handle, var_id, start, count, c.byref(raw))
                        samples.append({"index": index, "value": raw.value})
                    variable["samples"] = samples
                result["variables"].append(variable)
        finally:
            self.call("nc_close", handle)
        verify_identity(before)
        result["identity"] = before
        return result


def quantize(value, dtype):
    if dtype == 5:
        return struct.unpack("f", struct.pack("f", value))[0]
    return int(value) if dtype == 3 else value


def axis(start, stop, count):
    return [start + (stop - start) * index / (count - 1) for index in range(count)]


def sound_value(k, lat_index, lon_index, month, missing):
    value = 1470.0 + month * 0.25 + k * 2.0 + lat_index * 0.125 + lon_index * 0.0625
    if missing:
        variant = lon_index % 6
        if (variant, k) in [(1, 2), (2, 2), (3, 0), (4, 3), (5, 1)]:
            value = {1: -7.0, 2: -32000.0}.get(variant, float("nan"))
    return value


def process_column(column, source, reader):
    limit = len(column)
    for index, value in enumerate(column):
        invalid = math.isnan(value) or (source == "FIO" and value < 0)
        if reader == "currentFlat":
            invalid = not math.isfinite(value) or value < -10000
        if invalid:
            limit = index
            break
    result = list(column)
    for index in range(limit, len(column)):
        previous = result[max(limit - 1, 0)]
        invalid = math.isnan(previous) or previous < 0
        if reader == "currentFlat":
            invalid = not math.isfinite(previous) or previous < -10000
        result[index] = 1500.0 if invalid else previous
    return {"maxDepthCount": limit, "values": result}


def generate(netcdf, root):
    files = []
    common_lat, common_lon = axis(20.4, 21.2, 81), axis(120.1, 120.9, 81)

    def add(relative, axes, variable, dtype, value_function, units, formula):
        path = root / relative
        values = [quantize(value_function(*indices), dtype)
                  for indices in itertools.product(*(range(len(item[1])) for item in axes))]
        netcdf.create(path, axes, variable, dtype, values, units, formula)
        observed = netcdf.inspect(path, full_values=True)
        actual = next(item for item in observed["variables"] if item["name"] == variable)["values"]
        if finite_json(actual) != finite_json(values):
            raise RuntimeError("原始数值回读不一致: " + relative)
        expected_path = root / "expected" / (relative + ".json")
        write_json(expected_path, observed)
        files.append({"relativePath": relative, "identity": identity(path, include_hash=True),
                      "expectedRawValues": str(expected_path.relative_to(root)),
                      "variable": variable, "dtype": NC_TYPES[dtype], "dimensions": [item[0] for item in axes],
                      "valueFormula": formula, "roundTripValueCount": len(values)})

    geographic = [("lat", common_lat, "degrees_north"), ("lon", common_lon, "degrees_east")]
    add("GEBCO_2022.nc", geographic, "elevation", 3,
        lambda lat, lon: -250 - 3 * lat - 2 * lon, "m", "-250 - 3*latIndex - 2*lonIndex")
    for month in range(1, 13):
        add(f"sp_{month}.nc", [("depth", DEPTH, "m")] + geographic, "sp_array", 6,
            lambda k, lat, lon, selected_month=month: sound_value(k, lat, lon, selected_month, False),
            "m/s", f"1470 + {month}*0.25 + depthIndex*2 + latIndex*0.125 + lonIndex*0.0625")
    add("variants/sp_1_missing.nc", [("depth", DEPTH, "m")] + geographic, "sp_array", 6,
        lambda k, lat, lon: sound_value(k, lat, lon, 1, True), "m/s", "same gradient; lonIndex%6 selects -7/-32000/topNaN/firstNaN")
    regions = [("regional/99990199999999_SVEL.nc", axis(20.4, 20.8, 41), axis(120.3, 120.7, 41), False),
               ("regional/99990199999999_SVEL_missing.nc", axis(20.4, 20.8, 41), axis(120.3, 120.7, 41), True),
               ("regional/99990199999999_SVEL_partial.nc", axis(20.8, 20.999, 21), axis(120.3, 120.7, 41), False)]
    for relative, lat_values, lon_values, missing in regions:
        add(relative, [("DEPTH", DEPTH, "m"), ("LAT", lat_values, "degrees_north"), ("LON", lon_values, "degrees_east")],
            "SVEL", 5, lambda k, lat, lon, selected_missing=missing: sound_value(k, lat, lon, 1, selected_missing),
            "m/s", "float32(1470 + 0.25 + depthIndex*2 + latIndex*0.125 + lonIndex*0.0625); optional missing columns")
    material_axes = [("LAT", common_lat, "degrees_north"), ("LON", common_lon, "degrees_east")]
    for month in range(1, 13):
        add(f"SedimetData/SSS/9999{month:02d}99999999_GLOBAL_from101_HJ_SSS.nc", material_axes, "SSS", 5,
            lambda lat, lon, selected_month=month: 1590 + selected_month * 1.0 + lat * 0.125 + lon * 0.0625,
            "m/s", f"float32(1590 + {month} + latIndex*0.125 + lonIndex*0.0625)")
        for frequency in FREQUENCIES:
            add(f"SedimetData/SSA-Recalculate/9999{month:02d}99999999_GLOBAL_from101_HJ_SSA_freq{frequency}.nc",
                material_axes, "ALPHA", 5,
                lambda lat, lon, selected_month=month, selected_frequency=frequency:
                0.4 + selected_month * 0.01 + selected_frequency * 0.000001 + lat * 0.0001 + lon * 0.00005,
                "dB/m/kHz", f"float32(0.4 + {month}*0.01 + {frequency}*1e-6 + latIndex*1e-4 + lonIndex*5e-5)")
    add("SedimetData/SD/20250730000000_GLOBAL_from101_HJ_SSD.nc", material_axes, "SD", 5,
        lambda lat, lon: 1.7 + lat * 0.001 + lon * 0.0005, "g/cm3", "float32(1.7 + latIndex*0.001 + lonIndex*0.0005)")
    for variable, base, step, units in [("SSS", 1600, 0.125, "m/s"), ("ALPHA", 0.5, 0.0001, "dB/m/kHz"), ("SD", 1.8, 0.001, "g/cm3")]:
        add(f"variants/material_{variable}_missing.nc", material_axes, variable, 5,
            lambda lat, lon, initial=base, increment=step: float("nan") if lon % 6 == 3 else initial + lat * increment + lon * increment / 2,
            units, "lonIndex%6==3: NaN; otherwise independent material gradient")
    add("variants/GEBCO_boundaries.nc", geographic, "elevation", 3,
        lambda lat, lon: [20, -9, -10, -250 - 3 * lat][lon % 4], "m", "lonIndex%4 selects 20/-9/-10/negative gradient")
    return files


def source_inventory(global_root):
    result = []
    for prefix in ["1/1_libs/ncCommon", "ncCommon"]:
        for name in ["NcCommon.cpp", "QuerySpace.cpp", "NcQueryInternal.cpp", "NcQueryInternal.h", "NcDataReader.cpp", "NcMetadataCache.cpp"]:
            path = global_root / prefix / name
            if path.exists():
                result.append({"path": str(path.resolve()), "sha256": hashlib.sha256(path.read_bytes()).hexdigest()})
    return result


def mutation_fixture(netcdf, root):
    path = root / "identity-change" / "sp_1.nc"
    netcdf.create(path, [("depth", DEPTH, "m"), ("lat", [20.4, 20.6], "degrees_north"),
                         ("lon", [120.4, 120.6], "degrees_east")], "sp_array", 6,
                  [1480.0 + index for index in range(36)], "m/s", "identity mutation fixture")
    before = identity(path, include_hash=True)
    verify_identity(before)
    handle, variable = c.c_int(), c.c_int()
    netcdf.call("nc_open", str(path).encode(), 1, c.byref(handle))
    try:
        netcdf.call("nc_inq_varid", handle, b"sp_array", c.byref(variable))
        netcdf.call("nc_put_var1_double", handle, variable, (c.c_size_t * 3)(0, 0, 0), c.byref(c.c_double(1499.0)))
    finally:
        netcdf.call("nc_close", handle)
    after = identity(path, include_hash=True)
    failed = False
    try:
        verify_identity(before)
    except RuntimeError as error:
        failed = str(error).startswith("DatasetChanged:")
    if not failed or before["size"] != after["size"] or before["inode"] != after["inode"]:
        raise RuntimeError("文件变化夹具未验证同 inode/size 内容变化失败")
    return {"before": before, "after": after, "identityCheckBefore": "pass", "identityCheckAfter": "DatasetChanged",
            "scope": "isolated identity checker; original reader cache does not enforce this contract"}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--global-dir", type=Path, required=True)
    parser.add_argument("--netcdf-library", type=Path, required=True)
    parser.add_argument("--real-data", type=Path)
    args = parser.parse_args()
    root = args.output.resolve()
    allowed = Path(__file__).resolve().parents[5] / "build/verification/unified-1012/s4-reference"
    if not root.is_relative_to(allowed.resolve()) or not root.name.startswith("data"):
        raise RuntimeError("夹具输出必须位于 ignored build/verification/unified-1012/s4-reference/data* 内")
    if root.exists():
        raise RuntimeError("输出目录已存在，保留既有证据并指定新目录")
    root.mkdir(parents=True)
    netcdf = Netcdf(args.netcdf_library)
    files = generate(netcdf, root)
    missing = []
    for source in ["FIO", "OPENSOURCE"]:
        for variant in range(6):
            column = [sound_value(k, 0, variant, 1, True) for k in range(len(DEPTH))]
            missing.append({"source": source, "lonIndexModulo6": variant, "raw": column,
                            "selectedReader": process_column(column, source, "legacy1"),
                            "currentFlat": process_column(column, source, "currentFlat")})
    cases = [
        {"name": "global-gradient", "file": "sp_1.nc", "source": "OPENSOURCE", "longitude": 120.5, "latitude": 20.5, "distanceKm": 6, "directions": [0, 90, 180, 270]},
        {"name": "regional-gradient", "file": "regional/99990199999999_SVEL.nc", "source": "FIO", "longitude": 120.5, "latitude": 20.5, "distanceKm": 6, "directions": [0, 90, 180, 270]},
        {"name": "regional-partial-fallback", "file": "regional/99990199999999_SVEL_partial.nc", "source": "FIO", "longitude": 120.5, "latitude": 20.98, "distanceKm": 5, "directions": [0, 90, 180, 270], "expectFallback": "sp_1.nc", "fallbackScope": "all directions and columns"},
        {"name": "global-missing", "file": "variants/sp_1_missing.nc", "source": "OPENSOURCE", "longitude": 120.5, "latitude": 20.5, "distanceKm": 6, "directions": [0, 90, 180, 270]},
        {"name": "regional-missing", "file": "regional/99990199999999_SVEL_missing.nc", "source": "FIO", "longitude": 120.5, "latitude": 20.5, "distanceKm": 6, "directions": [0, 90, 180, 270]},
    ]
    write_json(root / "ReaderCases.json", {"cases": cases, "missingColumns": missing,
              "requiredOriginalReaderOutput": ["actualFile", "actualSource", "pointsNum", "adjustedDistanceKm", "distanceAxisKm", "positions", "latIndices", "lonIndices", "depthAxisM", "matrix", "maxDepthCounts"],
              "sampling": "原 span/count、正北点数和 get_distance/get_lat/get_lng；不以 Python 球面距离近似替代原接口。"})
    real = []
    if args.real_data:
        for name in ["GEBCO_2026.nc", "sp_1.nc"]:
            path = args.real_data / name
            if path.exists():
                frozen = netcdf.inspect(path)
                frozen["coverage"] = "full metadata/coordinate axes, three matrix samples; no full-file hash or full matrix scan"
                write_json(root / ("real-" + name + ".json"), frozen)
                real.append({"file": name, "identity": frozen["identity"], "manifest": "real-" + name + ".json"})
    manifest = {"selectedReader": "Global/1/1_libs/ncCommon", "comparisonReader": "Global/ncCommon",
                "netcdfLibrary": netcdf.library_path, "netcdfVersion": netcdf.version, "sourceFiles": source_inventory(args.global_dir),
                "dataRootMapping": {"original": "/root/resources/Data", "overrideEnvironment": "DCP_ORIGINAL_DATA_ROOT", "generated": str(root)},
                "generatedFiles": files, "fileCount": len(files), "rawValueRoundTripCount": sum(item["roundTripValueCount"] for item in files),
                "frequencyNearestCandidatesHz": FREQUENCIES, "months": list(range(1, 13)), "realFilesReadOnly": real,
                "identityMutation": mutation_fixture(netcdf, root),
                "acceptanceBoundary": "schema/raw full-value C roundtrip passed; original AcModelQuery sampling/matrix consumption requires reader driver evidence"}
    write_json(root / "Manifest.json", manifest)
    print(json.dumps({"fileCount": manifest["fileCount"], "rawValueRoundTripCount": manifest["rawValueRoundTripCount"],
                      "output": str(root), "netcdfVersion": netcdf.version, "realReadOnlyFiles": len(real)}, ensure_ascii=False))


if __name__ == "__main__":
    main()
