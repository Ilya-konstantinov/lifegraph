"""Render typed-core findings, reviews and certificates in CLI order."""

import json
from collections import Counter


def write_json(report, path):
    with path.open("x", encoding="utf-8") as stream:
        json.dump(report, stream, indent=2, ensure_ascii=False)
        stream.write("\n")


def display_summary(report):
    if report.get("skipped"):
        print(
            f"[PARTIAL] Skipped {len(report['skipped'])} C files. Only C++ definitions were analyzed."
        )
    if report["conflicting_functions"]:
        print(f"[PARTIAL] Conflicting function bodies · {len(report['conflicting_functions'])}")
    rows = report["functions"]
    counts = Counter(row["status"] for row in rows)
    summary = [f"functions {len(rows)}", *(f"{k} {v}" for k, v in sorted(counts.items()))]
    print("[CORE]", " · ".join(summary))
    scope = report["entry_scope"]
    if scope["root"]:
        print(
            f"[SCOPE] Entry {scope['root']} · {scope['selected']} of {scope['definitions']} definitions. "
            "Other callers require separate checks."
        )
    if counts["UNKNOWN"]:
        coverage = report["entry_coverage"]
        stages = " · ".join(
            f"{key} {count}" for key, count in sorted(coverage["unknown_by_stage"].items())
        )
        print(f"[UNKNOWN] First stops · {stages}")
        if coverage["unknown_in_callees"]:
            print(f"  {coverage['unknown_in_callees']} entries stopped inside a callee")
    if len(rows) > 30:
        reasons = Counter(row["first_stop"]["detail"] for row in rows if row["status"] == "UNKNOWN")
        for reason, count in reasons.most_common(5):
            print(f"[UNKNOWN] {count} entries · {reason}")


def display_findings(report):
    rows = report["functions"]
    names = {fn["id"]: fn["name"] for fn in report["ir"]} if len(rows) <= 30 else {}
    for row in rows:
        if len(rows) <= 30 or row["status"] in {"INVALID", "MAYBE"}:
            reason = row.get("reason")
            print(f"[{row['status']}] {row['name']}" + (f" · {reason}" if reason else ""))
        if len(rows) <= 30 and (stop := row.get("first_stop")) and len(stop["frames"]) > 1:
            print("  call chain", " -> ".join(names.get(frame, frame) for frame in stop["frames"]))
        if row.get("nonnull_suffices"):
            print(f"  replay passed with non-null fields · {', '.join(row['nonnull_suffices'])}")
            for required in row["nonnull_suffices"]:
                field = required.rsplit("/", 1)[-1]
                for ctor in report["constructors"].get(field, []):
                    print(f"  constructor evidence · {ctor['kind']} · {ctor['location']}")
        layout = row.get("placement")
        if layout and layout["bytes"] < layout["baseline"]:
            print(
                f"[REGION] {row['name']} · {layout['bytes']} B arena"
                f" · {layout['baseline']} B without reuse"
            )


def display_lifecycle(life):
    if life["scenarios"]:
        counts = " · ".join(f"{k} {v}" for k, v in sorted(life["counts"].items()))
        print(f"[LIFECYCLE] synthetic constructor/destructor pairs · {counts}")
        for example in life["scenarios"]:
            if example["status"] in {"INVALID", "MAYBE"}:
                print(f"  {example['name']} · {example['status']} · {example['reason']}")


def display_release_order(report):
    release = report["release_plan"]
    if release["status"] != "NONE":
        names = {k: v["name"] for k, v in report["field_audit"]["fields"].items()}
        print(
            f"[{release['status']}] release order · {release['replays']} runs · "
            f"{len(release['excluded'])} excluded"
        )
        for choice in release["orders"]:
            for key, label in (("old", "current"), ("release", "release first to last")):
                print(f"  {label}", " -> ".join(names.get(s, s) for s in choice[key]))
        print(release["reason"])


def display_field_reviews(audit):
    candidates = audit["candidates"]
    if candidates:
        print(
            f"[FIELDS] {len(candidates)} shared declarations · "
            f"{sum(c['instance_cycle'] for c in candidates)} with a modeled cycle"
        )
    for item in candidates:
        if item["review_basis"] != "peer_traversal_only":
            continue
        peers = sorted(set(item["traversed_peers"]) & set(item["same_mutable_parameter"]))
        if peers and item["type_cycle"]:
            labels = ", ".join(audit["fields"][peer]["name"] for peer in peers)
            print(f"[REVIEW] {item['name']} · check weak back link · {item['location']}")
            print(f"  same output parameter as {labels} · only the peer drives a loop")
            print("  no instance proof · check the writer and handle failed locks")


def display_manual_reviews(items):
    for item in items:
        if item["status"] == "REVIEW":
            print(f"[REVIEW] {item['name']} · {item['proposal']} · {item['location']}")
            for index in item["lifecycle_event_indices"]:
                event = item["events"][index]
                print(f"  {event['kind']} · {event['value']} · {event['location']}")


def display_copy_reviews(copies):
    if copies["copies"]:
        print(
            f"[COPIES] lexical audit · {copies['review']} observer reviews · {copies['blocked']} blocked"
        )
        linked = sum("replay_edit" in item for item in copies["copies"])
        if linked:
            print(f"  {linked} blocked copies support an additional linked replay check")
    for item in copies["copies"]:
        handle = item.get("handle_reference", {})
        if item["status"] == "REVIEW" or handle.get("status") == "REVIEW":
            suggestion = item.get("suggestion") or handle["suggestion"]
            print(
                f"[REVIEW] {item['variable']} · {suggestion} · {item['location']}"
                " · check source lifetime"
            )


def display_parameters(params):
    if params["parameters"]:
        print(f"[API] {params['review']} observer reviews · {params['blocked']} blocked")
    for item in params["parameters"]:
        if item["status"] == "REVIEW":
            print(
                f"[REVIEW] {item['name']} · {item['parameter']} as {item['suggestion']}"
                f" · caller lifetime unproven · {item['location']}"
            )


def display_copy_patch(patch):
    print(
        f"[REVIEW] {patch['path']} · declarations {len(patch['edits'])} "
        f"· arguments {len(patch['argument_edits'])} · base {patch['base']}"
    )
    print(f"  parsed together · lifetime {patch['lifetime']} · source files unchanged")
    replay = patch["replay"]
    print(" ", replay["reason"])
    if replay["status"] == "CHECKED":
        print(
            f"  affected entries {len(replay['entries'])} · conditional {len(replay['conditional'])} "
            f"· outside scope {len(replay['outside_scope'])}"
        )
    if "stable_copies" in patch:
        print(
            "  assumption · independent live owner, stable source slot and count-independent effects"
        )
        for model in patch["stable_copies"]:
            proof = model.get("proof", {})
            status = proof.get("status", model["status"])
            print(
                f"  [{status}] conditional copy scope · {model['resource']} · {model['location']}"
            )
            if reason := proof.get("reason", model["reason"]):
                print("   ", reason)


def display_counts(counts):
    print(
        f"[COUNTS] {len(counts['sites'])} operations · {len(counts['models'])} scopes"
        f" · {len(counts['excluded'])} outside contracts"
    )
    for model in counts["models"]:
        proof = model.get("proof", {})
        status = proof.get("status", model["status"])
        print(f"[{status}] {model['name']} · {model['mode']} · holds {model['holds']}")
        if model["reason"]:
            print(" ", model["reason"])
        if proof.get("reason"):
            print(" ", proof["reason"])
        if status in {"CHECKED", "PROVED"}:
            for site in model["remove"]:
                print("  remove together under contract", site)


def display_graph(graph):
    print(
        f"[GRAPH] types {len(graph['types'])} · pointer SCCs {len(graph['pointer_cycles'])}"
        f" · ownership SCCs {len(graph['ownership_cycles'])} · snapshots {len(graph['snapshots'])}"
    )
    if graph["excluded_types"] or graph["excluded_snapshots"]:
        print(
            f"[PARTIAL] Conflicting definitions · types {len(graph['excluded_types'])}"
            f" · snapshots {len(graph['excluded_snapshots'])}"
        )
    for item in graph["repeated_shared_links"]:
        record = graph["types"][item["type"]]
        fields = ", ".join(field["label"] for field in item["fields"])
        print(
            f"[REVIEW] {record['name']} · recursive shared fields {fields} · {record['location']}"
        )


def display_snapshots(snapshots, names):
    for state in snapshots:
        name = names.get(state["function"], state["function"])
        for key, label in (
            ("retained", "alive outside roots"),
            ("survivors", "survive local release"),
            ("possible_storage_retention", "possible coallocated storage retention"),
        ):
            if state[key]:
                print(f"[REVIEW] {name} · {label} · {', '.join(state[key])}")
        cleanup = state["reclamation"]
        if cleanup["verified"] and cleanup["strategy"] == "deferred_group":
            print(f"[REVIEW] {name} · deferred release · {', '.join(cleanup['deferred'])}")
        elif cleanup["depth"] >= 2:
            print(f"[CASCADE] {name} · {cleanup['depth']} rounds · width {cleanup['peak_width']}")
        proposal = state["proposal"]
        if proposal and proposal["status"] == "REVIEW":
            print(
                f"[REVIEW] {name} · {proposal['action']} · {', '.join(proposal['weaken_fields'])}"
            )


def display_shutdown(checks):
    for check in checks:
        print(
            f"[{check['status'].upper()}] shutdown · {check['name']}"
            + (f" · {check['reason']}" if check["reason"] else "")
        )
        if check.get("trace"):
            print("  trace", " -> ".join(check["trace"]))
        for first, second in check.get("repair", []):
            print(f"  require {first} before {second}")


def display_retention(choice, names):
    for check in choice["external_owners"]:
        witness = check["witness"]
        if not witness:
            continue
        held = ", ".join(witness["held"]) or "no extra owner"
        entry = names[check["function"]]
        print(
            f"[CONDITION] {entry} · {check['field']} · holding {held} leaves "
            f"{witness['source']} alive after {witness['target']} expires"
        )
        print(
            "  check lock failure"
            if witness["outcome"] == "lock_expires"
            else "  restrict external ownership before using a raw field"
        )


def display_field_plans(report, names):
    raw = report["borrow_plan"]
    if raw["borrow"] or raw["unresolved"]:
        print(
            f"[{raw['status']}] field borrow · {len(raw['entries'])} entries · "
            f"{len(raw['excluded'])} excluded · {raw['replays']} runs"
        )
        for field in raw["borrow"]:
            print("  borrow", field)
        print(raw["reason"])
        display_retention(raw, names)
    fields = report["field_plan"]
    for label, choice in (("borrow", raw), ("weaken", fields)):
        if choice["unresolved"]:
            for reason, count in Counter(choice["blocked"].values()).items():
                print(f"[UNKNOWN] {label} · {count} unresolved fields · {reason}")
    if fields["replays"] or fields["unresolved"]:
        print(
            f"[{fields['status']}] field replay · {fields['replays']} runs"
            f" · {len(fields['entries'])} entries · {len(fields['excluded'])} excluded"
        )
        for field in fields["weaken"]:
            print("  weaken and lock on read", field)
        print(fields["reason"])
        display_retention(fields, names)


def display_joint_plan(joint, labels):
    if joint["components"] or joint["rejected"]:
        print(
            f"[{joint['status']}] joint replay · {len(joint['entries'])} entries · "
            f"{len(joint['excluded'])} excluded · {joint['replays']} runs"
        )
        print(joint["reason"])
        for site in joint["local_borrow"]:
            print("  borrow local", labels[site])
        for site in joint["field_borrow"]:
            print("  borrow field", site)
        for site in joint["weaken"]:
            print("  weaken field", site)
        if joint["rejected"]:
            print("  rejected combinations", len(joint["rejected"]))


def display_plan(plan):
    borrowed = plan.get("borrowed", [])
    print(f"[PLAN] {plan['status']} · proposed borrows {len(borrowed)}")
    if plan.get("reason"):
        print(plan["reason"])
    for site in borrowed:
        print("  borrow", plan.get("labels", {}).get(site, site))


def display_coverage(proof):
    if proof["status"] != "PROVED":
        print("[UNKNOWN] Lean ownership coverage ·", proof["reason"])
        return
    print(
        f"[PROVED] Lean ownership coverage · sites {proof['sites']}"
        f" · requirements {proof['requirements']}"
    )


def display(report, *, count_failure=False, coverage_requested=False):
    display_summary(report)
    display_findings(report)
    display_lifecycle(report["lifecycle"])
    display_release_order(report)

    # Keep syntax evidence separate from dynamic ownership replay.
    display_field_reviews(report["field_audit"])
    display_manual_reviews(report["manual"])
    display_copy_reviews(report["copy_audit"])
    display_parameters(report["parameters"])
    if "copy_review" in report:
        display_copy_patch(report["copy_review"])
    if "counts" in report:
        display_counts(report["counts"])

    names = {row["id"]: row["name"] for row in report["functions"]}
    display_graph(report["graph"])
    display_snapshots(report["graph"]["snapshots"], names)
    display_shutdown(report["shutdown"])
    display_field_plans(report, names)
    display_joint_plan(report["joint_plan"], report["plan"].get("labels", {}))
    display_plan(report["plan"])

    if count_failure:
        print("[UNKNOWN] Missing requested count or copy certificates")
    elif coverage_requested:
        display_coverage(report["coverage"])
