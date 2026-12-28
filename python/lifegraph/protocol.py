"""Check an explicit callback shutdown protocol without invoking Clang."""

import json
import subprocess

from . import PROJECT_DIR


def run(args):
    binary = PROJECT_DIR / "build/lifegraph-protocol"
    if not binary.is_file():
        raise ValueError("Run ./build.sh first")
    with args.protocol.open("rb") as source:
        proc = subprocess.run([binary], stdin=source, stdout=subprocess.PIPE)
    if proc.returncode < 0:
        raise ValueError(f"Native protocol checker terminated by signal {-proc.returncode}")
    if proc.returncode:
        return proc.returncode
    result = json.loads(proc.stdout)
    if args.json:
        with args.json.open("xb") as stream:
            stream.write(proc.stdout)
    print(f"[{result['status'].upper()}] protocol · states {result['states']}")
    if result["reason"]:
        print(result["reason"])
    if result["trace"]:
        print("  trace", " -> ".join(result["trace"]))
    for first, second in result["repair"]:
        print(f"  add {first} before {second}")
    if result["replay"]:
        print(f"  replay [{result['replay'].upper()}]")
    return {"safe": 0, "unsafe": 1, "unknown": 3}[result["status"]]
