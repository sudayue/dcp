#!/usr/bin/env python3
"""逐值检查实际DCP消费者与完整原场景；准备值按原六位JSON边界单独陈述。"""
import argparse
import json
import math
import struct
from pathlib import Path

ROOT = Path(__file__).resolve().parent


def require(condition, message):
    if not condition:
        raise ValueError(message)


def exact(actual, expected, path):
    if isinstance(expected, dict):
        require(isinstance(actual, dict), path + " 应为对象")
        for key, value in expected.items():
            require(key in actual, path + " 缺字段 " + key)
            exact(actual[key], value, path + "." + key)
    elif isinstance(expected, list):
        require(isinstance(actual, list) and len(actual) == len(expected), path + " 长度不一致")
        for index, (left, right) in enumerate(zip(actual, expected)):
            exact(left, right, path + "[" + str(index) + "]")
    else:
        if isinstance(expected, bool):
            require(isinstance(actual, bool), path + " 布尔字段类型错误")
        if isinstance(expected, (int, float)) and not isinstance(expected, bool):
            require(not isinstance(actual, bool) and isinstance(actual, (int, float)) and math.isfinite(actual),
                    path + " 非有限或错误数值类型")
        require(actual == expected, f"{path}: actual={actual!r}, original={expected!r}")


def select_cases(choices, names):
    require(bool(choices), "成功原场景选择为空")
    require(len({value["name"] for value in choices}) == len(choices), "原场景名重复")
    require(len(set(names)) == len(names), "请求场景名重复")
    selected = [value for value in choices if not names or value["name"] in names]
    require(bool(selected) and (not names or set(names) == {value["name"] for value in selected}),
            "实际消费者选择为空或存在未知场景")
    return selected


def actual_case(payload):
    require(payload.get("schema") == "s7-physical-consumer/v1" and len(payload.get("cases", [])) == 1,
            "实际消费者选择不符合单工况非空合同")
    return payload["cases"][0]


def linspace(start, end, count):
    require(count >= 1, "原轴点数必须为正")
    if count == 1:
        return [start]
    step = (end - start) / (count - 1)
    return [start + index * step for index in range(count - 1)] + [end]


def expected_axes(case, role, direction):
    values = case["argv"]
    if role["noPropagation"]:
        count = int(float(values[10]) / float(values[5])) + 1
        return ([float(values[5]) * 1000 * index for index in range(count)],
                [float(values[18]) * index for index in range(70)])
    physical = role["physicalInputs"][direction]
    r, z = physical["RecvRange"], physical["RecvDepth"]
    return linspace(r["Start"], r["End"], r["NRr"]), linspace(z["Start"], z["End"], z["NRz"])


def enum_original(value, choices):
    require(value in choices, "参考枚举未建立显式映射: " + str(value))
    return choices[value]


def float32(value):
    # 原json_to_angles/get<float>、setBox/setDeltas参数在求解期收窄；wire输入仍严格比原JSON。
    return struct.unpack("=f", struct.pack("=f", value))[0]


def expected_solver(original, effective=False):
    ssp = original["SSP"]
    model = 0
    if ssp.get("Thorp", False):
        model = 1
    elif ssp.get("Franc_Garr", False):
        model = 2
    result = {"fieldMode": enum_original(original["RunType"], {"Incoherent": 0, "Coherent": 1, "SemiCoherent": 2}),
        "beamType": enum_original(original["BeamType"], {"G": 0, "g": 1, "B": 2, "b": 3, "S": 4, "C": 5, "R": 6}),
        "soundSpeedInterpolation": 4, "surfaceBoundary": 0, "bottomBoundary": 0,
        "absorptionModel": model,
        "attenuationUnit": enum_original(ssp["AttnUnit"], {"dB/lambda": 0, "dB/m/kHz": 1,
            "Params_Lose": 2, "dB/m": 3, "Nepers/m": 4, "Quality_Factor": 5}),
        "rayCount": original["Angles"]["NumRays"], "minLaunchAngle": original["Angles"]["Start"],
        "maxLaunchAngle": original["Angles"]["End"], "step": original["deltas"],
        "boxRange": original["Box"]["r"] * 1000, "boxDepth": original["Box"]["z"]}
    if effective:
        # Global/1 json_in_out.cpp:42/43、input_Beam.hpp:83/89；仅构造原执行入口的有限精度预期。
        result["minLaunchAngle"] = float32(result["minLaunchAngle"])
        result["maxLaunchAngle"] = float32(result["maxLaunchAngle"])
        result["boxRange"] = float32(original["Box"]["r"]) * 1000
        result["boxDepth"] = float32(original["Box"]["z"])
        result["step"] = float32(original["deltas"])
        if abs(result["step"]) < 1e-6:
            # input_Beam.hpp:43/44，顶边界为0，receiver原linspace尾点显式为End。
            receiver = original["RecvDepth"]
            last_depth = receiver["Start"] if receiver["NRz"] == 1 else receiver["End"]
            result["step"] = last_depth / 10.0
    return result


def compare_preparation(actual, original, path, effective=False):
    wire = actual["preparedWire"]
    # 实际准备入口已按原fixed6边界赋回；若wire保留未量化值，必须失败，不能由检查器补做量化。
    normalized = wire
    exact(normalized["frequency"], original["freq"], path + ".frequency")
    exact(normalized["sourceDepth"], original["SrcDepth"][0], path + ".sourceDepth")
    grid = {"startRange": original["RecvRange"]["Start"], "endRange": original["RecvRange"]["End"],
        "rangeCount": original["RecvRange"]["NRr"], "startDepth": original["RecvDepth"]["Start"],
        "endDepth": original["RecvDepth"]["End"], "depthCount": original["RecvDepth"]["NRz"]}
    exact(normalized["grid"], grid, path + ".grid")
    exact(normalized["solver"], expected_solver(original, effective), path + ".solver")
    medium = normalized["medium"]
    ssp = original["SSP"]
    exact(medium["soundSpeed"]["range"], ssp["Dim2"]["Distance"], path + ".SSP.range")
    exact(medium["soundSpeed"]["depth"], ssp["Dim1"]["Depth"], path + ".SSP.depth")
    exact(medium["soundSpeed"]["speed"], [cell for row in ssp["Dim2"]["C2D"] for cell in row], path + ".SSP.speed")
    bottom = original["Boudnary"]["Bottom"]
    exact(medium["bathymetry"], {"range": bottom["Shape"]["Distance"], "waterDepth": bottom["Shape"]["Depth"]}, path + ".bathymetry")
    exact(medium["bottomRange"], bottom["Shape"]["Distance"], path + ".bottomRange")
    materials = [{"compressionalSpeed": cp, "compressionalAttenuation": alpha,
        "shearSpeed": 0, "shearAttenuation": 0, "density": rho}
        for cp, alpha, rho in zip(bottom["Geo"]["AlphaR"], bottom["Geo"]["AlphaI"], bottom["Geo"]["Density"])]
    exact(medium["bottomMaterials"], materials, path + ".materials")
    array = original["TxVerticalArray"]
    actual_array = normalized["solver"]["verticalArray"]
    exact(actual_array["enabled"], array["Enable"], path + ".array.enabled")
    if array["Enable"]:
        # 原执行把阵列中心放在当前角色源深度；上下界元素保留，由原射线边界安全终止。
        count = array["ElementCount"]
        center, spacing = array["CenterDepth"], array["ElementSpacing"]
        depths = [center + (index - (count - 1) / 2) * spacing for index in range(count)]
        exact(actual_array, {"elementCount": count, "elementSpacing": spacing,
            "elementDepths": depths, "steeringAngle": array["SteerAngleDeg"],
            "normalizePower": array["NormalizePower"], "phaseSign": array["PhaseSign"]}, path + ".array")


def compare_field(actual, expected, path, exact_fill=False):
    if "range" in expected:
        exact(actual["range"], expected["range"], path + ".range")
        exact(actual["depth"], expected["depth"], path + ".depth")
    require(len(actual["range"]) * len(actual["depth"]) == len(actual["tl"]), path + " 实际轴与矩阵形状不一致")
    expected_tl = [cell for row in expected["tlDbDepthRange"] for cell in row]
    require(len(actual["tl"]) == len(expected_tl), path + " TL长度不一致")
    error = 0.0
    for index, (left, right) in enumerate(zip(actual["tl"], expected_tl)):
        require(not isinstance(left, bool) and isinstance(left, (int, float)) and math.isfinite(left),
                path + " 非有限或错误类型TL")
        difference = abs(left - right)
        require(difference == 0 if exact_fill or right in (120, 160) else difference <= 0.01,
                f"{path}.tl[{index}]不符合原值: {left} vs {right}")
        error = max(error, difference)
    threshold = expected.get("displayThreshold", expected.get("displayMinimumDb"))
    exact(actual["displayThreshold"], threshold, path + ".displayThreshold")
    if expected_tl:
        require(not isinstance(actual["minimum"], bool) and isinstance(actual["minimum"], (int, float))
                and math.isfinite(actual["minimum"]), path + " 最小值不是有限数值")
        minimum = min(expected_tl)
        require(abs(actual["minimum"] - minimum) <= (0 if exact_fill else 0.01), path + " minimum不一致")
    return error


def compare_case(actual, original, solve):
    roles = original["roles"]
    require(bool(roles), "原角色选择为空")
    exact(actual["index"], 0, "工况索引")
    bearings = [float(value) for value in original["case"]["argv"][4].split(",")]
    requires = roles[0]["requiresCalculation"]
    exact(actual["requiresCalculation"], requires, original["name"] + ".requiresCalculation")
    if solve or not requires:
        require(len(actual["directions"]) == len(original["delivered"]), "方向选择数量不一致")
    if not requires:
        exact(actual["outcome"], "NOT_CALCULATED", "outcome")
        require(not actual["roles"], "未计算不能补造角色输入")
        for direction, (candidate, expected) in enumerate(zip(actual["directions"], original["delivered"])):
            exact(candidate["index"], direction, "未计算方向索引")
            exact(candidate["bearing"], bearings[direction], "未计算方向角")
            exact(candidate["displayThreshold"], expected["displayThreshold"], "notCalculated.display")
            require("field" not in candidate and "minimum" not in candidate, "未计算不能补造矩阵/最小值")
        return 0.0
    require(len(actual["roles"]) == len(roles), "实际角色数量不一致")
    worst = 0.0
    for index, (candidate, expected) in enumerate(zip(actual["roles"], roles)):
        label = {"single": "single", "RX": "receive", "TX": "transmit"}[expected["role"]]
        exact(candidate["role"], label, "role顺序")
        exact(candidate["noPropagation"], expected["noPropagation"], "noPropagation")
        source_depth = float(original["case"]["argv"][11 if expected["role"] == "TX" else 12])
        exact(candidate["sourceDepth"], source_depth, "角色源深度")
        require(len(candidate["directions"]) == len(expected["directions"]), "角色方向数量不一致")
        for direction, (data, field) in enumerate(zip(candidate["directions"], expected["directions"])):
            exact(data["index"], direction, "角色方向索引")
            exact(data["bearing"], bearings[direction], "角色方向角")
            if not expected["noPropagation"]:
                compare_preparation(data, expected["physicalInputs"][direction], original["name"] + f".roles[{index}].dirs[{direction}]")
                compare_preparation({"preparedWire": data["effectiveInput"]}, expected["physicalInputs"][direction],
                                    original["name"] + f".effective.roles[{index}].dirs[{direction}]", effective=True)
            if solve:
                checked = dict(field)
                checked["range"], checked["depth"] = expected_axes(original["case"], expected, direction)
                worst = max(worst, compare_field(data["field"], checked, "role.field", expected["noPropagation"]))
    if solve:
        for direction, (data, expected) in enumerate(zip(actual["directions"], original["delivered"])):
            exact(data["index"], direction, "交付方向索引")
            exact(data["bearing"], bearings[direction], "交付方向角")
            checked = dict(expected)
            checked["range"], depth = expected_axes(original["case"], roles[-1], direction)
            checked["depth"] = depth[:expected["depthCount"]]
            worst = max(worst, compare_field(data["field"], checked, "delivered.field"))
    return worst


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--expected", type=Path, default=ROOT / "Expected.json")
    parser.add_argument("--name", required=True)
    parser.add_argument("--actual", type=Path, required=True)
    parser.add_argument("--solve", action="store_true")
    args = parser.parse_args()
    source = json.loads(args.expected.read_text())
    choices = select_cases(source["cases"], [args.name])
    output = json.loads(args.actual.read_text())
    error = compare_case(actual_case(output), choices[0], args.solve)
    print(f"{args.name}: 完整所选物理输入通过；maxTlError={error:.9g}")


if __name__ == "__main__":
    main()
