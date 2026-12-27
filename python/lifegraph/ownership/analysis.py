"""Contract-based inventory. Only closed paths can enter the proof adapter."""

from collections import Counter, defaultdict, deque

from .contracts import operations


def expand(functions, uid, stack=()):
    if uid in stack or len(stack) >= 10:
        raise ValueError("recursive call or expansion depth limit reached")
    fn = functions.get(uid, {})
    if not fn.get("hold_paths"):
        raise ValueError("missing closed summary for " + fn.get("name", uid))
    result = []
    for path in fn["hold_paths"]:
        paths = [[]]
        for event in path:
            if "alias" in event:
                continue  # strict adapter admits only aliases of the sole parameter
            if event.get("helper"):
                sub = expand(functions, event["usr"], stack + (uid,))
                if len(paths) * len(sub) > 64:
                    raise ValueError("more than 64 paths")
                paths = [
                    p + [dict(s, context=event["location"]) for s in suffix]
                    for p in paths
                    for suffix in sub
                ]
            else:
                for p in paths:
                    p.append(event)
            if any(len(p) > 128 for p in paths):
                raise ValueError("more than 128 events")
        result.extend(paths)
        if len(result) > 64:
            raise ValueError("more than 64 paths")
    return result


def key(e):
    return e["location"], e["offset"], e["usr"]


def lower(paths, entry, ops, target):
    """Match fungible holds LIFO. Require the exact same source edit on every path."""
    traces, origins = [], []
    drops = defaultdict(set)
    target_token = None
    ids = {}
    for path in paths:
        stack, trace, locations = [], [], []
        if entry["holds"]:
            stack.append("entry")
            trace.append(("acquire", "entry"))
            locations.append("entry")
        for e in path:
            cls, op = ops.get(e["callee"], (None, None))
            if cls != entry["resource"] or not e["usr"]:
                raise ValueError("unknown effect of " + e["callee"] + " " + e["location"])
            site = key(e)
            if op == "acquire":
                token = ids.setdefault(site, "hold" + str(len(ids)))
                if site == target:
                    target_token = token
                stack.append(token)
            elif not stack:
                raise ValueError("no active hold at " + e["location"])
            elif op == "release":
                token = stack.pop()
                drops[site].add((token, "context" in e))
            else:
                token = stack[-1]
            trace.append((op, token))
            locations.append(e["location"])
        if any(t != "entry" for t in stack):
            raise ValueError("hold extends beyond the function")
        traces.append(trace)
        origins.append(locations)
    if target_token is None:
        raise ValueError("no exact match for the acquisition site")
    remove_sites = []
    for site, tokens in drops.items():
        if any(t == target_token for t, _ in tokens):
            if tokens != {(target_token, False)}:
                raise ValueError("multiple holds or contexts share a release")
            remove_sites.append(dict(location=site[0], offset=site[1]))
    return traces, origins, target_token, remove_sites


def reach(functions, uid, names):
    # May-call chain only. A matching name is insufficient to infer interference.
    queue = deque([(uid, [])])
    seen = {uid}
    while queue:
        fn, chain = queue.popleft()
        for e in functions[fn]["events"]:
            if e["callee"] in names:
                return chain + [e["location"]]
            to = e["usr"]
            if to in functions and to not in seen:
                seen.add(to)
                queue.append((to, chain + [e["location"]]))
    return []


def protected_trace(fn, site, rules, ops):
    """Quotient by stuttering: any finite number of inert uses leaves both holds active."""
    guard = fn.get("guarded")
    if not guard or guard["local"] != site["receiver_id"]:
        raise ValueError("no closed interval under an RAII lock")
    matches = [
        r
        for r in rules
        if r["resource"] == site["resource"]
        and all(guard[k] == r[k] for k in ("guard", "mutex", "container", "getter"))
    ]
    if len(matches) != 1:
        raise ValueError("no unique protection contract for " + guard["mutex"])
    rule = matches[0]
    for effect in guard["effects"]:
        if effect in ops or effect not in rule["preserves"]:
            raise ValueError("unknown effect inside the critical section · " + effect)
    events = [e for e in fn["events"] if e["callee"] in ops]
    if len(events) != 2 or key(events[0]) != key(site):
        raise ValueError("expected one local interval")
    drop = events[1]
    if drop["receiver_id"] != guard["local"] or ops[drop["callee"]] != (
        site["resource"],
        "release",
    ):
        raise ValueError("release receiver mismatch")
    traces = [
        [("acquire", "container"), ("acquire", "local"), ("use", "local"), ("release", "local")]
    ]
    origins = [
        [guard["getter_site"], site["location"], "abstract protected interval", drop["location"]]
    ]
    return traces, origins, "local", [dict(location=drop["location"], offset=drop["offset"])]


def analyze(functions, records, config, errors, cert_dir=None):
    ops = operations(config)
    sites, callbacks = [], []
    signatures = defaultdict(set)
    by_name = defaultdict(list)
    for uid, fn in functions.items():
        by_name[fn["name"]].append(uid)
        for e in fn["events"]:
            if e["callee"] in config.get("callbacks", []):
                for cb in e["callbacks"]:
                    callbacks.append(
                        dict(
                            function=fn["name"],
                            location=e["location"],
                            callback=functions.get(cb, {}).get("name", cb),
                            id=cb,
                            caller=uid,
                            payloads=e["payloads"],
                        )
                    )
            if e["callee"] in ops and e["arity"] == 0 and e["usr"]:
                signatures[e["callee"]].add(e["usr"])
                cls, op = ops[e["callee"]]
                sites.append(dict(e, function=fn["name"], caller=uid, resource=cls, op=op))
    sites.sort(key=lambda e: (e["location"].rsplit(":", 1)[0], e["offset"], e["caller"]))
    for name in ops:
        if len(signatures[name]) > 1 or len(by_name[name]) > 1:
            errors.append("ambiguous operation " + name)
        elif not signatures[name] and not by_name[name]:
            errors.append("operation not found · " + name)
    seen_calls = {e["callee"] for fn in functions.values() for e in fn["events"]}
    for name in config.get("callbacks", []) + config.get("unlock", []):
        if name not in seen_calls:
            errors.append("no calls match the contract for " + name)
    fields = {
        r["name"] + "::" + f["name"]
        for r in records.values()
        for f in r["fields"]
        if f["mode"] == "shared"
    }
    for field in config.get("shared_fields", []):
        if field not in fields:
            errors.append("contract does not apply to field " + field)
    for name in config.get("entries", {}):
        if len(by_name[name]) != 1:
            errors.append("ambiguous or missing entry point " + name)
    if cert_dir:
        cert_dir.mkdir(parents=True, exist_ok=False)
    results, joint = [], []
    groups = defaultdict(list)
    releases = [e for e in sites if e["op"] == "release"]
    for site in sites:
        if site["op"] != "acquire":
            continue
        uid = site["caller"]
        fn = functions[uid]
        entry = config.get("entries", {}).get(fn["name"])
        hints = [
            e["location"]
            for e in releases
            if e["caller"] == uid
            and e["offset"] > site["offset"]
            and e["receiver_id"]
            and e["receiver_id"] == site["receiver_id"]
        ]
        row = dict(
            function=fn["name"],
            resource=site["resource"],
            receiver=site["receiver"],
            location=site["location"],
            offset=site["offset"],
            possible_releases=hints,
            status="UNKNOWN",
        )
        results.append(row)
        try:
            if errors:
                raise ValueError("incomplete index or conflicting contracts")
            if sum(key(e) == key(site) for e in fn["events"]) != 1:
                raise ValueError("ambiguous acquisition site")
            if not entry and fn.get("guarded") and config.get("protected"):
                traces, origins, token, edits = protected_trace(fn, site, config["protected"], ops)
                row.update(rule="protected", guard=fn["guarded"])
            elif not entry:
                chain = reach(functions, uid, config.get("unlock", []))
                if chain:
                    row["possible_unlock_chain"] = chain
                cbs = [cb for cb in callbacks if cb["caller"] == uid]
                if cbs:
                    row["callback_releases"] = [
                        e["location"]
                        for e in releases
                        if e["resource"] == site["resource"]
                        and any(e["caller"] == cb["id"] for cb in cbs)
                    ]
                    row["payload_links"] = [
                        dict(
                            payload=p,
                            registration=cb["location"],
                            callback=cb["callback"],
                            release=e["location"],
                        )
                        for cb in cbs
                        for p in cb["payloads"]
                        if p["source"] == site["receiver"] and p["source"]
                        for e in releases
                        if e["caller"] == cb["id"]
                        and e["receiver_id"] == p["field"]
                        and e["resource"] == site["resource"]
                    ]
                    raise ValueError("ownership transfer to the callback is unproven")
                if not hints:
                    raise ValueError("no local endpoint for the hold")
                if chain:
                    raise ValueError("missing summary of possible ownership changes during unlock")
                raise ValueError("unknown owners at entry or unmodeled call effects")
            else:
                traces, origins, token, edits = lower(expand(functions, uid), entry, ops, key(site))
                row["rule"] = "isolated"
            if any(
                sum(
                    e["location"] == edit["location"] and e["offset"] == edit["offset"]
                    for e in fn["events"]
                )
                != 1
                for edit in edits
            ):
                raise ValueError("ambiguous release site")
            row.update(paths=traces, origins=origins, token=token, release_sites=edits)
            from lifegraph.formal.holds import check

            dest = cert_dir / f"hold-{len(results)}.lean" if cert_dir else None
            row.update(check(traces, {token}, dest))
            if dest and dest.exists():
                row["certificate"] = str(dest)
            if row["status"] in ("PROVED", "REFUTED"):
                groups[uid].append(row)
        except ValueError as exc:
            row["reason"] = str(exc)
    choices = []
    for uid, rows in groups.items():
        if len(rows) > 1:
            tokens = [r["token"] for r in rows]
            dest = cert_dir / f"joint-{len(joint)}.lean" if cert_dir else None
            verdict = check(rows[0]["paths"], set(tokens), dest)
            joint.append(dict(function=functions[uid]["name"], tokens=tokens, **verdict))
            from lifegraph.ownership.minimize import optimize

            dest = cert_dir / f"optimum-{len(choices)}.lean" if cert_dir else None
            answer = optimize(rows[0]["paths"], tokens, certificate=dest)
            choices.append(
                dict(
                    function=functions[uid]["name"],
                    sources={r["token"]: r["location"] for r in rows},
                    **answer,
                )
            )
    launches = []
    if "concurrency" in config:
        from lifegraph.ownership.threads import analyze_launches

        launches = analyze_launches(functions, config, ops, errors, cert_dir)
    return dict(
        model=config,
        optima=choices,
        launches=launches,
        sites=sites,
        callbacks=callbacks,
        results=results,
        joint=joint,
        totals=dict(Counter(e["op"] for e in sites)),
        statuses=dict(Counter(r["status"] for r in results)),
    )


def display_ownership(report):
    print("Ownership events", report["totals"], "· hold removal", report["statuses"])
    if report["launches"]:
        print("Function results below are independent of any specific thread launch.")
    for row in report["results"]:
        print(
            "[" + row["status"] + "]",
            row["function"],
            row["receiver"],
            row["location"],
            row.get("reason", ""),
        )
        if row.get("rule") == "protected":
            print(
                "  Assumption ·",
                row["guard"]["mutex"],
                "is held,",
                row["guard"]["getter"],
                "preserves ownership, and all nested calls maintain protection",
            )
        for link in row.get("payload_links", []):
            print("  Possible link ·", link["registration"], "→", link["callback"], link["release"])
        for edit in row.get("release_sites", []):
            print("  Matching release ·", edit["location"])
    for opt in report["optima"]:
        print(
            "[OPTIMUM]",
            opt["function"],
            opt["status"],
            "· remove",
            opt["removed"],
            "· operations saved across all paths",
            opt["operations_saved"],
            opt.get("reason", ""),
        )
    for launch in report["launches"]:
        print("[THREADS]", launch["launch"], launch.get("workers", []), "· this launch only")
        if not launch.get("checks"):
            print("  [UNKNOWN]", launch.get("reason", ""))
        for check in launch.get("checks", []):
            print(
                "  [" + check["status"] + "]",
                check["remove"],
                "· schedules",
                check.get("schedules", 0),
                check.get("reason", ""),
            )
            w = check.get("witness")
            if w:
                for i, (op, at) in enumerate(zip(w["schedule"], w["locations"])):
                    print("   *" if i == w["event_index"] else "    ", op, at)
    for row in report["joint"]:
        print("[JOINT]", row["function"], row["status"])
    print(
        "Results apply to the model under the specified contracts. Verify combined edits separately."
    )
