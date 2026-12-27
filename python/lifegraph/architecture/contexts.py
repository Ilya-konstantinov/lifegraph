"""Combine per-launch constraints without promoting them to unrestricted rewrites."""

from collections import defaultdict

from lifegraph.ownership.interleave import analyze


def _schedule(group, sites, index, removed):
    needs = []
    for site, tokens in sites.items():
        local = set(tokens)
        if local & removed and not local <= removed:
            raise ValueError("partial edit at a launch site")
        needs.append(("omit:" if local <= removed else "pin:") + site)
    return dict(id=f"{group}:{index}", kind="schedule", cost=0, requires=needs)


def add_launches(problem, data, blocked):
    launches = data.get("ownership", {}).get("launches", [])
    if not launches:
        return {}, []
    if any(not launch.get("checks") for launch in launches):
        blocked.append("Incomplete launch model. Worker thread choices are disabled.")
        return {}, []
    groups = problem["groups"]
    by_site = {}
    scopes = []
    for i, launch in enumerate(launches):
        mapped = defaultdict(list)
        for c in launch["candidates"]:
            site = (c["acquire"], c["offset"])
            if site not in by_site:
                gid = "thread:" + str(len(by_site))
                by_site[site] = gid
                groups[gid] = [
                    dict(id="pin:" + gid, kind="pin", cost=1, location=site[0]),
                    dict(id="omit:" + gid, kind="omit_in_launches", cost=0, location=site[0]),
                ]
            mapped[by_site[site]].append(c["token"])
        # One alternative per verified subset. Each implies every local
        # decision, including retained sites. Shared source sites unify launches.
        gid = "launch:" + str(i)

        options = [_schedule(gid, mapped, 0, set())]
        for j, c in enumerate(launch["checks"], 1):
            if c["status"] == "PROVED":
                options.append(_schedule(gid, mapped, j, set(c["remove"])))
            elif c["status"] == "UNKNOWN":
                blocked.append(launch["launch"] + " · " + c.get("reason", "no schedule check"))
        groups[gid] = options
        scopes.append((launch, mapped))
    return by_site, scopes


def recheck_launches(scopes, solution, cert_dir):
    checks = []
    for i, (launch, mapped) in enumerate(scopes):
        remove = [t for g in mapped if solution["selected"][g] == "omit:" + g for t in mapped[g]]
        if not remove:
            continue
        dest = cert_dir / f"architecture-launch-{i}.lean" if cert_dir else None
        verdict = analyze(dict(launch["model"], remove=remove), certificate=dest)
        if verdict["status"] != "PROVED":
            raise ValueError("recheck failed · " + launch["launch"])
        checks.append(dict(launch=launch["launch"], remove=remove, **verdict))
    return checks
