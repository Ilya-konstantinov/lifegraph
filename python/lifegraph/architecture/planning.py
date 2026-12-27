"""Select and replay a feasible plan with stable tie breaking."""

from collections import defaultdict

from lifegraph.formal.architecture import verify

from .solver import solve


def stable_order(problem, result, preferred):
    """Use existing C++ destruction order to break topological ties."""
    import heapq

    outgoing = defaultdict(set)
    indegree = dict.fromkeys(problem["nodes"], 0)
    rank = {n: i for i, n in enumerate(dict.fromkeys(preferred + problem["nodes"]))}
    edges = list(problem["before"])
    for group, opts in problem["groups"].items():
        for v in opts:
            if v["id"] == result["selected"][group]:
                edges.extend(v.get("before", []))
    for a, b in edges:
        if b not in outgoing[a]:
            outgoing[a].add(b)
            indegree[b] += 1
    ready = [(rank[n], n) for n, d in indegree.items() if not d]
    heapq.heapify(ready)
    order = []
    while ready:
        _, a = heapq.heappop(ready)
        order.append(a)
        for b in outgoing[a]:
            indegree[b] -= 1
            if indegree[b] == 0:
                heapq.heappush(ready, (rank[b], b))
    return order


def checked_plan(problem, cert_dir=None, budget=100000, preferred=None):
    result = solve(problem, max_states=budget)
    if result["status"] != "OPTIMAL":
        return dict(status=result["status"], reason=result["reason"], states=result["states"])
    if preferred:
        result["order"] = stable_order(problem, result, preferred)
    dest = cert_dir / "architecture.lean" if cert_dir else None
    proof = verify(problem, result, dest)
    if proof["status"] != "PROVED":
        return dict(status="UNKNOWN", reason=proof["reason"])
    if dest:
        proof["certificate"] = str(dest)
    return dict(status="CHECKED", solution=result, feasibility=proof)
