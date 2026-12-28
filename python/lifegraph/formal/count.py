"""Translate a one-resource intrusive-count CFG and its proposed invariant to Lean."""

import subprocess
from pathlib import Path

from lifegraph import PROJECT_DIR

from .verify import replay


def _nat(value):
    if type(value) is not int or value < 0:
        raise ValueError("Expected a natural number")
    return value


def _list(value):
    if not isinstance(value, list):
        raise ValueError("Expected an array")
    return value


def _name(value):
    if not isinstance(value, str) or not value:
        raise ValueError("Expected a nonempty identifier")
    return value


def _certificate(model):
    if (
        not isinstance(model, dict)
        or model.get("status") != "CHECKED"
        or model.get("reason", "") != ""
    ):
        raise ValueError("A checked count model is required")
    holds = _nat(model["holds"])
    mode = model["mode"]
    stable = mode == "stable_copy"
    if (
        mode not in ("protected", "isolated", "stable_copy")
        or holds > 1
        or (mode != "isolated" and holds != 1)
    ):
        raise ValueError("Invalid count contract")
    blocks = _list(model["blocks"])
    ids = {_nat(block["id"]): i for i, block in enumerate(blocks)}
    n = len(blocks)
    if not n or len(ids) != n:
        raise ValueError("Expected nonempty CFG with unique IDs")

    def index(value):
        if _nat(value) not in ids:
            raise ValueError("Unknown block ID")
        return ids[value]

    entry = index(model["entry"])
    states = [[] for _ in blocks]
    for row in _list(model["states"]):
        block_id, original, edited, dead = _list(row)
        if type(dead) is not bool:
            raise ValueError("Expected a Boolean death flag")
        states[index(block_id)].append(f"⟨{_nat(original)}, {_nat(edited)}, {str(dead).lower()}⟩")

    remove = [_name(loc) for loc in _list(model["remove"])]
    if not remove or len(set(remove)) != len(remove):
        raise ValueError("Expected distinct removal sites")
    sites = {}
    counts = {}
    acquires = 0
    edges = []
    uses = set()
    rows = []
    for i, block in enumerate(blocks):
        events = []
        for event in _list(block["events"]):
            kind = event["kind"]
            loc = _name(event["location"])
            if kind not in ("acquire", "release", "use") or event.get("reason", "") != "":
                raise ValueError("Unsupported count event")
            if kind == "use":
                uses.add(loc)
            else:
                if loc in counts:
                    raise ValueError("Ambiguous count site")
                counts[loc] = i
                acquires += kind == "acquire"
            events.append(f".{kind} {sites.setdefault(loc, len(sites))}")
        successors = [index(s) for s in _list(block["successors"])]
        edges.append(successors)
        rows.append(f"⟨[{', '.join(events)}], {successors}, [{', '.join(states[i])}]⟩")
    if uses.intersection(counts) or not set(remove) <= counts.keys():
        raise ValueError("Only unambiguous acquire/release events can be removed")
    if stable and (acquires != 1 or len(counts) < 2 or not uses or set(remove) != counts.keys()):
        raise ValueError("A stable copy requires one acquire, releases, uses and all count edits")
    # Check that a vacuous unreachable edit cannot stand in for a checked plan.
    reachable = set()
    todo = [entry]
    while todo:
        i = todo.pop()
        if i not in reachable:
            reachable.add(i)
            todo.extend(edges[i])
    if not any(not edges[i] for i in reachable):
        raise ValueError("No reachable count exit")
    if any(counts[loc] not in reachable for loc in remove):
        raise ValueError("Unreachable count removal")
    removed = [sites[loc] for loc in remove]
    # Source strings never enter Lean. The same dense site IDs appear in both
    # the original event sequence and the deletion list interpreted by step.
    graph = ",\n    ".join(rows)
    copy_proof = ""
    if stable:
        copy_proof = """
theorem stable_copy_shape : Count.CopyShape countModel := count_closed.2.1 rfl
theorem stable_copy_event {b s e tail} (path : Count.Reach countModel b s (e :: tail)) :
    s.edited = 1 ∧ Count.CopyGuard countModel s e ∧ (Count.step countModel s e).edited = 1 :=
  Count.copy_event countModel count_closed rfl path
#print axioms stable_copy_event
"""
    return (
        (PROJECT_DIR / "formal/Count.lean").read_text(encoding="utf-8")
        + f"""
set_option maxRecDepth 8192
set_option maxHeartbeats 4000000
def countModel : Count.Model {n} :=
  ⟨{holds}, {entry}, {removed}, [{graph}], rfl, {str(stable).lower()}⟩
theorem count_closed : Count.Closed countModel := by decide
theorem count_safe {{b s es}} (path : Count.Reach countModel b s es) :
    Count.SafeAt countModel (countModel.block b) s es := Count.all_paths countModel count_closed path
#print axioms count_safe
{copy_proof}#eval ("lifegraph" ++ "-checked")
"""
    )


def verify(model, certificate=None):
    try:
        code = _certificate(model)
        replay(code)
        if certificate is not None:
            with Path(certificate).open("x", encoding="utf-8") as stream:
                stream.write(code)
    except (OSError, KeyError, TypeError, ValueError, subprocess.TimeoutExpired) as exc:
        return {"status": "UNKNOWN", "reason": str(exc), "certificate": ""}
    return {
        "status": "PROVED",
        "reason": "",
        "certificate": str(certificate) if certificate is not None else "",
    }
