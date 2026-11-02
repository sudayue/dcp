"""请求关联的固定声学二进制；标准库解码，保留科学记录与浮点数值。"""
from array import array
import math
import struct
import sys
import time

MAX_RESULT_BYTES = 256 * 1024 * 1024
KINDS = {'tl': 1, 'source_fields': 2, 'array_field': 3, 'rays': 4, 'eigen_rays': 5, 'arrivals': 6, 'events': 7, 'broadband_intensity': 8, 'array_weights': 9, 'collisions': 10, 'coordinates': 11}
RECORDS = {'RayDescriptor': {'format': '<iid', 'fields': ['sourceIndex', 'angleIndex', 'launchAngleDeg'], 'size': 16},
 'RayPoint': {'format': '<iiddddddddddddd',
              'fields': ['numTopBnc',
                         'numBotBnc',
                         'xR',
                         'xZ',
                         'tR',
                         'tZ',
                         'pR',
                         'pZ',
                         'qR',
                         'qZ',
                         'c',
                         'amp',
                         'phase',
                         'tauReal',
                         'tauImag'],
              'size': 112},
 'Arrival': {'format': '<iiffffffdd',
             'fields': ['numTopBnc',
                        'numBotBnc',
                        'srcDeclAngle',
                        'srcAzimAngle',
                        'rcvrDeclAngle',
                        'rcvrAzimAngle',
                        'amplitude',
                        'phase',
                        'delayReal',
                        'delayImag'],
             'size': 48},
 'Event': {'format': '<iiiiiiiiBiddddddddddddddddddddBddddddddd',
           'fields': ['rayId',
                      'eventIndex',
                      'sourceIndex',
                      'frequencyIndex',
                      'numTopBncBefore',
                      'numBotBncBefore',
                      'numTopBncAfter',
                      'numBotBncAfter',
                      'boundaryType',
                      'source',
                      'frequencyHz',
                      'launchAngleDeg',
                      'rangeM',
                      'depthM',
                      'travelTimeS',
                      'pathLengthM',
                      'grazingAngleDeg',
                      'ampBefore',
                      'ampAfter',
                      'oneWayTLDb',
                      'reflectionLossDb',
                      'phaseBeforeRad',
                      'phaseAfterRad',
                      'incidentDirR',
                      'incidentDirZ',
                      'normalR',
                      'normalZ',
                      'tangentR',
                      'tangentZ',
                      'cLocalMps',
                      'boundaryMediumValid',
                      'boundaryCpMps',
                      'boundaryCsMps',
                      'boundaryRho',
                      'rayPNorm',
                      'rayQNorm',
                      'rayP1',
                      'rayP2',
                      'rayQ1',
                      'rayQ2'],
           'size': 270},
 'ArrayWeight': {'format': '<dddddd',
                 'fields': ['depth', 'amplitude', 'phaseRad', 'soundSpeed', 'weightReal', 'weightImag'],
                 'size': 48},
 'Collision': {'format': '<idddd', 'fields': ['numBotBnc', 'x1', 'z1', 'x2', 'z2'], 'size': 36}}


def check_deadline(deadline):
    if deadline is not None and time.monotonic() >= deadline:
        raise TimeoutError("完整结果解码超过总期限")


class Reader:
    def __init__(self, data, deadline=None):
        self.deadline = deadline
        self.data = memoryview(data)
        self.offset = 0

    def take(self, size):
        check_deadline(self.deadline)
        if size < 0 or size > len(self.data) - self.offset:
            raise ValueError("声学正文截断")
        result = self.data[self.offset:self.offset + size]
        self.offset += size
        return result

    def integer(self, code):
        return struct.unpack("<" + code, self.take(struct.calcsize("<" + code)))[0]

    def remaining(self):
        return len(self.data) - self.offset

    def values(self, code, count):
        result = array(code)
        width = struct.calcsize("<" + code)
        if result.itemsize != width:
            raise ValueError("本机标量宽度不匹配")
        encoded = self.take(count * width)
        for offset in range(0, len(encoded), 1024 * 1024):
            check_deadline(self.deadline)
            result.frombytes(encoded[offset:offset + 1024 * 1024])
        if sys.byteorder != "little":
            result.byteswap()
        return result


class FixedRecords:
    """借用已接收的固定记录字节；按需读取，不展开大型事件或声线列表。"""
    def __init__(self, name, data, deadline=None):
        self.name = name
        self.layout = RECORDS[name]
        self.data = data
        self.deadline = deadline

    def __len__(self):
        return len(self.data) // self.layout["size"]

    def __iter__(self):
        for index in range(len(self)):
            yield self[index]

    def __getitem__(self, index):
        check_deadline(self.deadline)
        if not 0 <= index < len(self):
            raise IndexError("固定记录索引越界")
        values = struct.unpack_from(self.layout["format"], self.data, index * self.layout["size"])
        return dict(zip(self.layout["fields"], values))



MODES = {name: index + 1 for index, name in enumerate((
    "Coherent", "Incoherent", "SemiCoherent", "CoherentReverb", "IncoherentReverb",
    "SemiCoherentReverb", "Ray", "LightRay", "ReverbRay", "HfmReverb", "Arrivals",
    "EigenRay", "EigenArrivals"))}
ALIASES = {"LightweightRay": "LightRay", "HFMReverb": "HfmReverb",
           "EigenRayArrivals": "EigenArrivals", "ArrivalsEigenRay": "EigenArrivals"}


def supports_result(mode, frequencies, kind):
    if kind in (1, 10):
        return 1 <= mode <= 6 and frequencies == 1
    if kind in (2, 3, 9):
        return 1 <= mode <= 6
    if kind == 4:
        return 7 <= mode <= 10
    if kind == 5:
        return mode in (12, 13)
    if kind == 6:
        return mode in (11, 13)
    if kind == 7:
        return mode in (4, 5, 6, 9, 10)
    if kind == 8:
        return mode in (1, 2, 3) and frequencies > 1
    return kind == 11 and 1 <= mode <= 13


def request_context(physical):
    """只解释固定可见形状；实际声源/声线数量由结果本身给出。"""
    if not isinstance(physical, dict) or "ResultFormat" in physical:
        raise ValueError("需要原始物理对象，且不能包含 ResultFormat")
    name = physical.get("RunType", "Coherent")
    if not isinstance(name, str):
        raise ValueError("RunType 必须为字符串")
    name = ALIASES.get(name, name)
    if name not in MODES:
        raise ValueError("声学运行模式无效")
    counts = []
    for axis, key, default in (("RecvDepth", "NRz", 11), ("RecvRange", "NRr", 10)):
        value = physical.get(axis)
        if value is None and axis not in physical:
            count = default
        elif isinstance(value, list):
            count = len(value)
        elif isinstance(value, dict):
            count = value.get(key)
        else:
            raise ValueError(axis + " 必须是数组或网格对象")
        if type(count) is not int or not 1 <= count <= 0x7fffffff:
            raise ValueError(axis + " 数量必须是正整数")
        counts.append(count)
    freq = physical.get("freq", 100)
    frequencies = len(freq) if isinstance(freq, list) else 1
    mode = MODES[name]
    if not frequencies or frequencies > 0x7fffffff or (frequencies > 1 and mode > 3):
        raise ValueError("频率数量与模式不匹配")
    selected = physical.get("ResultParts")
    if "ResultParts" not in physical:
        if mode <= 3:
            selected = ["broadband_intensity" if frequencies > 1 else "tl"]
        else:
            selected = {4: ["tl", "events"], 5: ["tl", "events"], 6: ["tl", "events"],
                        7: ["rays"], 8: ["rays"], 9: ["events"], 10: ["events"],
                        11: ["arrivals"], 12: ["eigen_rays"], 13: ["arrivals", "eigen_rays"]}[mode]
    if (not isinstance(selected, list) or not selected or any(not isinstance(x, str) for x in selected)
            or len(set(selected)) != len(selected) or any(x not in KINDS for x in selected)):
        raise ValueError("ResultParts 必须是非空、无重复的已知名称数组")
    parts = sorted(KINDS[x] for x in selected)
    if any(not supports_result(mode, frequencies, kind) for kind in parts):
        raise ValueError("ResultParts 与模式不匹配")
    return {"mode": mode, "modeName": name, "frequencyCount": frequencies,
            "depthCount": counts[0], "rangeCount": counts[1], "selected": parts}


def read_records(reader, name, count):
    return FixedRecords(name, reader.take(count * RECORDS[name]["size"]), reader.deadline)


def read_ends(reader, groups):
    ends = reader.values("I", groups)
    previous = 0
    for index, end in enumerate(ends):
        if end < previous:
            raise ValueError("声学分组终点必须单调")
        previous = end
        if index % 4096 == 0:
            check_deadline(reader.deadline)
    return array("I", [0]) + ends


def positive_count(reader):
    count = reader.integer("I")
    if not 1 <= count <= 0x7fffffff:
        raise ValueError("实际数量必须为 int 可表示的正整数")
    return count


def decode_result(data, physical, deadline=None):
    check_deadline(deadline)
    context = request_context(physical)
    if len(data) > MAX_RESULT_BYTES:
        raise ValueError("声学结果超过 256 MiB")
    reader = Reader(data, deadline)
    cells = context["depthCount"] * context["rangeCount"]
    parts = []
    actual_sources = None
    for kind in context["selected"]:
        start = reader.offset
        part = {"kind": kind, "status": 0, "count": 0}
        if kind in (2, 3, 9):
            part["status"] = reader.integer("B")
            if part["status"] not in (0, 1, 2):
                raise ValueError("未知声学结果状态")
        if part["status"] == 0:
            if kind in (1, 8):
                part["count"] = cells
                part["values"] = reader.values("d" if kind == 1 else "f", cells)
                if kind == 1:
                    for index, value in enumerate(part["values"]):
                        if not math.isfinite(value):
                            raise ValueError("TL 含非有限数值")
                        if index % 4096 == 0:
                            check_deadline(deadline)
            elif kind in (2, 3):
                sources, frequencies = 1, 1
                if kind == 2:
                    sources, frequencies = positive_count(reader), positive_count(reader)
                    if frequencies != context["frequencyCount"]:
                        raise ValueError("实际频率数量与请求不一致")
                    part.update(sourceCount=sources, frequencyCount=frequencies)
                part["count"] = sources * frequencies * cells
                part["values"] = reader.values("f", part["count"] * 2)
            elif kind in (4, 5):
                if kind == 4:
                    part["sourceCount"] = positive_count(reader)
                rays = reader.integer("I")
                if kind == 4:
                    part["descriptors"] = read_records(reader, "RayDescriptor", rays)
                    for descriptor in part["descriptors"]:
                        if (not 0 <= descriptor["sourceIndex"] < part["sourceCount"]
                                or descriptor["angleIndex"] < 0 or not math.isfinite(descriptor["launchAngleDeg"])):
                            raise ValueError("声线来源或角度无效")
                else:
                    part["launchAngles"] = reader.values("d", rays)
                    if any(not math.isfinite(x) for x in part["launchAngles"]):
                        raise ValueError("本征声线角度无效")
                part["offsets"] = read_ends(reader, rays)
                part["count"] = part["offsets"][-1]
                part["records"] = read_records(reader, "RayPoint", part["count"])
            elif kind in (6, 7, 10):
                if kind == 6:
                    part["sourceCount"] = positive_count(reader)
                    groups = part["sourceCount"] * cells
                else:
                    groups = reader.integer("I")
                part["offsets"] = read_ends(reader, groups)
                part["count"] = part["offsets"][-1]
                part["records"] = read_records(reader, {6: "Arrival", 7: "Event", 10: "Collision"}[kind], part["count"])
            elif kind == 9:
                frequencies = positive_count(reader)
                if frequencies != context["frequencyCount"]:
                    raise ValueError("阵元权重频率数量与请求不一致")
                part["frequencies"] = []
                for _ in range(frequencies):
                    count = reader.integer("I")
                    part["frequencies"].append(read_records(reader, "ArrayWeight", count))
                    part["count"] += count
            elif kind == 11:
                sizes = [reader.integer("I") for _ in range(5)]
                if (any(not 1 <= x <= 0x7fffffff for x in sizes[:3] + sizes[4:])
                        or sizes[1:3] != [context["depthCount"], context["rangeCount"]]
                        or sizes[4] != context["frequencyCount"]):
                    raise ValueError("实际坐标形状与请求不一致")
                part["sourceCount"] = sizes[0]
                names = ("sourceDepths", "receiverDepths", "receiverRanges", "launchAngles", "frequencies", "weights")
                part["coordinates"] = {name: reader.values("d", count) for name, count in zip(names, sizes + sizes[4:])}
                part["count"] = sum(sizes) + sizes[4]
                for values in part["coordinates"].values():
                    if any(not math.isfinite(x) for x in values):
                        raise ValueError("实际坐标含非有限数值")
        if part.get("sourceCount") is not None:
            if actual_sources is not None and actual_sources != part["sourceCount"]:
                raise ValueError("同次结果的实际声源数量不一致")
            actual_sources = part["sourceCount"]
        part["payloadBytes"] = reader.offset - start
        parts.append(part)
    if reader.remaining():
        raise ValueError("声学结果有尾随字节或请求关联不匹配")
    check_deadline(deadline)
    return {"format": "acoustic_raw_v1", "context": context, "parts": parts}


def tl_field(result, expected_grid=None):
    fields = [part for part in result["parts"] if part["kind"] == 1 and part["status"] == 0]
    if len(fields) != 1:
        raise ValueError("结果必须包含唯一可用 TL 场")
    context = result["context"]
    shape = (context["depthCount"], context["rangeCount"])
    if expected_grid is not None and shape != tuple(expected_grid):
        raise ValueError("返回网格与请求不一致")
    return {"NRz": shape[0], "NRr": shape[1], "TLout": fields[0]["values"]}


def summarize(result):
    return {"format": result["format"], "context": result["context"], "parts": [
        {name: part[name] for name in ("kind", "status", "count", "payloadBytes")} for part in result["parts"]]}


def supported_parts(physical):
    """示例完整消费者显式选择模式支持的产物，不追加隐式求解。"""
    mode = ALIASES.get(physical.get("RunType", "Coherent"), physical.get("RunType", "Coherent"))
    if mode in MODES and MODES[mode] <= 6:
        wide = isinstance(physical.get("freq"), list) and len(physical["freq"]) > 1
        parts = ["broadband_intensity" if wide else "tl", "source_fields", "array_field", "array_weights"]
        if not wide:
            parts.append("collisions")
        if mode.endswith("Reverb"):
            parts.append("events")
    else:
        parts = {"Ray": ["rays"], "LightRay": ["rays"], "ReverbRay": ["rays", "events"],
                 "HfmReverb": ["rays", "events"], "Arrivals": ["arrivals"],
                 "EigenRay": ["eigen_rays"], "EigenArrivals": ["arrivals", "eigen_rays"]}.get(mode)
        if parts is None:
            raise ValueError("声学运行模式无效")
    return parts + ["coordinates"]
