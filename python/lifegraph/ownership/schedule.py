"""Finite shutdown protocol checker and static order synthesis (Python 3.10+).

Each named event executes once, atomically. 'after' waits for all named
events, 'unless' disables the event once any named event has occurred.
'requires' is a safety assertion, never an implicit wait. Only the events in
'order' are serialized by the proposed plan. All other interleavings remain
possible. Progress assumes some enabled event runs until none are enabled.
No stuttering, repeated calls, or hidden synchronization are modeled.
"""

import argparse
import json
from collections import deque
from itertools import permutations


def _validate(model):
    if not isinstance(model, dict) or set(model) != {"events", "order"}:
        raise ValueError("expected an object containing events and order")
    events = model["events"]
    if (
        not isinstance(events, dict)
        or not 1 <= len(events) <= 64
        or any(not isinstance(k, str) or not k.strip() for k in events)
    ):
        raise ValueError("expected 1..64 named events")

    def references(names, path):
        if (
            not isinstance(names, list)
            or any(not isinstance(n, str) or n not in events for n in names)
            or len(set(names)) != len(names)
        ):
            raise ValueError(f"{path}: expected a list of distinct known event names")

    references(model["order"], "order")
    for name, spec in events.items():
        if not isinstance(spec, dict) or spec.keys() - {"after", "unless", "requires"}:
            raise ValueError(f"{name}: allowed keys are after, unless, requires")
        for key, names in spec.items():
            references(names, f"{name}.{key}")


def _check(events, order, budget):
    bits = {name: 1 << i for i, name in enumerate(events)}
    full = (1 << len(events)) - 1

    def names(mask):
        return [name for name, bit in bits.items() if mask & bit]

    def mask(items):
        return sum(bits[name] for name in items)

    waits = {name: mask(spec.get("after", [])) for name, spec in events.items()}
    for previous, current in zip(order, order[1:]):
        waits[current] |= bits[previous]
    rules = [
        (bits[n], waits[n], mask(s.get("unless", [])), mask(s.get("requires", [])))
        for n, s in events.items()
    ]

    # The set of completed events determines all future behavior. A single
    # predecessor per set suffices to reconstruct a counterexample.
    parents = {0: 0}
    queue = deque([0])

    def trace(state):
        path = []
        while state:
            path.append(names(state ^ parents[state])[0])
            state = parents[state]
        return path[::-1]

    while queue:
        state = queue.popleft()
        if state == full:
            continue
        enabled = False
        for bit, after, unless, requires in rules:
            if state & (bit | unless) or after & ~state:
                continue
            enabled = True
            if requires & ~state:
                return dict(
                    status="unsafe",
                    states=len(parents),
                    trace=trace(state) + names(bit),
                    missing=names(requires & ~state),
                )
            successor = state | bit
            if successor not in parents:
                if len(parents) >= budget:
                    return dict(status="unknown", states=len(parents))
                parents[successor] = state
                queue.append(successor)
        if not enabled:
            blocked = {
                names(bit)[0]: dict(
                    waiting_for=names(after & ~state), disabled_by=names(unless & state)
                )
                for bit, after, unless, _ in rules
                if not state & bit
            }
            return dict(status="deadlock", states=len(parents), trace=trace(state), blocked=blocked)
    return dict(status="ok", states=len(parents), trace=trace(full))


def analyze(model, *, max_states=100_000, max_orders=10_000):
    """Check baseline first. Return the first universally valid permutation.

    States are budgeted cumulatively over orders. 'impossible' means every
    permutation has a counterexample in this model, not that no redesign exists.
    """
    _validate(model)
    if any(type(n) is not int or n < 1 for n in (max_states, max_orders)):
        raise ValueError("positive integer limits required")
    result = dict(status="unknown", plan=None, checked_orders=0, states=0)
    for order in permutations(model["order"]):
        remaining = max_states - result["states"]
        if not remaining or result["checked_orders"] == max_orders:
            return result
        check = _check(model["events"], order, remaining)
        result["states"] += check["states"]
        if "baseline" not in result:
            result["baseline"] = dict(order=list(order), **check)
        if check["status"] == "unknown":
            return result
        result["checked_orders"] += 1
        if check["status"] == "ok":
            result["status"] = "ok" if result["checked_orders"] == 1 else "repaired"
            result["plan"] = dict(order=list(order), **check)
            return result
    result["status"] = "impossible"
    return result


def _unique(pairs):
    obj = dict(pairs)
    if len(obj) != len(pairs):
        raise ValueError("duplicate JSON key")
    return obj


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("file")
    args = parser.parse_args()
    try:
        with open(args.file, encoding="utf-8") as source:
            result = analyze(json.load(source, object_pairs_hook=_unique))
    except (OSError, ValueError, RecursionError) as error:
        parser.error(str(error))
    print(json.dumps(result, indent=2, ensure_ascii=False))
    return {"ok": 0, "repaired": 0, "impossible": 1, "unknown": 3}[result["status"]]
