"""Generate concrete proof obligations, replay all of them with the Lean kernel."""

import re
import shutil
import subprocess
import tempfile
from dataclasses import dataclass
from itertools import product
from pathlib import Path

from lifegraph import PROJECT_DIR

IDENT = r"[A-Za-z_][A-Za-z_0-9]*"


@dataclass
class Trace:
    path: str
    steps: list
    lines: list


def first_failure(candidate, trace):
    """Diagnostic reference interpreter. Its answer alone cannot certify a trace."""
    if candidate <= 0:
        return "UNKNOWN", 0
    nonempty = {0}
    for i, step in enumerate(trace):
        match step:
            case ("copy", dst, src) if src != candidate:
                if src in nonempty:
                    nonempty.add(dst)
                else:
                    nonempty.discard(dst)
            case ("clear", dst):
                nonempty.discard(dst)
            case ("use", slot) if slot in nonempty:
                pass
            case _:
                return "UNKNOWN", i
        if nonempty == {candidate}:
            return "UNSAFE", i
    return "SAFE", None


def classify(candidate, trace):
    return first_failure(candidate, trace)[0]


def parse(text, candidate):
    rows = text.splitlines()
    if not rows or not rows[0].startswith("slots "):
        raise ValueError("missing slots declaration")
    slots = rows.pop(0).split()[1:]
    if not (
        2 <= len(slots) <= 64
        and len(set(slots)) == len(slots)
        and all(re.fullmatch(IDENT, x) for x in slots)
        and candidate in slots[1:]
    ):
        raise ValueError("the candidate must be a field distinct from the initial owner")
    paths = []
    flags = None
    valuations = set()
    for row in rows:
        words = row.split()
        if len(words) == 2 and words[0] == "path":
            pairs = [] if words[1] == "-" else words[1].split(",")
            if not all(re.fullmatch(IDENT + "=[01]", p) for p in pairs):
                raise ValueError("invalid path condition")
            names = tuple(p[:-2] for p in pairs)
            if flags is None:
                flags = names
            if flags != names or len(set(names)) != len(names) or len(names) > 6:
                raise ValueError("inconsistent path parameters")
            valuations.add(tuple(int(p[-1]) for p in pairs))
            paths.append(Trace(words[1], [], []))
            continue
        if not paths or not words or len(words) != {"copy": 4, "use": 3, "clear": 3}.get(words[0]):
            raise ValueError("unknown trace event")
        ids = tuple(slots.index(w) for w in words[1:-1])
        if not words[-1].isdigit() or len(paths[-1].steps) >= 128:
            raise ValueError("invalid source location or more than 128 steps")
        paths[-1].steps.append((words[0], *ids))
        paths[-1].lines.append(int(words[-1]))
    if (
        flags is None
        or valuations != set(product((0, 1), repeat=len(flags)))
        or len(valuations) != len(paths)
    ):
        raise ValueError("incomplete coverage of Boolean arguments")
    implicit = None
    for t in paths:
        n = len(slots)
        suffix = t.steps[-n:]
        if (
            len(suffix) != n
            or t.lines[-n:] != [0] * n
            or 0 in t.lines[:-n]
            or sorted(suffix) != [("clear", j) for j in range(n)]
            or (implicit is not None and implicit != suffix)
        ):
            raise ValueError("all fields must be cleared in the same order at scope exit")
        implicit = suffix
    return slots, paths


def certificate(slots, candidate, paths):
    # No C++ tokens enter Lean expressions. Labels in comments were checked in parse.
    c = slots.index(candidate)
    code = [
        (PROJECT_DIR / "formal/Check.lean").read_text(),
        "open Life",
        "set_option maxRecDepth 8192",
        "-- " + " ".join(f"{i}={n}" for i, n in enumerate(slots)),
    ]
    failures = []
    for i, t in enumerate(paths):
        # A fresh, unused candidate models the unmodified program. Refuse an
        # invalid source even when it would fail after an earlier divergence.
        if classify(len(slots), t.steps) != "SAFE":
            raise ValueError(f"{t.path} · null pointer access in the original model")
        status, at = first_failure(c, t.steps)
        if status == "UNKNOWN" or any(op[0] == "copy" and op[2] == c for op in t.steps):
            raise ValueError(f"{t.path} · copying from the candidate field is unsupported")
        steps = ", ".join("Op." + " ".join(map(str, op)) for op in t.steps)
        code += [
            f"-- {t.path}",
            f"def path{i} : List Op := [{steps}]",
            f"theorem original{i} : Life.Spec {len(slots)} path{i} := "
            f"(Life.check_iff _ _).mp (by decide)",
        ]
        if status == "UNSAFE":
            failures.append((t, at))
            # In addition to refuting Spec, certify the exact counterexample
            # prefix. Singleton [c] means the raw slot alone remains occupied.
            code += [
                f"theorem witness{i} : Life.run [0] (path{i}.take {at + 1}) = [{c}] := by decide"
            ]
            code += [
                f"theorem rejected{i} : ¬ Life.Spec {c} path{i} := "
                f"(Life.check_false_iff _ _).mp (by decide)"
            ]
        else:
            code += [
                f"theorem verified{i} : Life.Spec {c} path{i} := "
                f"(Life.check_iff _ _).mp (by decide)"
            ]
    # Require a positive end marker too. A missing/failed tool cannot
    # accidentally supply a verdict just by returning status 0.
    code.append("#check Life.transformed_uses_valid")
    code.append('#eval ("lifegraph" ++ "-checked")')
    return "\n".join(code) + "\n", failures


def replay(code):
    local = PROJECT_DIR / ".deps/lean-4.12.0-linux/bin/lean"
    lean = str(local) if local.is_file() else shutil.which("lean")
    if not lean:
        raise ValueError("verification requires Lean 4.12.0")
    with tempfile.TemporaryDirectory() as work:
        (Path(work) / "Certificate.lean").write_text(code)
        check = subprocess.run(
            [lean, "-DwarningAsError=true", "Certificate.lean"],
            cwd=work,
            text=True,
            capture_output=True,
            timeout=90,
        )
        if check.returncode or "lifegraph-checked" not in check.stdout or "sorryAx" in check.stdout:
            raise ValueError(
                "Lean could not verify the certificate\n" + (check.stdout + check.stderr)[:1500]
            )


def verify(text, candidate, output=None):
    try:
        slots, paths = parse(text, candidate)
        code, failures = certificate(slots, candidate, paths)
        replay(code)
        if output:
            with open(output, "x") as out:
                out.write(code)
    except (OSError, ValueError, subprocess.TimeoutExpired) as exc:
        print("[UNKNOWN]", exc)
        return 3
    print(f"Lean · {len(paths)} paths checked · field {candidate} · one resource")
    if failures:
        t, i = min(failures, key=lambda f: f[1])
        print(
            f"[MODEL UNSAFE] The object would be destroyed earlier on {len(failures)} of {len(paths)} paths."
        )
        print("Counterexample ·", t.path)
        for step, line in zip(t.steps[: i + 1], t.lines):
            print(" ", line or "scope exit", step[0], *(slots[j] for j in step[1:]))
        print("Only one owner remains in the original model ·", candidate)
    else:
        print(
            "[MODEL SAFE] Object liveness matches after each step. All modeled accesses are valid."
        )
    print(
        "Lean checked only the traces. Their correspondence to the source program remains unproven."
    )
    return int(bool(failures))
