"""Conditional destruction plans for borrowed buffers in returned aggregates.

Nodes are declaration slots in a single activation, never global identities of
runtime objects. Instantiating a helper substitutes actual local IDs for its
parameter positions. A constructor argument can retain the handle.
"""


def trace(functions, client, field, names):
    fn = functions[client["uid"]]
    flow = fn.get("client_flow") or {}
    locals_by_id = {v["id"]: v for v in flow.get("locals", [])}
    moves = [
        m
        for m in flow.get("moves", [])
        if m["field"] == field and locals_by_id.get(m["root"], {}).get("name") == client["name"]
    ]
    if len(moves) != 1 or moves[0]["dst"] not in locals_by_id:
        raise ValueError(
            "could not identify the local destination of std::move · " + client["location"]
        )
    move = moves[0]
    root, handle = move["root"], move["dst"]
    if any(u["id"] == handle for u in flow["unknown"]):
        raise ValueError("unknown use of the moved consumer · " + move["location"])
    stores = []
    count = 0

    def visit(uid, args, src, path, stack):
        nonlocal count
        count += 1
        if uid in stack or len(stack) >= 20 or count > 128:
            raise ValueError("recursion detected or call budget exhausted · " + path[-1])
        callee = functions.get(uid, {})
        facts = callee.get("param_flow")
        if not facts or src not in facts["tracked"]:
            raise ValueError("missing parameter summary · " + path[-1])
        for u in facts["unknown"]:
            if u["src"] == src:
                raise ValueError("unknown parameter effect · " + u["location"])
        for e in facts["stores"]:
            if e["src"] != src:
                continue
            dst = e["dst"]
            if not 0 <= dst < len(args) or args[dst] not in locals_by_id:
                raise ValueError("storage destination outside the local scope · " + e["location"])
            local = args[dst]
            stores.append(
                dict(
                    target=local,
                    name=locals_by_id[local]["name"],
                    field=names.get(e["field"], e["field"]),
                    kind=e["kind"],
                    function=callee["name"],
                    path=path + [e["location"]],
                )
            )
        for e in facts["forwards"]:
            if e["src"] != src:
                continue
            actual = [args[i] if 0 <= i < len(args) else "" for i in e["args"]]
            if src not in e["args"]:
                raise ValueError("could not trace argument · " + e["location"])
            for pos, index in enumerate(e["args"]):
                if index == src:
                    visit(e["callee"], actual, pos, path + [e["location"]], stack + (uid,))

    for call in flow["calls"]:
        for pos, arg in enumerate(call["args"]):
            if arg == handle:
                visit(call["callee"], call["args"], pos, [call["location"]], ())
    return dict(
        caller=client["caller"],
        uid=client["uid"],
        owner=root,
        handle=handle,
        move=move["location"],
        stores=stores,
        locals=flow["locals"],
    )


def synthesize(data, rows, cert_dir, budget):
    from .planning import checked_plan

    fields = {f["id"]: f["name"] for r in data["records"].values() for f in r["fields"]}
    groups, scopes, base, preferred = {}, {}, set(), []
    affected = []
    for row in rows:
        if row["status"] != "REVIEW":
            continue
        try:
            contexts = [
                trace(data["functions"], c, row["consumer"], fields)
                for c in row["clients"]
                if any(u["kind"] == "move" for u in c["uses"])
            ]
        except ValueError as exc:
            row.update(status="BLOCKED", reason=str(exc))
            continue
        if not contexts:
            continue
        row["contexts"] = contexts
        edges = {(row["consumer"], row["field"])}
        scopes[row["record"]] = [
            (f["id"], f["name"]) for f in data["records"][row["record"]]["fields"]
        ]
        for ctx in contexts:
            scope = [(v["id"], v["name"]) for v in ctx["locals"]]
            scopes[ctx["uid"]] = scope
            ids = {i for i, _ in scope}
            for v in ctx["locals"]:
                base.update((v["id"], dep) for dep in v.get("depends", []) if dep in ids)
            edges.add((ctx["handle"], ctx["owner"]))
            edges.update((s["target"], ctx["owner"]) for s in ctx["stores"])
        fid = row["field"]
        groups[fid] = [
            dict(id="defer:" + fid, cost=1, kind="defer"),
            dict(id="unique:" + fid, cost=0, kind="unique_ptr", before=sorted(map(list, edges))),
        ]
        affected.append(row)
    if not groups:
        return None
    for scope in scopes.values():
        preferred.extend(key for key, _ in reversed(scope))
    problem = dict(nodes=preferred, before=sorted(map(list, base)), groups=groups)
    if cert_dir:
        cert_dir = cert_dir / "buffers"
        cert_dir.mkdir(exist_ok=True, parents=True)
    plan = checked_plan(problem, cert_dir, budget, preferred)
    plan.update(
        problem=problem,
        baseline_cost=len(groups),
        conditions=[
            "No other holds, reassignments or escapes beyond the local objects.",
            "The consumer may retain the address until destruction. The constructor may retain the pointer it receives.",
            "Review the C++ effects of reordering declarations, initializers and positional aggregate returns.",
        ],
    )
    if plan["status"] != "CHECKED":
        return plan
    sol = plan["solution"]
    order = {node: i for i, node in enumerate(sol["order"])}
    original = {node: i for i, node in enumerate(preferred)}
    for row in affected:
        fid = row["field"]
        row["selected"] = sol["selected"][fid].split(":", 1)[0]
        if row["selected"] == "defer":
            row.update(status="BLOCKED", reason="the selected plan defers the change to this field")
            continue
        row["orders"] = []
        for key in dict.fromkeys([row["record"]] + [c["uid"] for c in row["contexts"]]):
            scope = scopes[key]
            names = dict(scope)
            old = [name for _, name in scope]
            new = [name for _, name in sorted(scope, key=lambda p: -order[p[0]])]
            conflicts = [
                [names[a], names[b]]
                for a, b in groups[fid][1]["before"]
                if a in names and b in names and original[a] >= original[b]
            ]
            row["orders"].append(
                dict(
                    scope=(data["records"].get(key) or data["functions"][key])["name"],
                    current=old,
                    proposed=new,
                    conflicting_destructions=conflicts,
                )
            )
    return plan
