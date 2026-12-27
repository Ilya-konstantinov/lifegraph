"""Generate conditional layout alternatives from project.index.resolve evidence.

Order vertices denote *positions in the enclosing type*, identified by USR.
The choice of changing a component declaration is shared by every occurrence.
A feasible order does not establish that release is the final destruction.
"""

from collections import defaultdict

from lifegraph.project.graph import SHARED_MODES


def generate(data):
    from lifegraph.architecture.inferred_owners import escape_index

    escapes = escape_index(data)
    records, plans = data["records"], data["plans"]
    members = {uid: {f["name"]: f for f in rec["fields"]} for uid, rec in records.items()}
    active_roots = set(plans) | {b["root"] for b in data["bindings"]}
    names = {
        f["id"]: records[r]["name"] + "::" + f["name"]
        for r in active_roots
        for f in records[r]["fields"]
        if f["id"]
    }
    nodes = sorted(names)
    blocked = set()
    before = set()
    conditional = set()
    evidence = []
    groups = {}
    incomplete = bool(data.get("errors") or data.get("skipped"))
    if incomplete:
        blocked.add("Incomplete project index. Field changes are excluded.")

    def resolve(note):
        root = note["root"]
        receiver, _, name = note["field"].partition(".")
        field = members[root].get(receiver, {})
        component = members.get(field.get("target"), {}).get(name, {})
        return field, component

    invalid, fixed_storage = set(), set()
    for note in data.get("unknown", []):
        recv, dep = resolve(note)
        if dep.get("id"):
            invalid.add(dep["id"])
        root = note["root"]
        fixed_storage.update(f["id"] for f in members[root].values())
        blocked.add(f"{records[root]['name']}::{note['field']} · ambiguous binding")

    # A conflict in one root disables the same source edit in every root.
    links = defaultdict(list)
    targets = defaultdict(set)
    affected = set()
    for b in data["bindings"]:
        if b["mode"] not in SHARED_MODES:
            continue
        r = b["root"]
        recv, dep = resolve(b)
        did = dep.get("id")
        owner = members[r].get(b["targets"][0], {}) if len(b["targets"]) == 1 else {}
        if did:
            affected.add(did)
        leak = next(
            (escapes[k] for k in (did, recv.get("id"), owner.get("id")) if k in escapes), None
        )
        if leak:
            invalid.add(did)
            fixed_storage.update(f["id"] for f in members[r].values())
            blocked.add(f"{records[r]['name']}::{b['field']} · reference escapes · {leak}")
            continue
        if (
            not did
            or not recv.get("id")
            or not owner.get("id")
            or recv["mode"] in ("raw/ref", "weak_ptr")
            or owner["mode"] in ("raw/ref", "weak_ptr")
            or not dep["target"]
            or dep["target"] != owner["target"]
            or dep["mode"] != b["mode"]
            or not b.get("sites")
        ):
            blocked.add(f"{records[r]['name']}::{b['field']} · insufficient evidence")
            invalid.add(did)
            fixed_storage.update(f["id"] for f in members[r].values())
            continue
        targets[r, recv["id"], did].add(owner["id"])
        links[did].append((b, recv, owner))
    for (r, _, did), choices in targets.items():
        if len(choices) > 1:
            invalid.add(did)
            blocked.add(f"{records[r]['name']} · multiple targets for {did}")

    storage = defaultdict(set)
    for did in sorted(links):
        contexts = links[did]
        if incomplete or did in invalid:
            fixed_storage.update(f["id"] for _, _, f in contexts)
            continue
        edges = set()
        group = "field:" + did
        for b, recv, owner in contexts:
            r = b["root"]
            u, v = recv["id"], owner["id"]
            edges.add((u, v))
            conditional.add((r, recv["name"], owner["name"], b["field"]))
            evidence.append(
                dict(
                    group=group,
                    root=r,
                    field=b["field"],
                    receiver=u,
                    owner=v,
                    root_name=records[r]["name"],
                    receiver_name=recv["name"],
                    owner_name=owner["name"],
                    sites=b["sites"],
                    destructor=b.get("destructor"),
                )
            )
            if (
                owner["mode"] == "shared_ptr"
                and owner["target"] in records
                and owner["target"] != r
            ):
                storage[v].add("borrow:" + did)
        groups[group] = [
            dict(id="retain:" + did, kind="retain", cost=1, before=[]),
            dict(
                id="borrow:" + did,
                kind="borrow",
                cost=0,
                before=sorted(map(list, edges)),
                assumptions=[
                    "All instances of the affected field are accounted for.",
                    "The owner remains unchanged and outlives every consumer.",
                    "Other holds do not extend the lifetime of the consumer. "
                    "The reference stays within this interval and the reference count has no observable effects.",
                ],
            ),
        ]

    for uid in sorted(storage.keys() - fixed_storage - affected):
        groups["storage:" + uid] = [
            dict(id="preserve_storage:" + uid, kind="preserve_storage", cost=1, before=[]),
            dict(
                id="value:" + uid,
                kind="value",
                cost=0,
                before=[],
                requires=sorted(storage[uid]),
                assumptions=[
                    "Check whether the address escapes the owner and whether the owner is copied or moved.",
                    "Embedding the type and changing the ABI, address and constructors are acceptable.",
                    "The object requires no null state, polymorphism or independent lifetime.",
                ],
            ),
        ]

    # project.index.resolve stores ctor/initializer evidence as file:line and
    # binding constraints as the exact dotted receiver.field path. Matching
    # just (u,v) would silently erase independent constructor constraints.
    for r, plan in plans.items():
        for left, right, reason in plan["constraints"]:
            if (r, left, right, reason) not in conditional:
                before.add((members[r][left]["id"], members[r][right]["id"]))
    evidence.sort(key=lambda e: (e["group"], e["root"], e["receiver"], e["owner"]))
    return dict(
        nodes=nodes,
        before=sorted(map(list, before)),
        groups=groups,
        evidence=evidence,
        blocked=sorted(blocked),
        names=dict(sorted(names.items())),
    )
