"""Generate and kernel-check a Lean feasibility proof for an architecture plan."""

import json
import subprocess
from pathlib import Path

from lifegraph import PROJECT_DIR

from .verify import replay


def _require(ok, message):
    if not ok:
        raise ValueError(message)


def _array(value, where):
    _require(isinstance(value, (list, tuple)), f"{where} · expected an array")
    return value


def _ids(labels, where):
    result = {}
    for name in labels:
        _require(isinstance(name, str) and name.strip(), f"{where} · expected a nonempty name")
        _require(name not in result, f"{where} · duplicate name {name!r}")
        result[name] = len(result)
    return result


def _ref(table, name):
    _require(isinstance(name, str) and name in table, f"unknown name {name!r}")
    return table[name]


def _refs(table, names, where):
    return [_ref(table, name) for name in _array(names, where)]


def _edges(nodes, pairs):
    result = []
    for edge in _array(pairs, "before"):
        _require(len(_array(edge, "before")) == 2, "before requires a pair of nodes")
        result.append((_ref(nodes, edge[0]), _ref(nodes, edge[1])))
    return result


def _cost(value):
    _require(type(value) is int and value >= 0, "cost must be a nonnegative integer")
    return value


def _certificate(problem, solution):
    _require(
        isinstance(problem, dict) and isinstance(problem.get("groups"), dict),
        "expected a problem with groups of alternatives",
    )
    _require(
        isinstance(solution, dict)
        and solution.get("status") == "OPTIMAL"
        and isinstance(solution.get("selected"), dict),
        "expected an OPTIMAL solution with a selected mapping",
    )
    nodes = _ids(_array(problem.get("nodes"), "nodes"), "nodes")
    groups = _ids(problem["groups"], "groups")
    labels = []
    for name, options in problem["groups"].items():
        for option in _array(options, name):
            _require(isinstance(option, dict), f"{name} · expected an alternative definition")
            labels.append(option.get("id"))
    choices = _ids(labels, "alternatives")

    # Only numerical literals reach Lean terms. In particular no strings from
    # either the solution or the instance become Lean names or commands.
    code = [
        (PROJECT_DIR / "formal" / "Architecture.lean").read_text(encoding="utf-8"),
        "open Architecture",
        "set_option maxRecDepth 8192",
        "set_option maxHeartbeats 2000000",
    ]
    for kind, ids in [("nodes", nodes), ("groups", groups), ("alternatives", choices)]:
        code.append(f"-- {kind} " + json.dumps(ids, ensure_ascii=True))

    group_terms = []
    for group, options in problem["groups"].items():
        terms = []
        for option in options:
            key = choices[option["id"]]
            cost = _cost(option.get("cost"))
            edges = _edges(nodes, option.get("before", []))
            needs = _refs(choices, option.get("requires", []), "requires")
            forbids = _refs(choices, option.get("excludes", []), "excludes")
            terms.append(f"⟨{key}, {cost}, {edges}, {needs}, {forbids}⟩")
        group_terms.append(f"⟨{groups[group]}, [{', '.join(terms)}]⟩")

    base = _edges(nodes, problem.get("before", []))
    order = _refs(nodes, solution.get("order"), "order")
    selected = [(_ref(groups, g), _ref(choices, t)) for g, t in solution["selected"].items()]
    price = _cost(solution.get("cost"))
    code.extend(
        [
            f"def instanceData : Problem := ⟨{list(nodes.values())}, {base}, [{', '.join(group_terms)}]⟩",
            f"def proposed : Plan := ⟨{order}, {selected}, {price}⟩",
            "theorem plan_feasible : Feasible instanceData proposed := by decide",
            "#print axioms plan_feasible",
            '#eval ("lifegraph" ++ "-checked")',
        ]
    )
    return "\n".join(code) + "\n"


def verify(problem, solution, certificate=None):
    """Certify feasibility and price only. Failure never grants approval."""
    try:
        code = _certificate(problem, solution)
        replay(code)
        if certificate is not None:
            with Path(certificate).open("x", encoding="utf-8") as out:
                out.write(code)
    except (OSError, ValueError, TypeError, subprocess.TimeoutExpired) as exc:
        return {"status": "UNKNOWN", "reason": str(exc)}
    return {"status": "PROVED"}
