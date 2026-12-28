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
        "units": units,
        "root": args.root or "",
        "shared_types": sorted(set(args.shared_type)),
    }


def display(report):
    if report.get("skipped"):
        print(
            f"[PARTIAL] Skipped {len(report['skipped'])} C files. Only C++ definitions were analyzed."
        )
    rows = report["functions"]
    counts = Counter(row["status"] for row in rows)
    summary = [f"functions {len(rows)}", *(f"{k} {v}" for k, v in sorted(counts.items()))]
    print("[CORE]", " · ".join(summary))
    if len(rows) > 30:
        reasons = Counter(
            row["reason"].split(": ", 1)[-1].split(". Input fields", 1)[0]
            for row in rows if row["status"] == "UNKNOWN"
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
        print(f"[REVIEW] {record['name']} · recursive shared fields {fields} · {record['location']}")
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
            print(f"[REVIEW] {name} · {proposal['action']} · {', '.join(proposal['weaken_fields'])}")
    for check in report["shutdown"]:
        print(f"[{check['status'].upper()}] shutdown · {check['name']}" + (f" · {check['reason']}" if check["reason"] else ""))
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
    plan = report["plan"]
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
    if args.json:
        with args.json.open("x", encoding="utf-8") as stream:
            json.dump(report, stream, indent=2, ensure_ascii=False)
            stream.write("\n")
    display(report)
    if args.certificate:
        proof = report["coverage"]
        if proof["status"] != "PROVED":
            print("[UNKNOWN] Lean ownership coverage ·", proof["reason"])
            return 3
        print(
            f"[PROVED] Lean ownership coverage · sites {proof['sites']} · requirements {proof['requirements']}"
        )
    return 0
