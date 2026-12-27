"""Human-readable project diagnostics."""

import json
import sys
from pathlib import Path

from .graph import dot, graph, reachable_records


def display(data, root):
    stats = data["stats"]
    records = data["records"]

    def name(uid):
        return records[uid]["name"]

    def selected(uid):
        return not root or name(uid) == root

    print(
        f"Project · C++ files {stats['units']} · cached {stats['hits']} · parsed {stats['misses']}"
    )
    print(
        f"Types {len(records)} · functions {len(data['functions'])} · field edges {len(data['edges'])} · shared fields {stats['shared']} · nested owners {stats['nested_shared']}"
    )
    if root:
        for e in data["edges"]:
            if selected(e["from"]):
                print(" ", e["field"], "→", name(e["to"]), "·", e["mode"], "·", e["location"])
    for group in data["cycles"]:
        if any(selected(u) for u in group):
            print("[POSSIBLE CYCLE] Type group · " + ", ".join(map(name, group)))
    for r in data["bindings"]:
        if selected(r["root"]):
            print(
                "[BIND]",
                name(r["root"]) + "." + r["field"],
                "→",
                r["targets"][0],
                "·",
                r["sites"][0],
            )
            if r["destructor"]:
                print(
                    "  Access from destructor · " + " → ".join(r["destructor"]["calls"]),
                    r["destructor"]["location"],
                )
    for r in data["unknown"]:
        if selected(r["root"]):
            print(
                "[UNKNOWN]",
                name(r["root"]) + "." + r["field"],
                "· possible targets",
                ", ".join(r["targets"]),
                "· writes",
                ", ".join(r.get("writes", [])) or "no exact binding",
            )
    for r in data["reviews"]:
        if selected(r["root"]):
            print(
                "[REVIEW]",
                name(r["root"]) + "." + r["field"],
                "· review borrowing from",
                r["targets"][0],
            )
    for uid, p in data["plans"].items():
        if not selected(uid):
            continue
        if p["cycle"]:
            print(
                "[CYCLE · assuming all edges are borrows]" if "architecture" in data else "[CYCLE]",
                name(uid),
                "→",
                " → ".join(p["cycle"]),
            )
        elif root or p["order"] != [f["name"] for f in records[uid]["fields"]][::-1]:
            print("[PLAN]", name(uid), "· destruction", " → ".join(p["order"]))
            print("  Declaration", " → ".join(reversed(p["order"])))
    for r in data["proofs"]:
        if selected(r["root"]):
            print(
                "[" + r["status"] + "]",
                r["function"],
                name(r["root"]) + "." + r["field"],
                r["location"],
                r.get("witness", r.get("reason", "")),
            )
    print(
        "The type graph and field order are hypotheses. Lean checks the supplied traces within the model."
    )
    checked = sum(x["status"] != "UNKNOWN" for x in data["proofs"])
    for group in ("results", "joint", "optima"):
        checked += sum(
            r["status"] in ("PROVED", "REFUTED") for r in data.get("ownership", {}).get(group, [])
        )
    checked += sum(
        c["status"] in ("PROVED", "REFUTED")
        for launch in data.get("ownership", {}).get("launches", [])
        for c in launch.get("checks", [])
    )
    if data.get("architecture", {}).get("buffer_plan", {}).get("status") == "CHECKED":
        checked += 1
    if data.get("architecture", {}).get("status") == "CHECKED":
        checked += (
            1
            + len(data["architecture"]["hold_checks"])
            + len(data["architecture"]["launch_checks"])
            + len(data["architecture"]["placement_checks"])
        )
    print(
        "Lean checks:",
        checked,
        "· ambiguous bindings:",
        len(data["unknown"]),
        "· skipped files:",
        len(data["skipped"]),
    )
    for err in data["errors"]:
        print("[PARTIAL]", err, file=sys.stderr)


def write_outputs(args, data):
    if args.json:
        with args.json.open("x", encoding="utf-8") as stream:
            json.dump(data, stream, ensure_ascii=False, indent=2, sort_keys=True)
    if args.dot:
        with Path(args.dot).open("x", encoding="utf-8") as stream:
            visible = reachable_records(data["records"], data["edges"], args.root)
            stream.write(dot(visible, graph(visible)))
