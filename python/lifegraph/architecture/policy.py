"""Generate choices from a user's explicit lifetime model (version 1).

Each object is a named end-of-lifetime event. An owner is a distinct
enclosing object, able to keep the resource until its own end. A region
ends at the end of its owner. The same owner can be shared by many resources.
Before edges are strict. A declaration of a candidate asserts that retaining
the resource until that event is valid, including its initial availability
and any change to destruction side effects. These are input assumptions.
"""

import re


def _check(test, reason):
    if not test:
        raise ValueError(reason)


def _schema(value, fields, path):
    _check(
        isinstance(value, dict) and value.keys() == set(fields),
        f"{path} · required fields " + ", ".join(fields),
    )


def _identifier(name):
    _check(
        isinstance(name, str) and re.fullmatch(r"[A-Za-z_][A-Za-z_0-9.-]*", name),
        f"invalid name {name!r}",
    )
    return name


def _names(value, path):
    _check(isinstance(value, list) and value, f"{path} · expected a nonempty array")
    unique = {_identifier(s) for s in value}
    _check(len(value) == len(unique), f"{path} · duplicate name")
    return unique


def _mapping(value, path):
    _check(isinstance(value, dict), f"{path} · expected a dictionary")
    return sorted(_identifier(key) for key in value)


def _cost(value, path):
    _check(type(value) is int and value >= 0, f"{path} · expected a nonnegative integer")
    return value


def _node(obj):
    return "policy:object:" + obj


def generate(model):
    """Return a solver input plus assumptions and the all-retained price.

    Clients, proposed owners and regions are supplied, not inferred. Owners
    and clients must be distinct for a direct, strict outlives relation.
    A cycle among different groups is left for the global solver.
    """
    _schema(model, ["version", "objects", "before", "regions", "resources"], "policy")
    _check(type(model["version"]) is int and model["version"] == 1, "expected format version 1")
    objects = _names(model["objects"], "objects")
    _check(isinstance(model["before"], list), "before · expected an array")
    before = set()
    for edge in model["before"]:
        _check(isinstance(edge, list) and len(edge) == 2, "before · expected a pair")
        a, b = map(_identifier, edge)
        _check(a in objects and b in objects and a != b, f"invalid ordering constraint {edge}")
        _check((a, b) not in before, f"duplicate ordering constraint {edge}")
        before.add((a, b))

    groups = {}
    region_owner = {}
    for region in _mapping(model["regions"], "regions"):
        entry = model["regions"][region]
        _schema(entry, ["owner", "open_cost"], region)
        owner = _identifier(entry["owner"])
        _check(owner in objects, f"{region} · unknown owner {owner}")
        region_owner[region] = owner
        price = _cost(entry["open_cost"], region)
        groups["policy:gate:" + region] = [
            dict(id="policy:closed:" + region, cost=0, kind="closed", region=region, before=[]),
            dict(
                id="policy:open:" + region,
                cost=price,
                kind="open",
                region=region,
                owner=owner,
                before=[],
            ),
        ]

    baseline = 0
    resources = model["resources"]
    _check(_mapping(resources, "resources"), "no resources")
    for rid in sorted(resources):
        item = resources[rid]
        _schema(item, ["clients", "retain_cost", "owners", "regions"], rid)
        clients = _names(item["clients"], rid + ".clients")
        _check(clients <= objects, f"{rid} · unknown clients {sorted(clients - objects)}")
        price = _cost(item["retain_cost"], rid)
        baseline += price
        choices = [
            dict(id="policy:retain:" + rid, cost=price, kind="retain", resource=rid, before=[])
        ]
        for field in ["owners", "regions"]:
            options = item[field]
            for label in _mapping(options, rid + "." + field):
                is_region = field == "regions"
                owner = region_owner.get(label) if is_region else label
                _check(owner in objects, f"{rid} · unknown candidate {field}.{label}")
                _check(owner not in clients, f"{rid} · owner {owner} is also a client")
                kind = "region" if is_region else "transfer"
                candidate = dict(
                    id=f"policy:{kind}:{rid}:{label}",
                    kind=kind,
                    resource=rid,
                    owner=owner,
                    cost=_cost(options[label], rid + "." + label),
                    before=[[_node(client), _node(owner)] for client in sorted(clients)],
                )
                if is_region:
                    candidate.update(region=label, requires=["policy:open:" + label])
                choices.append(candidate)
        groups["policy:resource:" + rid] = choices
    return dict(
        nodes=[_node(n) for n in sorted(objects)],
        before=[[_node(a), _node(b)] for a, b in sorted(before)],
        groups=groups,
        baseline_cost=baseline,
        assumptions=[
            "Clients, candidates and costs are specified manually. All accesses are accounted for.",
            "Each candidate is available before first use and retains the resource until the end of the owner's lifetime.",
            "Clients finish all accesses within their lifetimes. Changes in destruction timing are acceptable.",
            "The cost of opening a region is counted once. Capacity and alignment are assumed sufficient.",
        ],
    )
