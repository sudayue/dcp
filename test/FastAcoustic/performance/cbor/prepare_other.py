"""构建真实生产CBOR的TL、多结果、声线点和Arrival隔离对照。"""
from pathlib import Path
import hashlib
import json
import os
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[4]
SOURCE = Path(__file__).resolve().parent
BASE = Path(sys.argv[1]).resolve() if len(sys.argv) > 1 else ROOT / "build/verification/cbor-phase1-20261105/production"
DEST = BASE / "other"
DEST.mkdir(exist_ok=True)
event = (SOURCE / "EventGate.cpp").read_text()
prefix = event[:event.index('#include "EventFields.h"')]
(DEST / "OtherSupport.h").write_text(prefix + "\n}\n")
settings = json.loads((BASE / "build-settings.json").read_text())
flags = settings["consumer_flags"] + ["-I" + str(DEST)]
command = ["g++", *flags, str(SOURCE / "OtherGate.cpp"), *settings["production_objects"], *settings["libs"], settings["tiny"],
           "-pthread", "-o", str(DEST / "other-gate")]
cpus = ",".join(str(x) for x in sorted(os.sched_getaffinity(0)) if x != 0)
with (DEST / "compile.log").open("w") as log:
    subprocess.run(["taskset", "-c", cpus, *command], cwd=ROOT, check=True, stdout=log, stderr=subprocess.STDOUT)
(DEST / "compile-commands.json").write_text(json.dumps([command], indent=2) + "\n")
manifest = json.loads((BASE / "frozen-manifest.json").read_text())
for path in [SOURCE / "OtherGate.cpp", SOURCE / "prepare_other.py", DEST / "OtherSupport.h"]:
    manifest["sha256"][str(path.relative_to(ROOT))] = hashlib.sha256(path.read_bytes()).hexdigest()
(DEST / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")
print("生产补充场景对照编译完成", DEST / "other-gate")
