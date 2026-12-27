"""Global choice of ownership strategies for a finite set of indexed contexts."""

import argparse
import json
from collections import defaultdict
from pathlib import Path

from lifegraph.architecture.solver import solve
from lifegraph.ownership.contracts import unique

from .planning import checked_plan


def problem_from(generated):
    return {k: generated[k] for k in ("nodes", "before", "groups")}


def extend_lifetimes(problem, evidence):
    """Distinguish closing a root slot from losing the last retained reference.

    end(x) bounds destruction of the resource in slot x after every known
    retainer. A borrow must end before its guarantor releases the root slot.
    Bounds need not be tight. They cannot postpone actual C++ destruction.
    """
    ends = {e["owner"]: "end:" + e["owner"] for e in evidence}
    problem["nodes"].extend(sorted(ends.values()))
    problem["before"].extend([[u, v] for u, v in sorted(ends.items())])
    for e in evidence:
        u, v = e["receiver"], e["owner"]
        last = ends.get(u, u)
        for opt in problem["groups"][e["group"]]:
            if opt["kind"] == "retain":
                opt["before"].append([last, ends[v]])
            elif last != u:
                opt["before"].append([last, v])
    return ends


def add_policy(problem, data, path, ends):
    """Anchor a policy to exact fields so both sets of edges share one order."""
    from lifegraph.architecture.policy import generate

    raw = json.loads(path.read_text(encoding="utf-8"), object_pairs_hook=unique)
    if not isinstance(raw, dict) or set(raw) != {"anchors", "model"}:
        raise ValueError("expected anchors and model")
    policy = generate(raw["model"])
    anchors = raw["anchors"]
    if not isinstance(anchors, dict) or not anchors:
        raise ValueError("map objects to project fields")
    members = defaultdict(list)
    for r in data["records"].values():
        for f in r["fields"]:
            members[r["name"] + "::" + f["name"]].append(f["id"])
    remap = {}
    for obj, field in anchors.items():
        name = "policy:object:" + obj
        if name not in policy["nodes"] or not isinstance(field, str) or len(members[field]) != 1:
            raise ValueError("unknown or ambiguous binding for " + obj)
        remap[name] = members[field][0]
    if len(set(remap.values())) != len(remap):
        raise ValueError("multiple objects map to the same field")

    def rewrite(edges):
        return [[ends.get(remap.get(a, a), remap.get(a, a)), remap.get(b, b)] for a, b in edges]

    problem["nodes"] = sorted(set(problem["nodes"]) | {remap.get(n, n) for n in policy["nodes"]})
    problem["before"].extend(rewrite(policy["before"]))
    for group, options in policy["groups"].items():
        if group in problem["groups"]:
            raise ValueError("conflicting group names")
        problem["groups"][group] = [dict(v, before=rewrite(v.get("before", []))) for v in options]
    return dict(
        anchors=anchors, assumptions=policy["assumptions"], baseline_cost=policy["baseline_cost"]
    )


def add_holds(problem, data, blocked):
    """Keep edits inseparable across repeated appearances of the same acquisition.

    A prefix entirely covered by candidates requires at least one survivor.
    An auxiliary group picks a witness. Independent replay checks the result.
    """
    report = data.get("ownership", {})
    groups = problem["groups"]
    sites = {
        (s["location"], s["offset"]): s for s in report.get("sites", []) if s["op"] == "acquire"
    }
    scopes = defaultdict(list)
    rows = {}
    for i, r in enumerate(report.get("results", [])):
        label = r["location"]
        if r["status"] != "PROVED":
            blocked.append(label + " · " + r.get("reason", r["status"]))
            continue
        site = sites[label, r["offset"]]
        name = "hold:" + str(i)
        rows[name] = r
        scopes[site["caller"]].append(name)
        groups[name] = [
            dict(id="keep:" + name, kind="keep", cost=1, location=label),
            dict(id="remove:" + name, kind="remove", cost=0, location=label, excludes=[]),
        ]
    # Forbid composition across non-independent proof scopes.
    from lifegraph.architecture.patch import _independent

    def conflict(a, b):
        groups[a][1]["excludes"].append(groups[b][1]["id"])
        groups[b][1]["excludes"].append(groups[a][1]["id"])

    prior = []
    constraints = set()
    for uid, names in scopes.items():
        try:
            _independent(data["functions"], {uid})
        except ValueError as exc:
            blocked.append(str(exc))
            for n in names:
                groups[n][1]["excludes"].append(groups[n][1]["id"])
        for other in prior:
            try:
                _independent(data["functions"], {other, uid})
            except ValueError:
                for a in names:
                    for b in scopes[other]:
                        conflict(a, b)
        prior.append(uid)
        first = rows[names[0]]
        lookup = {rows[n]["token"]: n for n in names}
        if len(lookup) != len(names) or any(rows[n]["paths"] != first["paths"] for n in names):
            raise ValueError("incompatible traces in function " + first["function"])
        for path in first["paths"]:
            active = set()
            for op, t in path:
                if op == "acquire":
                    active.add(t)
                elif op == "release":
                    active.remove(t)
                if active and active <= lookup.keys():
                    constraints.add(tuple(sorted(lookup[t] for t in active)))
    for i, names in enumerate(sorted(constraints)):
        groups["prefix:" + str(i)] = [
            dict(id=f"witness:{i}:{n}", kind="witness", cost=0, requires=["keep:" + n])
            for n in names
        ]
    return rows, scopes


def recheck(rows, scopes, solution, cert_dir):
    from lifegraph.formal.holds import check

    checks = []
    chosen = []
    for uid, group in scopes.items():
        selected = [rows[n] for n in group if solution["selected"][n] == "remove:" + n]
        if not selected:
            continue
        tokens = {s["token"] for s in selected}
        dest = cert_dir / f"architecture-holds-{len(checks)}.lean" if cert_dir else None
        verdict = check(selected[0]["paths"], tokens, dest)
        if verdict["status"] != "PROVED":
            raise ValueError("could not verify simultaneous removal · " + str(verdict))
        if dest:
            verdict["certificate"] = str(dest)
        checks.append(dict(caller=uid, tokens=sorted(tokens), **verdict))
        chosen.extend(selected)
    return chosen, checks


def describe(data, problem, solution):
    names = {
        f["id"]: r["name"] + "::" + f["name"] for r in data["records"].values() for f in r["fields"]
    }
    orders = defaultdict(list)
    for node in solution["order"]:
        if node in names:
            parent, field = names[node].rsplit("::", 1)
            orders[parent].append(field)
    changes = []
    for group, choice in solution["selected"].items():
        v = next(x for x in problem["groups"][group] if x["id"] == choice)
        if v["kind"] in ("witness", "schedule"):
            continue
        label = names.get(group.partition(":")[2], v.get("location", group))
        if group.startswith("promote:"):
            label = v["location"]
        changes.append(
            dict(
                group=group,
                choice=choice,
                subject=label,
                kind=v["kind"],
                cost=v["cost"],
                assumptions=v.get("assumptions", []),
                owner=v.get("owner"),
            )
        )
    return changes, dict(orders)


def alternatives(problem, solution, limit=32, budget=20000):
    """Price a rejected strategy after re-optimizing all other declarations.

    Do not delete the unchosen options: other groups can reference their IDs.
    These diagnostic searches have a separate, bounded budget.
    """
    checks = []
    for group, options in problem["groups"].items():
        selected = solution["selected"][group]
        cost = next(v["cost"] for v in options if v["id"] == selected)
        for option in options:
            if option["cost"] >= cost:
                continue
            if len(checks) >= limit or budget <= 0:
                return dict(rows=checks, truncated=True)
            force = "force:" + option["id"]
            probe = dict(
                problem,
                groups={
                    **problem["groups"],
                    force: [dict(id=force, cost=0, requires=[option["id"]])],
                },
            )
            alt = solve(probe, max_states=budget)
            budget -= alt["states"]
            row = dict(
                group=group, alternative=option["id"], kind=option["kind"], status=alt["status"]
            )
            if alt["status"] == "OPTIMAL":
                row.update(
                    cost=alt["cost"],
                    delta=alt["cost"] - solution["cost"],
                    changes={
                        g: v
                        for g, v in alt["selected"].items()
                        if g != force and v != solution["selected"][g]
                    },
                )
            checks.append(row)
    return dict(rows=checks, truncated=False)


def synthesize(data, cert_dir=None, policy=None, patch=None, budget=100000):
    from lifegraph.architecture.fields import generate
    from lifegraph.architecture.returned_buffers import review

    reviews = review(data) if not data["errors"] else []
    if data["errors"] or data["skipped"]:
        return dict(
            status="UNKNOWN",
            reason="incomplete project index",
            buffer_reviews=reviews,
            partial=True,
        )
    try:
        if cert_dir:
            cert_dir.mkdir(exist_ok=True, parents=True)
        from . import buffer_lifetimes

        lifetime_plan = buffer_lifetimes.synthesize(data, reviews, cert_dir, budget)
        generated = generate(data)
        problem = problem_from(generated)
        blocked = list(generated["blocked"])
        ends = extend_lifetimes(problem, generated["evidence"])
        # A non-owning dependency outlives all retained instances of its consumer.
        for b in data["bindings"]:
            if b["mode"] != "raw/ref":
                continue
            ids = {f["name"]: f["id"] for f in data["records"][b["root"]]["fields"]}
            src = ids[b["field"].split(".")[0]]
            if src in ends:
                problem["before"].append([ends[src], ids[b["targets"][0]]])
        report = dict(
            problem=problem,
            buffer_reviews=reviews,
            evidence=generated["evidence"],
            blocked=blocked,
            lifetime_bounds=ends,
        )
        if lifetime_plan:
            report["buffer_plan"] = lifetime_plan
        baseline = sum(max(v["cost"] for v in opts) for opts in problem["groups"].values())
        from lifegraph.architecture.inferred_owners import promote
        from lifegraph.architecture.inferred_storage import check_layout, infer

        report["inferred_storage"], storage_cost = infer(data, problem, blocked)
        report["inferred_owners"], owner_cost = promote(data, problem, blocked)
        baseline += storage_cost + owner_cost
        if policy:
            report["policy"] = add_policy(problem, data, policy, ends)
            baseline += report["policy"]["baseline_cost"]
        rows, scopes = add_holds(problem, data, blocked)
        from lifegraph.architecture.contexts import add_launches, recheck_launches

        thread_sites, launch_scopes = add_launches(problem, data, blocked)
        report["baseline_cost"] = baseline + len(rows) + len(thread_sites)
        if not problem["groups"]:
            return dict(report, status="UNKNOWN", reason="no supported ownership alternatives")
        preferred = [f["id"] for r in data["records"].values() for f in reversed(r["fields"])]
        report.update(checked_plan(problem, cert_dir, budget, preferred))
        if report["status"] != "CHECKED":
            return report
        solution = report["solution"]
        report["placement_checks"] = check_layout(
            report["inferred_storage"], problem, solution, cert_dir
        )
        chosen, checks = recheck(rows, scopes, solution, cert_dir)
        report["launch_checks"] = recheck_launches(launch_scopes, solution, cert_dir)
        decisions, orders = describe(data, problem, solution)
        current = {
            r["name"]: [f["name"] for f in reversed(r["fields"])] for r in data["records"].values()
        }
        changed = {k: v for k, v in orders.items() if current[k] != v and set(current[k]) == set(v)}
        report.update(
            decisions=decisions,
            orders=orders,
            changed_orders=changed,
            hold_checks=checks,
            alternatives=alternatives(problem, solution),
            savings=report["baseline_cost"] - solution["cost"],
        )
        if patch:
            from lifegraph.architecture.patch import generate as review_diff

            try:
                payload = review_diff(data, chosen)
                with patch.open("xb") as f:
                    f.write(payload)
                report["patch"] = dict(path=str(patch), sites=[r["location"] for r in chosen])
            except (OSError, ValueError) as exc:
                report["patch_error"] = str(exc)
        return report
    except (ValueError, OSError) as exc:
        return dict(status="UNKNOWN", reason=str(exc))


def display(result):
    for row in result.get("buffer_reviews", []):
        if row["status"] == "BLOCKED":
            print("[BLOCKED]", row["factory"], row["reason"])
            continue
        print("[REVIEW]", row["subject"], "→ unique_ptr ·", row["factory"], row["returns"][0])
        print("  ", row["name"] + "->data() →", row["borrower"], "·", " · ".join(row["changes"]))
        for c in row["clients"]:
            for u in c["uses"]:
                if u["kind"] == "move":
                    print(
                        "   std::move(" + c["name"] + "." + row["borrower"] + ") ·",
                        c["caller"],
                        u["location"],
                    )
        for ctx in row.get("contexts", []):
            for store in ctx["stores"]:
                print(
                    "   Possible retention by",
                    store["name"] + "." + store["field"],
                    "·",
                    store["function"],
                    "·",
                    " → ".join(store["path"]),
                )
        for order in row.get("orders", []):
            if order["current"] != order["proposed"]:
                print(
                    "   Declaration order for", order["scope"], "·", " → ".join(order["proposed"])
                )
        if row.get("selected") == "unique":
            print(
                "  Lean verified the order under the model assumptions. Review lifetimes and initialization."
            )
        else:
            print(
                "  The index is incomplete."
                if result.get("partial")
                else "The order remains unverified."
            )
    for reason in result.get("blocked", [])[:10]:
        print("[BLOCKED]", reason)
    for scope in result.get("inferred_storage", []):
        for name, obj in scope.get("objects", {}).items():
            if obj["delegated"]:
                print("[RELEASE]", scope["function"], name, "→", obj["freed_by"], obj["release"])
    for check in result.get("placement_checks", []):
        blocks = {r["region"]: r["capacity"] for r in check["rows"]}
        print(
            "[PLACEMENT]",
            check["function"],
            len(check["rows"]),
            "→",
            len(blocks),
            "· bytes",
            sum(blocks.values()),
        )
    if result["status"] != "CHECKED":
        print("[ARCHITECTURE]", result["status"], result["reason"])
        return
    sol = result["solution"]
    print(
        "[ARCHITECTURE] Plan verified in the model · cost",
        result["baseline_cost"],
        "→",
        sol["cost"],
        "· search states",
        sol["states"],
        "· blocked",
        len(result["blocked"]),
    )
    comparisons = defaultdict(list)
    for probe in result["alternatives"]["rows"]:
        comparisons[probe["group"]].append(probe)
    for choice in result["decisions"]:
        if choice["group"].startswith("auto:") and choice["kind"] in ("open", "closed"):
            continue
        target = " · owner " + choice["owner"] if choice.get("owner") else ""
        print(" ", choice["subject"], "→", choice["kind"] + target)
        for alt in comparisons[choice["group"]]:
            reason = {
                "OPTIMAL": "total plan cost " + str(alt.get("cost")),
                "INFEASIBLE": "violates constraints",
                "UNKNOWN": "comparison budget exhausted",
            }
            print("    Alternative", alt["kind"], "·", reason[alt["status"]])
    for owner, names in result["changed_orders"].items():
        print("  Destruction order for", owner, "·", " → ".join(names))
    if "patch" in result:
        print("[DIFF] Verified hold removals only ·", result["patch"]["path"])
    if "patch_error" in result:
        print("[UNKNOWN] Could not generate the patch ·", result["patch_error"])
    print(
        "Lean checks the order and compatibility of the selected alternatives. Review field transfers and storage changes."
    )


def main():
    from lifegraph.architecture.policy import generate

    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("model", type=Path)
    parser.add_argument("--cert-dir", type=Path)
    parser.add_argument("--json", type=Path)
    args = parser.parse_args()
    try:
        model = generate(
            json.loads(args.model.read_text(encoding="utf-8"), object_pairs_hook=unique)
        )
        if args.cert_dir:
            args.cert_dir.mkdir(parents=True)
        problem = problem_from(model)
        report = checked_plan(problem, args.cert_dir)
        report.update(
            problem=problem, assumptions=model["assumptions"], baseline_cost=model["baseline_cost"]
        )
        if args.json:
            with args.json.open("x", encoding="utf-8") as out:
                json.dump(report, out, ensure_ascii=False, indent=2)
        print(
            json.dumps(
                {k: v for k, v in report.items() if k != "problem"}, ensure_ascii=False, indent=2
            )
        )
        return 0 if report["status"] == "CHECKED" else 3
    except (OSError, ValueError) as exc:
        parser.error(str(exc))
