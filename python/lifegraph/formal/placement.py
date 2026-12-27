"""Replay a finite layout witness in Lean, independently of its allocator."""

import json
import subprocess
from pathlib import Path

from lifegraph import PROJECT_DIR

from .verify import replay


def _integer(x, signed=False):
    if type(x) is not int or (not signed and x < 0):
        raise ValueError("expected an integer" if signed else "expected a nonnegative integer")
    return x


def _intern(table, name):
    if type(name) is not str or not name.strip():
        raise ValueError("expected a nonempty name")
    return table.setdefault(name, len(table))


def _certificate(rows):
    if not isinstance(rows, (list, tuple)):
        raise ValueError("expected a list of placements")
    keys, regions, terms = {}, {}, []
    for row in rows:
        if not isinstance(row, dict) or not isinstance(row.get("uses"), (list, tuple)):
            raise ValueError("expected a placement record with a uses array")
        # Preserve equal names as equal keys so that Lean checks uniqueness.
        # Only numbers enter the statement. Labels are JSON-escaped comments.
        fields = [
            _intern(keys, row["id"]),
            _integer(row["start"], True),
            _integer(row["end"], True),
            [_integer(t, True) for t in row["uses"]],
            _integer(row["size"]),
            _integer(row["align"]),
            _integer(row["offset"]),
            _intern(regions, row["region"]),
            _integer(row["capacity"]),
            _integer(row["base_align"]),
            _integer(row["owner_start"], True),
            _integer(row["owner_end"], True),
        ]
        terms.append("⟨" + ", ".join(map(str, fields)) + "⟩")
    return "\n".join(
        [
            (PROJECT_DIR / "formal" / "Placement.lean").read_text(encoding="utf-8"),
            "open Placement",
            "set_option maxRecDepth 8192",
            "set_option maxHeartbeats 2000000",
            "-- keys " + json.dumps(keys, ensure_ascii=True),
            "-- regions " + json.dumps(regions, ensure_ascii=True),
            "def placementRows : List Row := [" + ",\n".join(terms) + "]",
            "theorem placement_feasible : Feasible placementRows := by decide",
            "#print axioms placement_feasible",
            '#eval ("lifegraph" ++ "-checked")',
            "",
        ]
    )


def verify(rows, certificate=None):
    """Check bounds, uses and non-overlap of the supplied rows in a fresh kernel."""
    try:
        code = _certificate(rows)
        replay(code)
        if certificate is not None:
            with Path(certificate).open("x", encoding="utf-8") as out:
                out.write(code)
    except (OSError, KeyError, TypeError, ValueError, subprocess.TimeoutExpired) as exc:
        return {"status": "UNKNOWN", "reason": str(exc)}
    return {"status": "PROVED"}
