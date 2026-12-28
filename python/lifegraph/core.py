"""Translate source and compilation database options into a single typed-core request."""

import json
import os
import subprocess
from collections import Counter
from pathlib import Path

from . import PROJECT_DIR
from .compdb import command, group_commands, source_commands


def validate(parser, args):
    accepted = {
        "core",
        "source",
        "with_tu",
        "compdb",
        "project",
        "json",
        "root",
        "shared_type",
        "certificate",
        "contracts",
        "cert_dir",
        "copy_site",
        "assume_stable_copies",
        "review_diff",
    }
    for key, value in vars(args).items():
        if key not in accepted and value != parser.get_default(key):
            parser.error("--core does not accept --" + key.replace("_", "-"))
    if args.project and (args.source or args.with_tu or args.compdb):
        parser.error("--core --project takes a database without SOURCE, -p or --with-tu")
    if not args.project and not args.source:
        parser.error("--core requires SOURCE or --project BUILD")
    if args.root is not None and not args.root.strip():
        parser.error("--core --root requires a qualified function name")
    if args.json and os.path.lexists(args.json):
        parser.error("JSON file already exists")
    if args.assume_stable_copies and not args.copy_site:
        parser.error("--assume-stable-copies requires --copy-site")
    if args.copy_site or args.review_diff:
        from .copy_diff import sites

        if not args.copy_site or not args.review_diff or os.path.lexists(args.review_diff):
            parser.error("--core needs --copy-site FILE:LINE and a new --review-diff together")
        for dest in (args.json, args.certificate, args.cert_dir):
            if dest and args.review_diff.resolve() == dest.resolve():
                parser.error("Choose distinct output paths")
        try:
            args.copy_site = sites(args.copy_site)
        except (ValueError, OSError) as exc:
            parser.error(str(exc))
    if args.contracts:
        from .ownership.contracts import load_contracts

        try:
            args.contracts = load_contracts(args.contracts)
        except (OSError, ValueError) as error:
            parser.error(str(error))
        if "concurrency" in args.contracts:
            parser.error("Use --project --contracts without --core for concurrent contracts")
    if args.cert_dir:
        if not (args.contracts or args.assume_stable_copies) or os.path.lexists(args.cert_dir):
            parser.error(
                "--core --cert-dir needs --contracts or --assume-stable-copies and a new directory"
            )
        if any(f and f.resolve() == args.cert_dir.resolve() for f in (args.json, args.certificate)):
            parser.error("Choose distinct output paths")
    if args.certificate:
        if os.path.lexists(args.certificate):
            parser.error("Certificate file already exists")
        if args.json and args.json.resolve() == args.certificate.resolve():
            parser.error("Choose different paths for --json and --certificate")


def project_commands(database, skipped):
    """Require one unambiguous configuration for every file, with no silent omissions."""
    db = Path(database)
    if db.is_dir():
        db /= "compile_commands.json"
    commands = {}
    for source, entries in sorted(group_commands(db).items()):
        if source.suffix == ".c":
            skipped.append(str(source))
            continue
        if source.suffix != ".C" and source.suffix.lower() not in {
            ".cc",
            ".cpp",
            ".cxx",
            ".c++",
            ".cp",
            ".cppm",
            ".ixx",
            ".h",
            ".hh",
            ".hpp",
            ".hxx",
        }:
            raise ValueError(f"--core requires C++ translation units, found {source}")
        for item in entries:
            config = command(source, [item])
            if commands.setdefault(source, config) != config:
                raise ValueError(f"Conflicting compilation commands for {source}")
    if not commands:
        raise ValueError("Empty compilation database")
    return commands


def request(args, system_flags, extra):
    skipped = []
    commands = (
        project_commands(args.project, skipped)
        if args.project
        else source_commands(args.source, args.with_tu, args.compdb)
    )
    units = []
    for source, (directory, flags) in commands.items():
        if not source.is_file() or not directory.is_dir():
            raise ValueError(f"Missing source or compilation directory for {source} in {directory}")
        units.append(
            {
                "source": str(source),
                "directory": str(directory),
                "flags": ["-x", "c++", "-std=c++20", *flags, *extra, *system_flags],
            }
        )
    return {
        "skipped": skipped,
        "contracts": args.contracts,
        "copy_sites": args.copy_site,
        "assume_stable_copies": args.assume_stable_copies,
        "units": units,
        "root": args.root or "",
        "shared_types": sorted(set(args.shared_type)),
    }


def display_reviews(report):
    """Report syntax evidence separately from dynamic ownership replay."""
    audit = report["field_audit"]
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
    for item in report["manual"]:
        if item["status"] == "REVIEW":
            print(f"[REVIEW] {item['name']} · {item['proposal']} · {item['location']}")
            for index in item["lifecycle_event_indices"]:
                event = item["events"][index]
                print(f"  {event['kind']} · {event['value']} · {event['location']}")
    copies = report["copy_audit"]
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
    params = report["parameters"]
    if params["parameters"]:
        print(f"[API] {params['review']} observer reviews · {params['blocked']} blocked")
    for item in params["parameters"]:
        if item["status"] == "REVIEW":
            print(
                f"[REVIEW] {item['name']} · {item['parameter']} as {item['suggestion']}"
                f" · caller lifetime unproven · {item['location']}"
            )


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


def display(report):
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
    if len(rows) > 30:
        reasons = Counter(
            row["reason"].split(": ", 1)[-1].split(". Input fields", 1)[0]
            for row in rows
            if row["status"] == "UNKNOWN"
        )
        for reason, count in reasons.most_common(5):
            print(f"[UNKNOWN] {count} entries · {reason}")
    for row in rows:
        if len(rows) <= 30 or row["status"] in {"INVALID", "MAYBE"}:
            reason = row.get("reason")
            print(f"[{row['status']}] {row['name']}" + (f" · {reason}" if reason else ""))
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
    life = report["lifecycle"]
    if life["scenarios"]:
        counts = " · ".join(f"{k} {v}" for k, v in sorted(life["counts"].items()))
        print(f"[LIFECYCLE] synthetic constructor/destructor pairs · {counts}")
        for example in life["scenarios"]:
            if example["status"] in {"INVALID", "MAYBE"}:
                print(f"  {example['name']} · {example['status']} · {example['reason']}")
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
    display_reviews(report)
    if "copy_review" in report:
        patch = report["copy_review"]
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
    if "counts" in report:
        counts = report["counts"]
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

    graph = report["graph"]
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
    names = {row["id"]: row["name"] for row in rows}
    for state in graph["snapshots"]:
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
    for check in report["shutdown"]:
        print(
            f"[{check['status'].upper()}] shutdown · {check['name']}"
            + (f" · {check['reason']}" if check["reason"] else "")
        )
        if check.get("trace"):
            print("  trace", " -> ".join(check["trace"]))
        for first, second in check.get("repair", []):
            print(f"  require {first} before {second}")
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
    plan = report["plan"]
    joint = report["joint_plan"]
    if joint["components"] or joint["rejected"]:
        print(
            f"[{joint['status']}] joint replay · {len(joint['entries'])} entries · "
            f"{len(joint['excluded'])} excluded · {joint['replays']} runs"
        )
        print(joint["reason"])
        for site in joint["local_borrow"]:
            print("  borrow local", plan["labels"][site])
        for site in joint["field_borrow"]:
            print("  borrow field", site)
        for site in joint["weaken"]:
            print("  weaken field", site)
        if joint["rejected"]:
            print("  rejected combinations", len(joint["rejected"]))
    borrowed = plan.get("borrowed", [])
    print(f"[PLAN] {plan['status']} · proposed borrows {len(borrowed)}")
    if plan.get("reason"):
        print(plan["reason"])
    for site in borrowed:
        print("  borrow", plan.get("labels", {}).get(site, site))


def run(args, system_flags, extra):
    binary = PROJECT_DIR / "build/lifegraph-core"
    marker = binary.parent / "cmake/core-enabled"
    if not binary.is_file() or (marker.exists() and marker.read_text().strip() != "1"):
        raise ValueError("Rebuild Lifegraph with Clang LibTooling support to use --core")
    proc = subprocess.run(
        [binary],
        input=json.dumps(request(args, system_flags, extra)),
        text=True,
        stdout=subprocess.PIPE,
        check=False,
    )
    if proc.returncode:
        if proc.returncode < 0:
            raise ValueError(f"Native core terminated by signal {-proc.returncode}")
        return proc.returncode
    report = json.loads(proc.stdout)
    if args.root and not any(row["name"] == args.root for row in report["functions"]):
        raise ValueError(f"No definition of {args.root}")
    if args.certificate:
        from .formal.owners import verify

        report["coverage"] = verify(report["plan"], args.certificate)
    if args.review_diff:
        from .copy_diff import write_review

        write_review(report["copy_review"], args.review_diff, args.copy_site)
    count_failure = False
    if args.cert_dir:
        from .formal.count import verify as verify_count

        args.cert_dir.mkdir(parents=True, exist_ok=False)
        groups = []
        if args.contracts:
            groups.append(("Count", report["counts"]["models"]))
        if args.assume_stable_copies:
            groups.append(("Copy", report["copy_review"]["stable_copies"]))
        for prefix, models in groups:
            checked = [m for m in models if m["status"] == "CHECKED"]
            count_failure |= not checked or (
                prefix == "Copy" and len(checked) != len(args.copy_site)
            )
            for i, model in enumerate(checked):
                model["proof"] = verify_count(model, args.cert_dir / f"{prefix}{i}.lean")
                count_failure |= model["proof"]["status"] != "PROVED"
    if args.json:
        with args.json.open("x", encoding="utf-8") as stream:
            json.dump(report, stream, indent=2, ensure_ascii=False)
            stream.write("\n")
    display(report)
    if count_failure:
        print("[UNKNOWN] Missing requested count or copy certificates")
        return 3
    if args.certificate:
        proof = report["coverage"]
        if proof["status"] != "PROVED":
            print("[UNKNOWN] Lean ownership coverage ·", proof["reason"])
            return 3
        print(
            f"[PROVED] Lean ownership coverage · sites {proof['sites']} · requirements {proof['requirements']}"
        )
    return 0
