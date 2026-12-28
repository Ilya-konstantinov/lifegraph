"""Reconcile both count profiles and a missing effect against the independent inventory."""

import json
import subprocess
import tempfile
from collections import Counter
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
DB = ROOT / "build/public/project-leveldb"
TREE = ROOT / "build/public/leveldb-1.23"
WORK = Path(tempfile.mkdtemp(prefix="core-leveldb-", dir=ROOT / "build"))
EXPECTED = Counter(
    tuple(row) for row in json.loads((ROOT / "benchmarks/leveldb_sites.json").read_text())
)
protected = ROOT / "benchmarks/leveldb-protected.json"


def scan(name, profile, prove=False):
    dest = WORK / f"{name}.json"
    command = [
        ROOT / "lifegraph",
        "--core",
        "--project",
        DB,
        "--contracts",
        profile,
        "--json",
        dest,
    ]
    if prove:
        command.extend(["--cert-dir", WORK / "proofs"])
    with (WORK / f"{name}.log").open("w") as stream:
        subprocess.run(command, check=True, stdout=stream)
    report = json.loads(dest.read_text())
    assert report["units"] == len(json.loads((DB / "compile_commands.json").read_text()))
    assert not report["skipped"] and not report["conflicting_functions"]
    counts = report["counts"]
    sites = Counter()
    for site in counts["sites"]:
        source, line, _ = site["location"].rsplit(":", 2)
        key = (
            str(Path(source).relative_to(TREE)),
            int(line),
            site["resource"].split("::")[-1],
            site["callee"].split("::")[-1],
        )
        sites[key] += 1
    assert sites == EXPECTED, (sites - EXPECTED, EXPECTED - sites)
    assert Counter(s["kind"] for s in counts["sites"]) == {"acquire": 17, "release": 19}
    selected = [m for m in counts["models"] if m["remove"]]
    if prove:
        assert len(selected) == 1
        item = selected[0]
        assert item["name"] == "leveldb::DBImpl::GetApproximateSizes"
        assert item["proof"]["status"] == "PROVED" and Path(item["proof"]["certificate"]).is_file()
        assert {loc.rsplit(":", 2)[1] for loc in item["remove"]} == {"1453", "1464"}
    else:
        assert not selected, selected
    print(name, len(sites), "operations,", len(selected), "joint edits", flush=True)
    return counts


print(WORK, flush=True)
scan("base", ROOT / "benchmarks/leveldb-1.23.json")
scan("protected", protected, prove=True)
changed = json.loads(protected.read_text())
changed["protected"][0]["preserves"].remove("leveldb::VersionSet::ApproximateOffsetOf")
missing = WORK / "missing-effect.json"
missing.write_text(json.dumps(changed))
result = scan("negative", missing)
blocked = [m for m in result["models"] if m["name"].endswith("::GetApproximateSizes")]
assert len(blocked) == 1 and "ApproximateOffsetOf" in blocked[0]["reason"]
