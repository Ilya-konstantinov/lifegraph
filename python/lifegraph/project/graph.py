"""Type-level ownership graph and deterministic destruction constraints."""

import heapq
from collections import defaultdict

SHARED_MODES = frozenset(("shared_ptr", "shared"))
_STRONG = SHARED_MODES | {"value", "unique_ptr"}
_STYLES = {
    "value": ("#334155", "solid"),
    "unique_ptr": ("#047857", "solid"),
    **{mode: ("#1d4ed8", "bold") for mode in SHARED_MODES},
    "weak_ptr": ("#7e22ce", "dashed"),
    "raw/ref": ("#64748b", "dotted"),
}


def _components(nodes, edges):
    """Iterative Kosaraju to handle deep dependency chains without recursion."""
    forward = {u: [] for u in nodes}
    reverse = {u: [] for u in nodes}
    for e in edges:
        if e["mode"] in _STRONG:
            u, v = e["from"], e["to"]
            forward[u].append(v)
            reverse[v].append(u)

    seen, finished = set(), []
    for root in nodes:
        if root in seen:
            continue
        seen.add(root)
        stack = [(root, iter(forward[root]))]
        while stack:
            u, children = stack[-1]
            v = next(children, None)
            if v is None:
                finished.append(u)
                stack.pop()
            elif v not in seen:
                seen.add(v)
                stack.append((v, iter(forward[v])))

    component = {}
    for root in reversed(finished):
        if root in component:
            continue
        component[root] = root
        pending = [root]
        while pending:
            for v in reverse[pending.pop()]:
                if v not in component:
                    component[v] = root
                    pending.append(v)
    return component


def graph(records):
    """Keep all known field edges. An internal shared edge witnesses a potential
    shared ownership cycle in its SCC, including a one-node self-reference.
    """
    nodes = sorted(records)
    edges = [
        {
            "from": u,
            "to": f["target"],
            "field": f["name"],
            "mode": f["mode"],
            "location": f["location"],
        }
        for u in nodes
        for f in records[u]["fields"]
        if f["target"] and f["target"] in records
    ]
    for uid in nodes:
        for field in records[uid]["fields"]:
            for element in field.get("elements", []):
                if element["target"] in records:
                    edges.append(
                        {
                            "from": uid,
                            "to": element["target"],
                            "field": element["name"],
                            "mode": element["mode"],
                            "location": field["location"],
                        }
                    )
    component = _components(nodes, edges)
    possible = {
        component[e["from"]]
        for e in edges
        if e["mode"] in SHARED_MODES and component[e["from"]] == component[e["to"]]
    }
    groups = {}
    for u in nodes:
        if component[u] in possible:
            groups.setdefault(component[u], []).append(u)
    return {"edges": edges, "cycles": list(groups.values())}


def _quote(text):
    # Prevent both DOT string termination and Graphviz label substitutions.
    text = text.replace("\\", "\\\\").replace('"', '\\"')
    text = text.replace("\r\n", "\n").replace("\r", "\n").replace("\n", "\\n")
    return '"' + "".join(c if ord(c) >= 32 else " " for c in text) + '"'


def dot(records, result):
    """Render a type graph. Generated identifiers keep unrelated USRs distinct."""
    ids = {u: f"n{i}" for i, u in enumerate(sorted(records))}
    lines = [
        "digraph Ownership {",
        "  rankdir=LR;",
        '  graph [pad=0.28, nodesep=0.38, ranksep=0.62, bgcolor="white", labelloc=b, '
        'fontname="DejaVu Sans", fontsize=10, fontcolor="#45536a", '
        'label="Type graph   •   [] indicates a container element   •   dashed edges indicate weak_ptr or raw/ref"];',
        '  edge [fontname="DejaVu Sans", fontsize=10, arrowsize=0.7];',
        '  node [shape=box, style="rounded,filled", fontname="DejaVu Sans", fontsize=11, '
        'margin="0.16,0.11", fontcolor="#16243b", color="#a2b3ca", fillcolor="#f4f7fb"];',
    ]
    for u, node in ids.items():
        lines.append(f"  {node} [label={_quote(records[u]['name'])}, tooltip={_quote(u)}];")
    for i, group in enumerate(result["cycles"], 1):
        lines.extend(
            [
                f"  subgraph cluster_cycle{i} {{",
                f'    label="Potential shared ownership cycle {i} (types only)";',
                '    color="#b45309"; style="rounded,dashed";',
                "    " + "; ".join(ids[u] for u in group) + ";",
                "  }",
            ]
        )
    for e in result["edges"]:
        color, style = _STYLES.get(e["mode"], ("#64748b", "dotted"))
        label = _quote(f"{e['field']} ({e['mode']})")
        lines.append(
            f"  {ids[e['from']]} -> {ids[e['to']]} [label={label}, "
            f'color="{color}", fontcolor="{color}", style="{style}", '
            f"tooltip={_quote(e['location'])}];"
        )
    return "\n".join(lines + ["}", ""])


def plan(fields, before):
    """Prefer reverse declaration order among ready fields. An edge (a,b)
    requires a to be destroyed first. Cycles return a closed path, no order.
    """
    names = list(reversed(list(fields)))
    rank = {name: i for i, name in enumerate(names)}
    if len(rank) != len(names):
        raise ValueError("duplicate field name")
    successors = [[] for _ in names]
    degree = [0] * len(names)
    for a, b in before:
        if a not in rank or b not in rank:
            raise ValueError(f"unknown field in constraint {a!r} -> {b!r}")
        successors[rank[a]].append(rank[b])
        degree[rank[b]] += 1

    ready = [i for i, count in enumerate(degree) if count == 0]
    heapq.heapify(ready)
    order = []
    while ready:
        u = heapq.heappop(ready)
        order.append(names[u])
        for v in successors[u]:
            degree[v] -= 1
            if not degree[v]:
                heapq.heappush(ready, v)
    if len(order) == len(names):
        return {"order": order, "cycle": []}

    # Every remaining node has a remaining predecessor. Following any one
    # per node must reach a cycle, even from a node downstream of that cycle.
    parent = {}
    for u, count in enumerate(degree):
        if count:
            for v in successors[u]:
                parent.setdefault(v, u)
    u = min(parent)
    path, seen = [], {}
    while u not in seen:
        seen[u] = len(path)
        path.append(names[u])
        u = parent[u]
    cycle = path[seen[u] :] + [names[u]]
    return {"order": [], "cycle": cycle[::-1]}


def reachable_records(records, edges, root):
    """Select the root and all transitive targets for DOT output."""
    if not root:
        return records
    include = {uid for uid, r in records.items() if r["name"] == root}
    adjacent = defaultdict(list)
    for edge in edges:
        adjacent[edge["from"]].append(edge["to"])
    todo = list(include)
    while todo:
        for dst in adjacent[todo.pop()]:
            if dst not in include:
                include.add(dst)
                todo.append(dst)
    return {uid: records[uid] for uid in include}
