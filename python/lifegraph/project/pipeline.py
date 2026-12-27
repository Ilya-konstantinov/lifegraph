"""Coordinate indexing, synthesis and output for a compilation database."""

import hashlib
import time
from pathlib import Path

from lifegraph.compdb import command

from .graph import SHARED_MODES, graph
from .index import merge, resolve
from .memory import analyze_memory
from .proofs import proofs
from .report import display, write_outputs
from .scan import scan


def source_hashes(results, started):
    """Bind proved results only to sources unchanged since scanning began."""
    hashes = {}
    for row in results:
        if row["status"] == "PROVED":
            source = Path(row["location"].rsplit(":", 1)[0])
            before = source.stat()
            digest = hashlib.sha256(source.read_bytes()).hexdigest()
            after = source.stat()
            if before.st_ctime_ns == after.st_ctime_ns and after.st_ctime_ns < started:
                hashes[str(source)] = digest
    return hashes


def analyze_regions(functions):
    from lifegraph.ownership.regions import analyze as layout

    regions = []
    for uid, fn in functions.items():
        facts = fn.get("region_facts")
        if not facts:
            continue
        result = layout({"events": facts["events"]})
        regions.append(dict(function=fn["name"], id=uid, **result))
        if result["status"] == "CHECKED":
            a = result["arena"]
            print(
                "[REGION]",
                fn["name"],
                "· peak",
                result["peak_live_bytes"],
                "B · arena",
                a["bytes"],
                "B · without reuse",
                a["no_reuse_bytes"],
                "B",
            )
        else:
            print("[UNKNOWN]", fn["name"], result["reason"])
    print(
        "Supported straight-line traces",
        len(regions),
        "· Only placement within a function is checked.",
    )
    return regions


def run(args, binary, flags, extra):
    started = time.time_ns()
    data = scan(
        args.project, binary, flags, extra, command, args.cache_dir, args.jobs, args.no_cache
    )
    if args.shared_type or args.shared_field:
        data["contracts"] = dict(shared_types=args.shared_type, shared_fields=args.shared_field)
    units = data.pop("units")
    errors = data["errors"]
    if not units:
        errors.append("No C++ files were successfully parsed")
    records = merge(units, "records", errors)
    functions = merge(units, "functions", errors)
    if args.root and not any(r["name"] == args.root for r in records.values()):
        errors.append("Missing definition of " + args.root)
    if args.contracts:
        from lifegraph.ownership.analysis import analyze, display_ownership

        data["ownership"] = analyze(functions, records, args.contracts, errors, args.cert_dir)
        data["ownership"]["source_sha256"] = source_hashes(data["ownership"]["results"], started)
    plans, bindings, reviews, unknown = resolve(units, records, functions, errors)
    stats = dict(
        units=len(units),
        hits=data.pop("hits"),
        misses=data.pop("misses"),
        nested_shared=sum(
            e["mode"] in SHARED_MODES
            for r in records.values()
            for f in r["fields"]
            for e in f["elements"]
        ),
        shared=sum(f["mode"] in SHARED_MODES for r in records.values() for f in r["fields"]),
    )
    data.update(graph(records))
    data.update(
        stats=stats,
        records=records,
        functions=functions,
        plans=plans,
        bindings=bindings,
        reviews=reviews,
        unknown=unknown,
        proofs=proofs(functions, records) if not errors else [],
        sources=[u["source"] for u in units],
    )
    synthesis_failed = False
    if args.synthesize:
        from lifegraph.architecture import synthesis

        result = synthesis.synthesize(
            data, args.cert_dir, args.architecture_policy, args.review_diff
        )
        if not errors and not data["skipped"]:
            result["memory_analysis"] = analyze_memory(binary, functions)
        data["architecture"] = result
        synthesis.display(result)
        synthesis_failed = result["status"] != "CHECKED" or "patch_error" in result
    if args.regions:
        data["regions"] = analyze_regions(functions)
    if args.contracts:
        display_ownership(data["ownership"])
    display(data, args.root)
    write_outputs(args, data)
    return 3 if errors or synthesis_failed else 0
