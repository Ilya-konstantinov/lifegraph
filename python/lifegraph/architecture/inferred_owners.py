"""Find a common containing owner for fresh instances shared by value members."""

from collections import defaultdict


def escape_index(data, matched=False):
    escapes = {}
    for fn in data.get("functions", {}).values():
        copies = {(e["src"][1], e["location"]) for e in fn.get("promotion") or [] if e["src"]}
        for e in fn.get("escapes", []):
            if matched and e["reason"] == "assignment" and (e["field"], e["location"]) in copies:
                continue
            escapes[e["field"]] = e["reason"] + " · " + e["location"]
    return escapes


def promote(data, problem, blocked):
    records = data["records"]
    fields = {f["id"]: f for r in records.values() for f in r["fields"]}
    occurrences = defaultdict(set)
    for f in fields.values():
        occurrences[f["target"]].add(f["id"])
    invalid = escape_index(data, matched=True)
    ctors = defaultdict(list)
    for fn in data["functions"].values():
        if fn["kind"] == "ctor":
            ctors[fn["parent"]].append(fn)
        for fid, site in fn["changes"]:
            invalid[fid] = "mutation · " + site
    result, baseline = [], 0
    for root, methods in sorted(ctors.items()):
        if root not in records or not any(m.get("promotion") for m in methods):
            continue
        name = records[root]["name"]
        if len(methods) != 1:
            blocked.append(name + " · multiple constructors")
            continue
        slots, resources = {}, defaultdict(list)
        for e in methods[0]["promotion"]:
            dst = tuple(e["dst"])
            src = tuple(e["src"] or ())
            if dst in slots or (src and src not in slots) or any(k not in fields for k in dst):
                blocked.append(name + " · ambiguous assignment · " + e["location"])
                break
            slots[dst] = slots[src] if src else dst
            resources[slots[dst]].append(e)
        else:
            for (_, fid), events in resources.items():
                if len(events) < 2:
                    continue
                clients = [e["dst"][0] for e in events]
                refs = [e["dst"][1] for e in events]
                reason = next((invalid[k] for k in clients + refs if k in invalid), None)
                if (
                    len(set(clients)) != len(clients)
                    or not fields[fid]["target"]
                    or any(occurrences[fields[k]["target"]] != {k} for k in clients)
                    or any(
                        "field:" + k in problem["groups"]
                        or fields[k]["target"] != fields[fid]["target"]
                        for k in refs
                    )
                ):
                    reason = "ambiguous field context"
                if reason:
                    blocked.append(name + " · " + reason)
                    continue
                paths = [fields[a]["name"] + "." + fields[b]["name"] for a, b in zip(clients, refs)]
                group = "promote:" + fid
                owner = "owner:" + fid
                problem["nodes"].extend(k for k in clients + [owner] if k not in problem["nodes"])
                label = name + " · " + fields[fid]["type"] + " · " + ", ".join(paths)
                problem["groups"][group] = [
                    dict(id="keep:" + fid, kind="retain", cost=len(refs), location=label),
                    dict(
                        id="lift:" + fid,
                        kind="transfer_to_root",
                        cost=1,
                        location=label,
                        before=[[k, owner] for k in clients],
                        owner=name,
                        assumptions=[
                            "Declare the owner before the consumers and create the resource before first access.",
                            "Check copies, moves, address escapes and other instances.",
                            "Changes to the ABI, destruction timing and reference count semantics are acceptable.",
                        ],
                    ),
                ]
                baseline += len(refs)
                result.append(
                    dict(
                        group=group,
                        root=root,
                        owner=name,
                        node=owner,
                        clients=paths,
                        type=fields[fid]["type"],
                        events=events,
                    )
                )
    return result, baseline
