"""Kernel replay of exported core coverage and rejection of malformed plans."""

import json
import subprocess
import sys
import tempfile
from pathlib import Path

root = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(root / "python"))
from lifegraph.formal.owners import verify

with tempfile.TemporaryDirectory() as work:
    folder = Path(work)
    cert = folder / "Owners.lean"
    out = folder / "core.json"
    cmd = [root / "lifegraph", "--core", "--project", root / "examples/core", "--certificate", cert]
    result = subprocess.run([*cmd, "--json", out], capture_output=True, text=True, check=True)
    data = json.loads(out.read_text())
    plan = data["plan"]
    assert data["coverage"]["status"] == "PROVED" and "[PROVED]" in result.stdout
    assert plan["kept"] and plan["borrowed"] and plan["requirements"]
    original = cert.read_bytes()
    assert b"owners_cover" in original and b"preview" not in original

    # Both forged plans keep the CHECKED tag. The first is a partition that misses
    # a requirement; the second covers every requirement but repeats a site.
    sites = list(plan["labels"])
    for forged in [
        dict(plan, kept=[], borrowed=sites),
        dict(plan, kept=sites),
        dict(plan, borrowed=[]),
        dict(plan, requirements=[[]]),
        dict(plan, requirements=[["unknown"]]),
        dict(plan, replayed=False),
        dict(plan, status="UNKNOWN"),
    ]:
        dest = folder / "invalid.lean"
        assert verify(forged, dest)["status"] == "UNKNOWN" and not dest.exists()

    assert subprocess.run(cmd, capture_output=True).returncode == 2
    assert verify(plan, cert)["status"] == "UNKNOWN"
    assert cert.read_bytes() == original
    same = folder / "collision"
    assert subprocess.run([*cmd[:-1], same, "--json", same], capture_output=True).returncode == 2
    assert not same.exists()
    missing = folder / "missing" / "out.lean"
    failed = subprocess.run([*cmd[:-1], missing], text=True, capture_output=True)
    assert failed.returncode == 3 and "[UNKNOWN]" in failed.stdout
    assert not missing.exists()
print("Core Lean coverage: CLI, partition, uncovered clauses, replay, and output protection passed")
