"""Exact weighted demotion of active holds in the single-resource trace model.

For each live prefix, a retained owner must hit its active set. Non-candidates
already hit some prefixes. Covering the remaining prefixes at minimum cost
maximizes savings. Lean checks the selected set on the original input traces.
The optimality argument belongs to the search, not to the Lean certificate.
"""

from collections import Counter
from functools import lru_cache

from lifegraph.formal import holds

MAX_STATES = 100_000
MAX_CANDIDATES = 64
MAX_PATHS = 256
MAX_STEPS = 128


def _problem(paths, candidates, weights):
    if (
        not isinstance(candidates, (list, tuple, set, frozenset))
        or not all(isinstance(t, str) and t.strip() for t in candidates)
        or len(set(candidates)) != len(candidates)
    ):
        raise ValueError("candidate names must be distinct")
    if len(candidates) > MAX_CANDIDATES:
        raise ValueError(f"more than {MAX_CANDIDATES} candidates")
    names = sorted(candidates)
    if (
        not isinstance(weights, dict)
        or weights.keys() - set(names)
        or any(type(w) is not int or w < 0 for w in weights.values())
    ):
        raise ValueError("candidate weights must be nonnegative integers")
    if (
        not isinstance(paths, (tuple, list))
        or not 1 <= len(paths) <= MAX_PATHS
        or any(not isinstance(p, (tuple, list)) or len(p) > MAX_STEPS for p in paths)
    ):
        raise ValueError(f"expected 1–{MAX_PATHS} paths of at most {MAX_STEPS} steps each")

    # Share the checker's input semantics, including no resurrection and
    # matching token lifetimes. No verdict is inferred from this validation.
    holds._encode(paths, names)
    counts = Counter()
    constraints = set()
    eligible = set(names)
    for path in paths:
        active = set()
        for op, token in path:
            if op == "use":
                continue  # no change to the preceding live prefix
            if op == "acquire":
                active.add(token)
            else:
                active.remove(token)
            counts[token] += 1
            if active and active <= eligible:
                constraints.add(frozenset(active))
    costs = {t: counts[t] * weights.get(t, 1) for t in names}
    return names, counts, costs, constraints


def _solve(paths, candidates, weights):
    names, counts, costs, constraints = _problem(paths, candidates, weights)
    # Each bit denotes one prefix constraint. Branch on the smallest
    # unsatisfied set. Every feasible solution retains one of its members.
    rows = sorted((tuple(sorted(s)) for s in constraints), key=lambda s: (len(s), s))
    cover = dict.fromkeys(names, 0)
    bits = {t: 1 << i for i, t in enumerate(names)}
    for j, row in enumerate(rows):
        for t in row:
            cover[t] |= 1 << j
    states = 0

    @lru_cache(maxsize=None)
    def visit(todo):
        nonlocal states
        states += 1
        if states > MAX_STATES:
            raise ValueError(f"search limit reached ({MAX_STATES} states)")
        if not todo:
            return 0, 0, 0, 0
        row = rows[(todo & -todo).bit_length() - 1]
        best = None
        for t in row:
            # Descendants cannot select t again. Its entire cover is gone.
            cost, ops, size, mask = visit(todo & ~cover[t])
            trial = cost + costs[t], ops + counts[t], size + 1, mask | bits[t]
            if best is None or trial < best:
                best = trial
        return best

    try:
        _, _, _, kept = visit((1 << len(rows)) - 1)
    finally:
        visit.cache_clear()
    removed = [t for t in names if not kept & bits[t]]
    return dict(
        removed=removed,
        kept=[t for t in names if kept & bits[t]],
        cost_saved=sum(costs[t] for t in removed),
        operations_saved=sum(counts[t] for t in removed),
        states=states,
        constraints=len(rows),
    )


def optimize(paths, candidates, weights=None, certificate=None):
    """Charge each acquire/release of token t weights.get(t, 1) on every path.

    Repeated paths contribute repeatedly. Ties favor more eliminated operations,
    then more removed tokens, then the smaller retained mask in sorted-name order.
    UNKNOWN offers no proposed transformation, even if a partial solution exists.
    """
    try:
        solution = _solve(paths, candidates, {} if weights is None else weights)
        verdict = holds.check(paths, solution["removed"], certificate)
        if verdict["status"] != "PROVED":
            raise ValueError(verdict.get("reason", "Lean could not verify the proposed solution"))
    except (ValueError, TypeError, RecursionError) as exc:
        return dict(status="UNKNOWN", reason=str(exc), removed=[], cost_saved=0, operations_saved=0)
    return dict(status="PROVED", **solution)


def main():
    import argparse
    import json
    from pathlib import Path

    from lifegraph.ownership.contracts import unique

    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("model", type=Path)
    parser.add_argument("--certificate", type=Path)
    args = parser.parse_args()
    try:
        model = json.loads(args.model.read_text(encoding="utf-8"), object_pairs_hook=unique)
        if (
            not isinstance(model, dict)
            or not {"paths", "candidates"} <= model.keys()
            or model.keys() - {"paths", "candidates", "weights"}
        ):
            raise ValueError("expected paths, candidates and optional weights")
        verdict = optimize(**model, certificate=args.certificate)
    except (ValueError, OSError) as exc:
        parser.error(str(exc))
    print(json.dumps(verdict, ensure_ascii=False, indent=2))
    return 0 if verdict["status"] == "PROVED" else 3
