"""Derive allocation intervals from a closed, sequential subset of indexed C++.

All object identities are per invocation. Helpers are substituted at call sites;
a null summary is never taken as an empty one.
"""

from collections import defaultdict

from lifegraph.formal.placement import verify
from lifegraph.ownership.regions import analyze


def expand(functions, root):
    objects, events = {}, []
    calls = 0

    def visit(uid, arguments, stack):
        nonlocal calls
        calls += 1
        if uid in stack or len(stack) >= 24 or calls > 256:
            raise ValueError("recursion detected or expansion budget exhausted")
        fn = functions[uid]
        summary = fn["inference"]
        if len(summary["params"]) != len(arguments):
            raise ValueError("incompatible parameters for " + fn["name"])
        env = dict(zip(summary["params"], arguments))

        def resolve(name):
            obj = env[name]
            if "end" in objects[obj]:
                raise ValueError("access after release · " + fn["name"] + " · " + name)
            return obj

        for e in summary["events"]:
            if len(events) >= 1024:
                raise ValueError("event budget exhausted")
            op = e["op"]
            step = len(events)
            at = e["location"]
            event = dict(step=step, op=op, function=fn["name"], location=at)
            events.append(event)
            if op == "alloc":
                if stack:
                    raise ValueError("callee performs its own allocation · " + at)
                obj = e["id"]
                env[obj] = obj
                objects[obj] = dict(
                    start=step,
                    size=e["size"],
                    align=e["align"],
                    type=e["type"],
                    allocation=at,
                    uses=[],
                    clients=[],
                    aliases=[],
                )
            elif op == "call":
                args = [resolve(arg) for arg in e["args"]]
                event.update(args=args, callee=e["name"])
                for obj in set(args):
                    objects[obj]["uses"].append(step)
                    if e["name"] not in objects[obj]["clients"]:
                        objects[obj]["clients"].append(e["name"])
                target = functions.get(e["callee"], {})
                if target.get("inference") is None:
                    raise ValueError("unknown effect or address escape · " + e["name"] + " · " + at)
                visit(e["callee"], args, stack + (uid,))
                continue
            elif op == "alias":
                obj = resolve(e["source"])
                env[e["id"]] = obj
                event["alias"] = e["id"]
                objects[obj]["aliases"].append(dict(name=e["id"], location=at))
                objects[obj]["uses"].append(step)
            else:
                obj = resolve(e["id"])
                if op == "free":
                    objects[obj].update(
                        end=step, freed_by=fn["name"], release=at, delegated=bool(stack)
                    )
                elif op == "use":
                    objects[obj]["uses"].append(step)
                    if fn["name"] not in objects[obj]["clients"]:
                        objects[obj]["clients"].append(fn["name"])
                else:
                    raise ValueError("unsupported event · " + at)
            event["object"] = obj

    visit(root, [], ())
    for name, obj in objects.items():
        if "end" not in obj:
            raise ValueError("no confirmed release for " + name)
    for name, obj in objects.items():
        obj["last_observation"] = obj["uses"][-1] if obj["uses"] else obj["start"]
        obj["enclosing_owners"] = [
            other
            for other, r in objects.items()
            if not r["delegated"]
            and not obj["delegated"]
            and r["start"] < obj["start"]
            and r["end"] > obj["end"]
        ]
    return objects, events


def infer(data, problem, blocked):
    """Offer one backing allocation per frame or reuse an enclosing owner's block."""
    result = []
    baseline = 0
    functions = data["functions"]
    groups = problem["groups"]
    for uid in sorted(functions):
        fn = functions[uid]
        facts = fn.get("inference")
        if not facts or facts["params"] or not any(e["op"] == "alloc" for e in facts["events"]):
            continue
        scope = dict(function=fn["name"], uid=uid, location=fn["location"])
        result.append(scope)
        try:
            records, events = expand(functions, uid)
        except ValueError as exc:
            scope.update(status="UNKNOWN", reason=str(exc))
            blocked.append(fn["name"] + " · " + str(exc))
            continue
        scope.update(status="ANALYZED", objects=records, events=events)
        eligible = [n for n, r in records.items() if not r["delegated"]]
        if len(eligible) < 2:
            scope["reason"] = "fewer than two objects released locally"
            continue
        if len(records) > 32:
            scope.update(status="UNKNOWN", reason="more than 32 allocations in one function")
            blocked.append(fn["name"] + " · " + scope["reason"])
            continue
        prefix = "auto:" + uid + ":"
        scope["prefix"] = prefix
        assumptions = [
            "The model assumes normal completion. Review exceptions and allocator effects.",
            "Preserve the lifetime of each object and ensure correct block alignment.",
        ]
        baseline += len(eligible)
        groups[prefix + "gate"] = [
            dict(id=prefix + "closed", kind="closed", cost=0, location=fn["name"]),
            dict(id=prefix + "open", kind="open", cost=1, location=fn["name"]),
        ]
        for n in eligible:
            obj = records[n]
            label = fn["name"] + "::" + n
            choices = [dict(id=prefix + "heap:" + n, kind="heap", location=label, cost=1)]
            for owner in obj["enclosing_owners"]:
                choices.append(
                    dict(
                        id=prefix + "attach:" + n + ":" + owner,
                        kind="transfer",
                        owner=owner,
                        location=label,
                        cost=0,
                        assumptions=assumptions,
                        requires=[prefix + "heap:" + owner],
                    )
                )
            choices.append(
                dict(
                    id=prefix + "pool:" + n,
                    kind="region",
                    owner=fn["name"],
                    cost=0,
                    location=label,
                    assumptions=assumptions,
                    requires=[prefix + "open"],
                )
            )
            groups[prefix + "object:" + n] = choices
    return result, baseline


def check_layout(scopes, problem, solution, cert_dir):
    """Reconstruct storage by selected owner and check the actual byte ranges."""
    checks = []
    for i, scope in enumerate(scopes):
        if "prefix" not in scope:
            continue
        prefix = scope["prefix"]
        objects = scope["objects"]
        partitions = defaultdict(list)
        for name, obj in objects.items():
            group = prefix + "object:" + name
            if obj["delegated"]:
                continue
            chosen = next(
                v for v in problem["groups"][group] if v["id"] == solution["selected"][group]
            )
            owner = None if chosen["kind"] == "region" else chosen.get("owner", name)
            partitions[owner].append(name)
            obj["strategy"] = chosen["kind"]
        rows = []
        for owner, names in partitions.items():
            if owner is None:
                begin, finish = 0, len(scope["events"])
            else:
                if owner not in names:
                    raise ValueError("missing owner of the storage block")
                begin, finish = objects[owner]["start"], objects[owner]["end"]
            trace = []
            for name in names:
                obj = objects[name]
                trace.extend(
                    [
                        dict(
                            op="alloc",
                            id=name,
                            size=obj["size"],
                            align=obj["align"],
                            t=obj["start"],
                        ),
                        dict(op="free", id=name, t=obj["end"]),
                    ]
                )
            layout = analyze({"events": sorted(trace, key=lambda e: e["t"])})
            if layout["status"] != "CHECKED":
                raise ValueError(layout["reason"])
            arena = layout["arena"]
            for name in names:
                obj = objects[name]
                rows.append(
                    dict(
                        id=name,
                        region=owner or "@frame",
                        offset=arena["offsets"][name],
                        owner_start=begin,
                        owner_end=finish,
                        capacity=arena["bytes"],
                        base_align=arena["alignment"],
                        **{k: obj[k] for k in ("start", "end", "size", "align", "uses")},
                    )
                )
        dest = cert_dir / f"placement-{i}.lean" if cert_dir else None
        verdict = verify(rows, dest)
        if verdict["status"] != "PROVED":
            raise ValueError(verdict["reason"])
        if dest:
            verdict["certificate"] = str(dest)
        checks.append(dict(function=scope["function"], rows=rows, **verdict))
        scope["blocks"] = len(partitions)
        scope["allocations"] = len(rows)
    return checks
