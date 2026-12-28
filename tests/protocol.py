"""End-to-end tests for the standalone callback protocol checker."""

import json
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SAMPLE = ROOT / "examples/protocol.json"


def run(path, code, *args):
    proc = subprocess.run(
        [ROOT / "lifegraph", "--protocol", path, *args],
        capture_output=True,
        text=True,
        timeout=10,
    )
    assert proc.returncode == code, proc
    return proc


with tempfile.TemporaryDirectory() as tmp:
    path = Path(tmp) / "model.json"
    output = Path(tmp) / "result.json"
    baseline = run(SAMPLE, 1, "--json", output)
    result = json.loads(output.read_text())
    assert "[UNSAFE]" in baseline.stdout and "replay [SAFE]" in baseline.stdout
    assert result["status"] == "unsafe" and result["reason"] == "field_in_use"
    assert result["trace"] == ["enter", "disconnect", "drop_cache"]
    assert result["repair"] == [["join", "drop_cache"]] and result["replay"] == "safe"
    run(SAMPLE, 2, "--json", output)
    assert json.loads(output.read_text()) == result

    # Independently replay the suggested edges using the same public interface.
    model = json.loads(SAMPLE.read_text())
    model["before"].extend(result["repair"])
    path.write_text(json.dumps(model))
    assert "[SAFE]" in run(path, 0).stdout

    path.write_text(json.dumps(dict(model, max_states=1)))
    limited = Path(tmp) / "limited.json"
    assert "[UNKNOWN]" in run(path, 3, "--json", limited).stdout
    report = json.loads(limited.read_text())
    assert report["states"] == 1 and report["reason"] == "state_limit"
    assert not report["repair"] and not report["replay"]

    for extra in (["--core"], ["--project", "."], ["example.cpp"], ["--", "-DTEST"]):
        run(SAMPLE, 2, *extra)
    invalid_output = Path(tmp) / "invalid.json"
    for invalid in (
        dict(model, max_states=True),
        dict(model, max_states=0),
        dict(model, bfore=[]),
        dict(model, before=[["join", "finish", "free"]]),
        dict(model, before=[["join", "typo"]]),
        dict(model, before=[["leave", "enter"]]),
        dict(model, events=[{"id": "s", "kind": "stop", "uses": []}]),
        dict(model, events=[{"id": "s", "kind": "stop", "kindd": "drain"}]),
        dict(model, events=[{"id": "s", "kind": "typo"}]),
    ):
        path.write_text(json.dumps(invalid))
        assert run(path, 2, "--json", invalid_output).stderr
        assert not invalid_output.exists()
    for malformed in (
        '{"events":[], "events":[]}',
        '{"events":[{"kind":"stop","id":"x","id":"y"}]}',
    ):
        path.write_text(malformed)
        assert "duplicate JSON key" in run(path, 2).stderr
    path.write_text(json.dumps(model) + "{}")
    run(path, 2)

print("callback protocol CLI regressions passed")
