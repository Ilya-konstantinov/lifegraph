"""Minimum-cost choice of one alternative per group with acyclic event order."""

from collections import defaultdict
from graphlib import CycleError, TopologicalSorter


def _items(value):
    if not isinstance(value, (list, tuple)):
        raise ValueError("expected a list")
    return value


def _name(value):
    if not isinstance(value, str) or not value.strip():
        raise ValueError("expected a nonempty name")
    return value


def _parse(problem):
    if not isinstance(problem, dict) or not isinstance(problem.get("groups"), dict):
        raise ValueError("expected a model with groups")
    nodes = sorted(_name(n) for n in _items(problem.get("nodes")))
    known = set(nodes)
    if len(known) != len(nodes):
        raise ValueError("duplicate node")

    def edges(obj):
        result = set()
        for edge in _items(obj.get("before", [])):
            a, b = map(_name, _items(edge))
            if a not in known or b not in known:
                raise ValueError(f"unknown node in edge {a} → {b}")
            result.add((a, b))
        return result

    base = edges(problem)
    groups, owner, costs, extra, rules = {}, {}, {}, {}, {}
    for group, variants in problem["groups"].items():
        group = _name(group)
        names = []
        for v in _items(variants):
            if not isinstance(v, dict):
                raise ValueError("expected an alternative definition")
            name = _name(v.get("id"))
            if name in owner:
                raise ValueError(f"duplicate alternative {name}")
            cost = v.get("cost")
            if type(cost) is not int or cost < 0:
                raise ValueError(f"invalid cost for {name}")
            owner[name], costs[name], extra[name] = group, cost, edges(v)
            rules[name] = [
                (key == "requires", _name(ref))
                for key in ("requires", "excludes")
                for ref in _items(v.get(key, []))
            ]
            names.append(name)
        groups[group] = tuple(sorted(names, key=lambda a: (costs[a], a)))
    for constraints in rules.values():
        for _, ref in constraints:
            if ref not in owner:
                raise ValueError(f"unknown alternative {ref}")
    return nodes, base, groups, owner, costs, extra, rules


def _order(nodes, edges):
    graph = TopologicalSorter()
    for n in nodes:
        graph.add(n)
    for a, b in sorted(edges):
        graph.add(b, a)
    try:
        return list(graph.static_order())
    except CycleError:
        return None


def _scc(nodes, edges):
    """Iterative Kosaraju on the union of every possible edge."""
    out, back = defaultdict(list), defaultdict(list)
    for a, b in sorted(edges):
        out[a].append(b)
        back[b].append(a)
    seen, finished = set(), []
    for root in nodes:
        stack = [(root, False)]
        while stack:
            n, exiting = stack.pop()
            if exiting:
                finished.append(n)
            elif n not in seen:
                seen.add(n)
                stack.append((n, True))
                stack.extend((v, False) for v in out[n])
    component = {}
    for root in reversed(finished):
        stack = [root]
        while stack:
            n = stack.pop()
            if n not in component:
                component[n] = root
                stack.extend(back[n])
    return component


def _parts(nodes, base, groups, owner, extra, rules):
    # Every possible cycle stays in one SCC. Couple groups that can affect
    # the same SCC or mention each other, even via one-way implications.
    union = base.copy()
    for edges in extra.values():
        union.update(edges)
    scc = _scc(nodes, union)
    neighbors = defaultdict(set)
    first, fixed, internal = {}, defaultdict(set), {}
    for a, b in base:
        if scc[a] == scc[b]:
            fixed[scc[a]].add((a, b))
    for name, edges in extra.items():
        group = owner[name]
        internal[name] = {(a, b) for a, b in edges if scc[a] == scc[b]}
        linked = {owner[ref] for _, ref in rules[name]}
        linked.update(first.setdefault(scc[a], group) for a, _ in internal[name])
        for other in linked:
            neighbors[group].add(other)
            neighbors[other].add(group)
    seen = set()
    for root in sorted(groups):
        if root in seen:
            continue
        stack, part = [root], {}
        while stack:
            g = stack.pop()
            if g not in seen:
                seen.add(g)
                part[g] = groups[g]
                stack.extend(neighbors[g])
        ids = {scc[a] for options in part.values() for name in options for a, _ in internal[name]}
        yield part, {edge for i in ids for edge in fixed[i]}, internal


def _propagate(domains, owner, rules):
    pending = [opts[0] for opts in domains.values() if len(opts) == 1]
    while pending:
        for required, ref in rules[pending.pop()]:
            g = owner[ref]
            opts = domains[g]
            remaining = tuple(a for a in opts if (a == ref) == required)
            if not remaining:
                return False
            if len(remaining) < len(opts):
                domains[g] = remaining
                if len(remaining) == 1:
                    pending.append(remaining[0])
    return True


def _branches(domains, group):
    for name in domains[group]:
        yield {**domains, group: (name,)}


def solve(problem, max_states=100000):
    """Solve exactly within a global budget of visited partial assignments.

    Malformed inputs and unfinished searches return UNKNOWN without an incumbent.
    Every component consumes at least one state. Equal-cost ties use the first
    solution visited, branching by smallest domain, group name, cost and ID.
    """
    states = 0

    def failure(status, reason):
        return dict(status=status, reason=reason, states=states, selected={}, order=[], cost=None)

    try:
        if type(max_states) is not int or max_states < 0:
            raise ValueError("invalid search budget")
        nodes, base, groups, owner, costs, extra, rules = _parse(problem)
    except ValueError as exc:
        return failure("UNKNOWN", str(exc))
    if _order(nodes, base) is None:
        return failure("INFEASIBLE", "cycle in the required order")
    if not all(groups.values()):
        return failure("INFEASIBLE", "empty group of alternatives")

    selected = {}
    for part, fixed, internal in _parts(nodes, base, groups, owner, extra, rules):
        best = None
        floor = sum(costs[opts[0]] for opts in part.values())
        stack = [iter([part])]
        while stack:
            domains = next(stack[-1], None)
            if domains is None:
                stack.pop()
                continue
            if states >= max_states:
                return failure("UNKNOWN", "search budget exhausted")
            states += 1
            if not _propagate(domains, owner, rules):
                continue
            lower = sum(costs[opts[0]] for opts in domains.values())
            if best is not None and lower >= best:
                continue
            forced = {g: opts[0] for g, opts in domains.items() if len(opts) == 1}
            edges = fixed.copy()
            for name in forced.values():
                edges.update(internal[name])
            if edges and _order((), edges) is None:
                continue
            if len(forced) == len(domains):
                best, choice = lower, forced
                if best == floor:
                    break
            else:
                _, group = min((len(opts), g) for g, opts in domains.items() if len(opts) > 1)
                stack.append(_branches(domains, group))
        if best is None:
            return failure("INFEASIBLE", "no compatible combination of alternatives")
        selected.update(choice)

    # Restore cross-component edges to construct the global witness.
    edges = base.copy()
    for name in selected.values():
        edges.update(extra[name])
    order = _order(nodes, edges)
    if order is None:
        return failure("UNKNOWN", "could not reconstruct the order")
    return dict(
        status="OPTIMAL",
        states=states,
        selected=dict(sorted(selected.items())),
        cost=sum(costs[a] for a in selected.values()),
        order=order,
    )
