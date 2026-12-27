"""Enumerate finite, sequentially consistent models of strong ownership.

Every initial field owns a distinct generation. Atomic 'transfer src dst'
moves that hold to an empty field. 'replace field' drops the previous hold
(if any) and installs a fresh generation. 'drop field' only drops a hold.
'acquire field token' pins the current generation until 'release token';
'use token' observes it. Tokens are globally unique, including when another
thread releases them. lock/unlock model non-recursive, named mutexes only.
The schedules are generated here. Lean checks the projected traces, not
schedule coverage, synchronization in C++, or the supplied assumptions.
"""

import argparse
import json
from pathlib import Path

from lifegraph.formal.holds import check


def _require(ok, reason):
    if not ok:
        raise ValueError(reason)


def _modelspec(model):
    _require(
        isinstance(model, dict) and model.get("complete") is True,
        "finite model must be marked complete",
    )
    _require(
        not (model.keys() - {"initial", "remove", "threads", "complete", "assumptions"}),
        "unknown model parameter",
    )
    for key in ("initial", "remove", "assumptions"):
        items = model.get(key)
        _require(
            isinstance(items, list)
            and items
            and all(isinstance(x, str) and x.strip() for x in items)
            and len(set(items)) == len(items),
            f"check {key}",
        )
    threads = model.get("threads")
    _require(isinstance(threads, dict) and threads, "no threads specified")
    program, acquired, released = {}, set(), set()
    arity = dict(lock=1, unlock=1, acquire=2, use=1, release=1, transfer=2, replace=1, drop=1)
    for name, actions in threads.items():
        _require(
            isinstance(name, str) and name.strip() and isinstance(actions, list) and actions,
            "invalid thread",
        )
        program[name] = []
        locks = set()
        for line in actions:
            words = line.split() if isinstance(line, str) else []
            _require(words and len(words) - 1 == arity.get(words[0]), f"invalid operation {line!r}")
            op, key, *rest = words
            if op == "lock":
                _require(key not in locks, f"mutex {key} already locked")
                locks.add(key)
            elif op == "unlock":
                _require(key in locks, f"unlock without a matching lock on {key}")
                locks.remove(key)
            elif op in ("acquire", "release"):
                tokens = acquired if op == "acquire" else released
                token = words[-1]
                _require(
                    not token.startswith("@") and token not in tokens, f"invalid token {token}"
                )
                tokens.add(token)
            program[name].append(words)
        _require(not locks, f"missing unlock in {name}")
    _require(
        acquired == released and set(model["remove"]) <= acquired,
        "unmatched acquire/release operations or unknown candidate",
    )
    _require(sum(map(len, program.values())) <= 100, "model exceeds 100 operations")
    return program


def _schedules(program):
    # No partial-order reduction. Count every schedule even when multiple
    # schedules project to identical traces for the ownership checker.
    positions = dict.fromkeys(program, 0)
    held, schedule = set(), []
    budget = 100000

    def walk():
        nonlocal budget
        budget -= 1
        _require(budget >= 0, "schedule exploration budget exhausted")
        finished, progressed = True, False
        for thread, code in program.items():
            pos = positions[thread]
            if pos == len(code):
                continue
            finished = False
            words = code[pos]
            op, key = words[:2]
            if op == "lock" and key in held:
                continue
            progressed = True
            if op == "lock":
                held.add(key)
            elif op == "unlock":
                held.remove(key)
            schedule.append((thread, words))
            positions[thread] += 1
            yield from walk()
            positions[thread] -= 1
            schedule.pop()
            if op == "lock":
                held.remove(key)
            elif op == "unlock":
                held.add(key)
        if finished:
            yield schedule.copy()
        elif not progressed:
            raise ValueError("possible deadlock")

    yield from walk()


def _project(initial, schedule):
    fields, pins, traces = {}, {}, {}

    def fresh(field, event):
        generation = "@" + str(len(traces))
        fields[field] = generation
        traces[generation] = [("acquire", generation, event)]

    for field in initial:
        fresh(field, -1)
    for i, (_, words) in enumerate(schedule):
        op, key = words[:2]
        if op == "acquire":
            _require(key in fields, f"acquire on empty field {key}")
            token = words[2]
            pins[token] = fields[key]
            traces[fields[key]].append((op, token, i))
        elif op in ("release", "use"):
            _require(key in pins, f"inactive token {key}")
            traces[pins[key]].append((op, key, i))
            if op == "release":
                del pins[key]
        elif op == "transfer":
            dst = words[2]
            _require(key in fields and dst not in fields, f"invalid transfer {key} → {dst}")
            fields[dst] = fields.pop(key)
        elif op in ("replace", "drop"):
            if key in fields:
                old = fields.pop(key)
                traces[old].append(("release", old, i))
            if op == "replace":
                fresh(key, i)
    return traces.values()


def analyze(model, certificate=None):
    """Report only on complete models. An invalid original path is UNKNOWN."""
    try:
        program = _modelspec(model)
        paths = {}
        for count, schedule in enumerate(_schedules(program), 1):
            for trace in _project(model["initial"], schedule):
                path = tuple((op, token) for op, token, _ in trace)
                paths.setdefault(path, (schedule, trace))
                _require(len(paths) <= 256, "more than 256 distinct traces")
        result = check([list(p) for p in paths], set(model["remove"]), certificate)
        result.update(schedules=count, paths=len(paths), assumptions=model["assumptions"])
        if result["status"] == "REFUTED":
            witness = result["witness"]
            schedule, trace = list(paths.values())[witness["path"]]
            index = trace[witness["step"]][2]
            lines = [f"{thread}: {' '.join(words)}" for thread, words in schedule]
            witness.update(schedule=lines, event=lines[index], event_index=index)
        return result
    except ValueError as exc:
        return {"status": "UNKNOWN", "reason": str(exc)}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("models", type=Path, help="JSON object mapping case names to models")
    parser.add_argument("--case")
    parser.add_argument("--json", action="store_true")
    args = parser.parse_args()
    try:
        models = json.loads(args.models.read_text(encoding="utf-8"))
        _require(isinstance(models, dict) and models, "expected a mapping of case names to models")
        if args.case is not None:
            _require(args.case in models, "unknown model")
            models = {args.case: models[args.case]}
    except (ValueError, OSError) as exc:
        parser.error(str(exc))
    results = {name: analyze(model) for name, model in models.items()}
    if args.json:
        print(json.dumps(results, ensure_ascii=False, indent=2))
    else:
        print(
            "Lean checks traces of the finite model. Verify its correspondence with C++ separately."
        )
        for name, row in results.items():
            print(f"[{row['status']}] {name} · schedules {row.get('schedules', '—')}")
            for assumption in row.get("assumptions", []):
                print(" ", assumption)
            if "reason" in row:
                print(" ", row["reason"])
            if "witness" in row:
                for i, event in enumerate(row["witness"]["schedule"]):
                    print("  *" if i == row["witness"]["event_index"] else "   ", event)
    return 3 if any(r["status"] == "UNKNOWN" for r in results.values()) else 0
