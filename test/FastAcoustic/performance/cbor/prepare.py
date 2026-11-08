"""从不可变Git快照构建raw基线，与当前生产CBOR输出建立隔离性能对照。"""
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import hashlib
import json
import io
import os
import shutil
import subprocess
import sys
import tarfile

ROOT = Path(__file__).resolve().parents[4]
SOURCE = Path(__file__).resolve().parent
BASE = ROOT / "build/verification/cbor-phase1-20261105"
DEST = Path(sys.argv[1]).resolve() if len(sys.argv) > 1 else BASE / "production"
DEST.mkdir(parents=True, exist_ok=True)
cpus = ",".join(str(x) for x in sorted(os.sched_getaffinity(0)) if x != 0)
ARCHIVE = BASE / "raw-baseline"
if not (ARCHIVE / "resources/fastaf/AcousticResultFormat.h").is_file():
    ARCHIVE.mkdir(parents=True, exist_ok=True)
    archived = subprocess.check_output(["git", "archive", "--format=tar", "b89bf3d9", "resources/fastaf",
        "src/plugins/FastAcoustic/AcousticResultCodec.cpp", "src/plugins/FastAcoustic/AcousticResultCodec.h",
        "test/FastAcoustic/reference/Request.json", "docs/dar1-layout.json"], cwd=ROOT)
    with tarfile.open(fileobj=io.BytesIO(archived)) as archive:
        archive.extractall(ARCHIVE, filter="data")
# 按Git blob核对归档，防止以可变目录名冒充不可变基线。
listing = subprocess.check_output(["git", "ls-tree", "-rz", "--full-tree", "b89bf3d9", "resources/fastaf",
    "src/plugins/FastAcoustic/AcousticResultCodec.cpp", "src/plugins/FastAcoustic/AcousticResultCodec.h",
    "docs/dar1-layout.json"], cwd=ROOT)
archive_files = []
for entry in listing.split(b"\0"):
    if not entry:
        continue
    metadata, name = entry.split(b"\t", 1)
    path = ARCHIVE / name.decode()
    data = path.read_bytes()
    digest = hashlib.sha1(b"blob " + str(len(data)).encode() + b"\0" + data).hexdigest()
    if digest != metadata.split()[2].decode():
        raise RuntimeError("封存Git基线已变化：" + str(path))
    archive_files.append(path)
TINY = list((BASE / "conan-home/p/b").glob("tiny*/p/lib/libtinycbor.a"))
if not TINY:
    env = dict(os.environ, CONAN_HOME=str(BASE / "conan-home"))
    conan = shutil.which("conan") or "/home/ss/.local/bin/conan"
    if not (BASE / "conan-home/profiles/default").is_file():
        subprocess.run([conan, "profile", "detect"], env=env, cwd=ROOT, check=True)
    with (DEST / "dependency.log").open("w") as log:
        subprocess.run(["taskset", "-c", cpus, conan, "install", "--requires=tinycbor/0.6.0", "-of=" + str(BASE / "deps"),
            "-s", "build_type=Release", "-o", "tinycbor/*:shared=False", "-o", "tinycbor/*:fPIC=True",
            "--build=missing", "-g", "CMakeDeps", "-g", "CMakeToolchain", "-c", "tools.build:jobs=2",
            "-c", "tools.cmake.cmaketoolchain:user_presets="], env=env, cwd=ROOT,
            check=True, stdout=log, stderr=subprocess.STDOUT)
    TINY = list((BASE / "conan-home/p/b").glob("tiny*/p/lib/libtinycbor.a"))
if len(TINY) != 1:
    raise RuntimeError("隔离TinyCBOR 0.6.0静态包不唯一")
tiny = TINY[0]
eigen = list((ROOT / ".offline-env/conan-home-v2/p/b").glob("eigen*/p/include"))
nlohmann = list((ROOT / ".offline-env/conan-home-v2/p/b").glob("nlohm*/p/include"))
if len(eigen) != 1 or len(nlohmann) != 1:
    raise RuntimeError("离线Eigen/nlohmann依赖不唯一")
common = ["-DJSON_HAS_CPP_11=1", "-DJSON_HAS_CPP_14=1", "-DJSON_HAS_CPP_17=1",
          "-DJSON_HAS_RANGES=0", "-DJSON_HAS_THREE_WAY_COMPARISON=0",
          "-isystem", str(eigen[0]), "-isystem", str(nlohmann[0]),
          "-m64", "-O3", "-DNDEBUG", "-std=c++17", "-fPIC"]
legacy = ["-Dfast_acoustic_result=raw_benchmark_result",
          "-DFastAcousticOutputOptions=RawFastAcousticOutputOptions",
          "-DFastAcousticRunStatistics=RawFastAcousticRunStatistics"]
def includes(tree):
    model = tree / "resources/fastaf"
    return ["-I" + str(model / "src" / part) for part in ("algorithm", "module", "util")] + [
        "-isystem", str(model), "-isystem", str(model / "include"),
        "-I" + str(tree / "src/plugins/FastAcoustic")]
raw_flags = common + includes(ARCHIVE) + legacy
current_flags = common + includes(ROOT) + ["-Wall", "-Wextra", "-Werror",
    "-I" + str(tiny.parent.parent / "include"), "-I" + str(DEST), "-I" + str(SOURCE)]
build = DEST / "raw-build"
build.mkdir(exist_ok=True)
commands = []
def compile_one(item):
    source, target, flags = item
    command = ["g++", *flags, "-c", str(source), "-o", str(target)]
    commands.append(command)
    # CPU0专用于正式采样；编译始终排除。
    if not source.is_relative_to(ARCHIVE) or not target.exists() or target.stat().st_mtime < source.stat().st_mtime:
        result = subprocess.run(["taskset", "-c", cpus, *command], cwd=ROOT, capture_output=True, text=True)
        if result.returncode:
            raise RuntimeError("编译失败：" + str(source) + "\n" + result.stderr)
    return target
old = ARCHIVE / "resources/fastaf"
source_groups = {
    "core": sorted(x for x in old.rglob("*.cpp") if x.name != "AcousticResultFormat.cpp"),
    "format": [old / "AcousticResultFormat.cpp"],
    "result_codec": [ARCHIVE / "src/plugins/FastAcoustic/AcousticResultCodec.cpp"]}
libs = []
with ThreadPoolExecutor(max_workers=2) as workers:
    for group, sources in source_groups.items():
        flags = [("-std=c++20" if value == "-std=c++17" else value) for value in raw_flags] if group == "result_codec" else raw_flags
        jobs = [(source, build / (str(source.relative_to(ARCHIVE)).replace("/", "_") + ".o"), flags) for source in sources]
        objects = list(workers.map(compile_one, jobs))
        lib = build / ("libdcp_fast_acoustic_" + group + ".a")
        subprocess.run(["ar", "rcs", str(lib), *map(str, objects)], check=True)
        libs.append(str(lib))
# 原核代码在快照与生产树之间逐文件一致，双方共享同一原核对象，不重复链接实现。
native_differences = []
for source in source_groups["core"]:
    if source.name == "FastAcousticOutput.cpp":
        continue
    current = ROOT / source.relative_to(ARCHIVE)
    if source.read_bytes() != current.read_bytes():
        native_differences.append(str(current.relative_to(ROOT)))
if native_differences:
    raise RuntimeError("原核已变化，不能共享基线原核：" + str(native_differences))
subprocess.run([sys.executable, str(SOURCE / "generate_event.py"), str(DEST / "EventFields.h")], check=True)
layout = json.loads((ARCHIVE / "docs/dar1-layout.json").read_text())["records"]["Event"]["fields"]
tags = {"i32": 78, "u8": 64, "f32": 85, "f64": 86}
names = "#include <array>\n#include <string_view>\n#include <cstdint>\n"
names += "constexpr std::array<std::string_view, 40> kEventColumnNames{" + ",".join(json.dumps(name) for name, kind in layout) + "};\n"
names += "constexpr std::array<std::uint64_t, 40> kEventColumnTags{" + ",".join(str(tags[kind]) for name, kind in layout) + "};\n"
(DEST / "EventColumnNames.h").write_text(names)
output = DEST / "production-output.o"
reader = DEST / "production-reader.o"
bridge = DEST / "production-bridge.o"
cxx20 = [("-std=c++20" if value == "-std=c++17" else value) for value in current_flags]
for source, target, flags in [
        (ROOT / "resources/fastaf/FastAcousticOutput.cpp", output, current_flags),
        (ROOT / "src/plugins/FastAcoustic/AcousticResultCbor.cpp", reader, cxx20),
        (SOURCE / "ProductionBridge.cpp", bridge, cxx20)]:
    compile_one((source, target, flags))
consumer_flags = common + includes(ARCHIVE) + legacy + ["-Wall", "-Wextra", "-Werror",
    "-I" + str(tiny.parent.parent / "include"), "-I" + str(DEST), "-I" + str(SOURCE)]
consumer_flags = [("-std=c++20" if value == "-std=c++17" else value) for value in consumer_flags]
command = ["g++", *consumer_flags, str(SOURCE / "EventGate.cpp"), str(bridge), str(output), str(reader),
           *libs, str(tiny), "-pthread", "-o", str(DEST / "event-gate")]
commands.append(command)
with (DEST / "compile.log").open("w") as log:
    subprocess.run(["taskset", "-c", cpus, *command], cwd=ROOT, check=True, stdout=log, stderr=subprocess.STDOUT)
(DEST / "compile-commands.json").write_text(json.dumps(commands, indent=2) + "\n")
(DEST / "build-settings.json").write_text(json.dumps({
    "consumer_flags": consumer_flags, "production_objects": list(map(str, [bridge, output, reader])),
    "libs": libs, "tiny": str(tiny), "baseline": "b89bf3d9", "backend": "production",
    "compiler": subprocess.check_output(["g++", "--version"], text=True).splitlines()[0]}, indent=2) + "\n")
files = [SOURCE / name for name in ("EventGate.cpp", "generate_event.py", "prepare.py", "ProductionBridge.h", "ProductionBridge.cpp")]
files += list((ROOT / "resources/fastaf").glob("*.h"))
files += archive_files
files += [ROOT / "resources/fastaf/FastAcousticOutput.cpp", ROOT / "src/plugins/FastAcoustic/AcousticResultCbor.cpp",
          ROOT / "src/plugins/FastAcoustic/AcousticResultCbor.h", DEST / "EventFields.h", DEST / "EventColumnNames.h",
          *map(Path, libs), output, reader, bridge, tiny]
manifest = {"baseline": "b89bf3d9", "backend": "production", "sha256": {
    str(path.relative_to(ROOT)): hashlib.sha256(path.read_bytes()).hexdigest() for path in files}}
(DEST / "frozen-manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")
print("真实生产CBOR隔离性能桥已编译：", DEST / "event-gate")
