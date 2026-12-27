"""Certify a finite set of single-resource traces against simultaneous demotion."""

import json
import subprocess
from pathlib import Path

from lifegraph import PROJECT_DIR

from .verify import replay


def _token(name):
    if not isinstance(name, str) or not name.strip():
        raise ValueError("hold name must be a nonempty string")
    return str(name)


def _encode(paths, remove):
    if not isinstance(paths, (tuple, list)) or not paths:
        raise ValueError("expected a nonempty list of paths")
    if not isinstance(remove, (set, frozenset, list, tuple)):
        raise ValueError("expected a collection of hold names")
    removed = {_token(t) for t in remove}
    ids = {}
    encoded = []
    failures = {}
    for i, trace in enumerate(paths):
        if not isinstance(trace, (tuple, list)):
            raise ValueError(f"path {i} must be a list of events")
        active = set()
        ops = []
        for j, event in enumerate(trace):
            where = f"path {i}, step {j}"
            if not isinstance(event, (tuple, list)) or len(event) != 2:
                raise ValueError(f"{where} · expected an (operation, name) pair")
            op, token = event
            token = _token(token)
            if not isinstance(op, str) or op not in ("acquire", "release", "use"):
                raise ValueError(f"{where} · unknown operation")
            if op == "acquire":
                if token in active:
                    raise ValueError(f"{where} · hold {token} is already active")
                if j and not active:
                    raise ValueError(f"{where} · resource already destroyed")
                active.add(token)
            elif token not in active:
                raise ValueError(f"{where} · hold {token} is inactive")
            elif op == "release":
                active.remove(token)
            if active and active <= removed:
                failures.setdefault(i, j)
            ops.append(f"Op.{op} {ids.setdefault(token, len(ids))}")
        encoded.append(", ".join(ops))
    if removed - ids.keys():
        raise ValueError("unknown holds · " + ", ".join(sorted(removed - ids.keys())))
    return ids, sorted(ids[name] for name in removed), encoded, failures


def _certificate(ids, removed, encoded, failures):
    # Only numbers and fixed opcodes enter the propositions. Keep arbitrary
    # user labels in one ASCII comment, even when they contain line breaks.
    code = [
        (PROJECT_DIR / "formal" / "Holds.lean").read_text(encoding="utf-8"),
        "open Holds",
        "set_option maxRecDepth 8192",
        "-- tokens " + json.dumps(ids, ensure_ascii=True),
        f"def removed : List Nat := {removed}",
    ]
    for i, ops in enumerate(encoded):
        code.extend(
            [
                f"def path{i} : List Op := [{ops}]",
                f"theorem original{i} : Spec [] path{i} := (check_iff _ _).mp (by decide)",
            ]
        )
        if i not in failures:
            code.append(
                f"theorem verified{i} : Spec removed path{i} := (check_iff _ _).mp (by decide)"
            )
            continue
        j = failures[i]
        code.extend(
            [
                f"theorem rejected{i} : ¬ Spec removed path{i} := (check_false_iff _ _).mp (by decide)",
                f"theorem before{i} : Spec removed (path{i}.take {j}) := (check_iff _ _).mp (by decide)",
                f"def afterStep{i} := run initial (path{i}.take {j + 1})",
                f"theorem witness{i} : Live [] afterStep{i} ∧ ¬ Live removed afterStep{i} := "
                "(witness_iff _ _).mp (by decide)",
            ]
        )
    code.extend(["#check Holds.valid_use", '#eval ("lifegraph" ++ "-checked")'])
    return "\n".join(code) + "\n"


def check(paths, remove, certificate=None):
    """Check all given paths, returning zero-based path and step on a mismatch.

    Only the first acquire creates the resource. Tokens stay active until a
    matching release. No implicit releases are added at the end of a path.
    """
    try:
        ids, removed, encoded, failures = _encode(paths, remove)
        code = _certificate(ids, removed, encoded, failures)
        replay(code)
        if certificate is not None:
            with Path(certificate).open("x", encoding="utf-8") as out:
                out.write(code)
    except (OSError, ValueError, TypeError, subprocess.TimeoutExpired) as exc:
        return {"status": "UNKNOWN", "reason": str(exc)}
    if failures:
        i = min(failures, key=failures.get)
        return {"status": "REFUTED", "witness": {"path": i, "step": failures[i]}}
    return {"status": "PROVED"}
