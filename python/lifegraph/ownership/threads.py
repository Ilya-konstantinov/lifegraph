"""Translate a closed std::thread launch to a finite SC model, per launch."""

from lifegraph.ownership.interleave import analyze


def require(ok, reason):
    if not ok:
        raise ValueError(reason)


def extract(workers, config, ops):
    replacements = config["concurrency"]["replace"]
    mutex = {"std::mutex::lock": "lock", "std::mutex::unlock": "unlock"}
    for cls, methods in config["concurrency"].get("mutexes", {}).items():
        mutex.update({cls + "::" + method: effect for effect, method in methods.items()})
    programs, origins, candidates = {}, {}, []
    critical = []
    fields = set()
    for i, fn in enumerate(workers):
        events = fn["worker"]
        require(events, "unsupported worker body · " + fn["name"])
        name = f"t{i}"
        code, sites, held = [], [], set()
        local = field = cls = pending = None
        active = False
        for e in events:
            at = e["location"]
            if e["kind"] == "load":
                require(
                    not local and e["field"] in config["shared_fields"], "unknown field · " + at
                )
                local, field, pending = e["local"], e["field"], at
                fields.add(field)
                continue
            method, receiver = e["callee"], e["receiver"]
            resource, op = ops.get(method, (None, None))
            if pending:
                require(
                    receiver == local and op == "acquire",
                    "intervening operation between load and acquire · " + at,
                )
            if method in mutex and "::" in receiver:
                verb = mutex[method]
                if verb == "lock":
                    require(receiver not in held, "mutex already locked · " + at)
                    held.add(receiver)
                else:
                    require(receiver in held, "mutex not locked · " + at)
                    held.remove(receiver)
                code.append(f"{verb} {receiver}")
            elif method in replacements and receiver == "this":
                changed = replacements[method]
                fields.add(changed)
                critical.append(held.copy())
                code.append("replace " + changed)
            elif receiver == local and op:
                if op == "acquire":
                    require(
                        pending and not active,
                        "pointer already acquired or no pending load · " + at,
                    )
                    critical.append(held.copy())
                    cls, active = resource, True
                    candidates.append(
                        dict(
                            token=name,
                            load=pending,
                            acquire=at,
                            offset=e["offset"],
                            field=field,
                            function=fn["name"],
                            resource=cls,
                        )
                    )
                    code.append(f"acquire {field} {name}")
                    pending = None
                else:
                    require(active and resource == cls, "no matching hold · " + at)
                    code.append(f"{op} {name}")
                    if op == "release":
                        critical.append(held.copy())
                        active = False
                        candidates[-1]["release"] = at
            else:
                raise ValueError("missing contract · " + method + " · " + at)
            sites.append(at)
        require(not held and not pending and not active, "unfinished operations · " + fn["name"])
        programs[name], origins[name] = code, sites
    require(len(fields) == 1 and candidates, "expected one shared field and at least one hold")
    require(
        set.intersection(*critical),
        "could not establish a common mutex for load, acquire, release and replace",
    )
    require(len({c["resource"] for c in candidates}) == 1, "inconsistent resource types")
    return (
        dict(
            complete=True,
            initial=sorted(fields),
            threads=programs,
            assumptions=[
                "Both threads start and join successfully. Only these two threads can access the shared object.",
                "The field initially holds one strong reference. Replace installs a fresh resource.",
                "Only contract effects are modeled. Use neither publishes the address nor changes the reference count.",
                "Operations are nonthrowing and sequentially consistent.",
            ],
        ),
        origins,
        candidates,
    )


def analyze_launches(functions, config, ops, errors, cert_dir):
    results = []
    for fn in functions.values():
        spawn = fn["spawn"]
        if not spawn:
            continue
        row = dict(launch=fn["name"], location=fn["location"], status="UNKNOWN")
        results.append(row)
        try:
            require(not errors, "incomplete index")
            require("workers" in spawn, spawn.get("error", "unknown thread launch"))
            require(all(w in functions for w in spawn["workers"]), "missing worker definition")
            workers = [functions[w] for w in spawn["workers"]]
            row["workers"] = [w["name"] for w in workers]
            model, origins, candidates = extract(workers, config, ops)
            row.update(model=model, origins=origins, candidates=candidates, checks=[])
            # Same source edit must affect every instance of the same acquisition.
            edits = {}
            for c in candidates:
                edits.setdefault((c["acquire"], c["offset"]), []).append(c["token"])
            choices = list(edits.values())
            if len(choices) > 1:
                choices.append([t for group in choices for t in group])
            for j, tokens in enumerate(choices):
                dest = cert_dir / f"threads-{len(results)}-{j}.lean" if cert_dir else None
                verdict = analyze(dict(model, remove=tokens), certificate=dest)
                if dest and dest.exists():
                    verdict["certificate"] = str(dest)
                if "witness" in verdict:
                    w = verdict["witness"]
                    cursor = dict.fromkeys(origins, 0)
                    w["locations"] = []
                    for line in w["schedule"]:
                        thread = line.split(":", 1)[0]
                        w["locations"].append(origins[thread][cursor[thread]])
                        cursor[thread] += 1
                row["checks"].append(dict(remove=tokens, **verdict))
            row["status"] = row["checks"][-1]["status"]
        except ValueError as exc:
            row["reason"] = str(exc)
    if not results:
        results.append(
            dict(launch="—", status="UNKNOWN", reason="no direct std::thread launch in the index")
        )
    return results
