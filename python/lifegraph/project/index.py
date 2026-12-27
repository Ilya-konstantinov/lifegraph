"""Join TU summaries by Clang USR. The result is a type graph, not a heap snapshot."""

import json
from collections import defaultdict, deque
from functools import lru_cache

from lifegraph.project.graph import SHARED_MODES, plan


def merge(units, key, errors):
    items = {}
    conflicts = set()
    for unit in units:
        for record in unit[key]:
            uid = record["id"]
            if uid not in items:
                items[uid] = record.copy()
                continue
            current = items[uid]
            if key == "functions":
                # The same inline body can resolve a different subset of calls.
                for field in ("calls", "uses", "changes"):
                    if record[field] != current[field]:
                        current[field] = [
                            list(v)
                            for v in sorted({tuple(x) for x in current[field] + record[field]})
                        ]
                # A template call may resolve to a specialization in one TU
                # and the pattern in another. Keep both pieces of evidence.
                # Incompatible uses of a given call site block buffer review.
                clients = current.get("returned_clients", [])
                incoming = record.get("returned_clients", [])
                if clients != incoming:
                    merged = {json.dumps(c, sort_keys=True): c for c in clients + incoming}
                    current["returned_clients"] = [merged[k] for k in sorted(merged)]
            if any(
                record[k] != current[k]
                for k in record
                if k not in ("calls", "uses", "changes", "returned_clients")
            ):
                conflicts.add(uid)
    for uid in sorted(conflicts):
        item = items.pop(uid)
        errors.append(f"Conflicting definitions of {item['name']} ({uid}), excluded from the index")
    return items


def destructor_uses(functions):
    """Shortest static call chain to a field use, including cross-file helpers."""
    result = defaultdict(dict)
    for key, fn in functions.items():
        if fn["kind"] != "dtor":
            continue
        uses = result[fn["parent"]]
        todo = deque([key])
        parent = {key: None}
        while todo:
            u = todo.popleft()
            method = functions[u]
            for field, site in method["uses"]:
                if field in uses:
                    continue
                path, current = [], u
                while current is not None:
                    path.append(functions[current]["name"])
                    current = parent[current]
                uses[field] = {"calls": path[::-1], "location": site}
            for callee, _ in method["calls"]:
                if callee not in parent and callee in functions:
                    parent[callee] = u
                    todo.append(callee)
    return result


def optimize(fields, before):
    """Minimize inversions relative to current destruction order on small DAGs."""
    result = plan(fields, before)
    reverse = fields[::-1]
    result["optimal"] = False
    if result["cycle"]:
        return result
    if result["order"] == reverse:
        result.update(optimal=True, inversions=0)
        return result
    if len(fields) > 15:
        return result
    rank = {f: i for i, f in enumerate(reverse)}
    required = [0] * len(fields)
    for a, b in before:
        required[rank[b]] |= 1 << rank[a]

    @lru_cache(None)
    def solve(left):
        if not left:
            return 0, ()
        choices = []
        for i in range(len(fields)):
            bit = 1 << i
            if left & bit and not required[i] & left:
                cost, tail = solve(left ^ bit)
                choices.append((cost + (left & (bit - 1)).bit_count(), (i,) + tail))
        return min(choices)

    cost, order = solve((1 << len(fields)) - 1)
    result.update(order=[reverse[i] for i in order], optimal=True, inversions=cost)
    return result


def resolve(units, records, functions, errors):
    uses = destructor_uses(functions)
    writes = defaultdict(set)
    assignments = defaultdict(set)
    for unit in units:
        for owner, field, loc in unit["writes"]:
            writes[owner, field].add(loc)
        for root, recv, field, dst, loc in unit["assignments"]:
            assignments[root].add((recv, field, dst, loc))
    changes = defaultdict(set)
    for fn in functions.values():
        for field, site in fn["changes"]:
            changes[field].add(site)
    ctors = defaultdict(list)
    for fn in functions.values():
        if fn["ctor"]:
            ctors[fn["parent"]].append(fn)
    plans, bindings, reviews, unknown = {}, [], [], []
    for rid, rec in records.items():
        members = {f["name"]: f for f in rec["fields"]}
        if not members or len(members) != len(rec["fields"]) or "" in members:
            continue
        by_id = {f["id"]: name for name, f in members.items()}
        constraints = list(rec["initial"])
        evidence = defaultdict(set)
        for recv, field, dst, site in sorted(assignments[rid]):
            if recv in by_id:
                evidence[by_id[recv], field].add((dst, site, "assignment"))
        for fn in ctors[rid]:
            ctor = fn["ctor"]
            constraints.extend(ctor["order"])
            for call in ctor["receivers"]:
                callee = functions.get(call["callee"])
                if not callee or not callee["ctor"]:
                    continue
                for field, i, form in callee["ctor"]["transfers"]:
                    if i < len(call["args"]):
                        dst = call["args"][i][form]
                        if dst:
                            evidence[call["field"], field].add(
                                (dst, call["location"] + " → " + callee["location"], "constructor")
                            )
        for (recv, fid), facts in sorted(evidence.items()):
            if recv not in members:
                continue
            component = members[recv]["target"]
            sub = records.get(component, {})
            f = next((f for f in sub.get("fields", []) if f["id"] == fid), None)
            if not f:
                continue
            path = recv + "." + f["name"]
            targets = sorted({x[0] for x in facts})
            invalidations = writes["", fid] | writes[members[recv]["id"], fid]
            invalidations -= {site for _, site, kind in facts if kind == "assignment"}
            if f["mode"] in SHARED_MODES:
                invalidations.update(changes[fid])
                invalidations.update(changes[members[recv]["id"]])
                for n in targets:
                    if n in members:
                        invalidations.update(changes[members[n]["id"]])
            note = dict(
                root=rid,
                field=path,
                targets=targets,
                sites=sorted({x[1] for x in facts}),
                mode=f["mode"],
                destructor=uses[component].get(fid),
            )
            if len(targets) != 1 or invalidations or targets[0] not in members:
                unknown.append(dict(note, writes=sorted(invalidations)))
                continue
            dst = targets[0]
            owner = members[dst]
            if (
                not f["target"]
                or owner["target"] != f["target"]
                or owner["mode"] in ("raw/ref", "weak_ptr")
            ):
                unknown.append(note)
                continue
            bindings.append(note)
            constraints.append([recv, dst, path])
            if f["mode"] in SHARED_MODES:
                reviews.append(note)
        constraints = sorted(
            {tuple(row) for row in constraints if row[0] in members and row[1] in members}
        )
        if constraints:
            result = optimize(list(members), [(a, b) for a, b, _ in constraints])
            result["constraints"] = constraints
            plans[rid] = result
    # Incomplete projects and cyclic plans must not produce actionable advice.
    reviews = [r for r in reviews if not errors and not plans[r["root"]]["cycle"]]
    return plans, bindings, reviews, unknown
