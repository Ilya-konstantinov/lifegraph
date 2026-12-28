"""Run four whole-project core scans or validate existing JSON reports."""

import argparse
import json
import subprocess
import tempfile
from collections import Counter
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PROJECTS = ("spdlog", "leveldb", "assimp", "abseil")
STATUSES = ("LIVE", "CONDITIONAL", "INVALID", "MAYBE", "UNKNOWN")


def require(ok, message):
    if not ok:
        raise ValueError(message)


def check_coverage(report, statuses):
    coverage = report["entry_coverage"]
    require(coverage["statuses"] == statuses, "entry status totals differ")
    stages = Counter()
    nested = 0
    for row in report["functions"]:
        stop = row.get("first_stop")
        require(bool(stop) == (row["status"] == "UNKNOWN"), f"unexpected stop for {row['id']}")
        if not stop:
            continue
        frames = stop["frames"]
        require(frames and frames[0] == row["id"], "call chain must start at the entry")
        require(stop["location"] and stop["detail"], "missing stop location or reason")
        nested += len(frames) > 1
        stages[stop["stage"]] += 1
    require(coverage["unknown_by_stage"] == stages, "first stop totals differ")
    require(coverage["unknown_in_callees"] == nested, "callee stop totals differ")


def check_examples(project, report):
    if project == "leveldb":
        field = "leveldb::TableBuilder::rep_"
        rows = [r for r in report["manual"] if r["name"] == field]
        require(len(rows) == 1 and rows[0]["status"] == "REVIEW", field)
    if project != "assimp":
        return

    for suffix, variable, suggestion in (
        ("Blender/BlenderLoader.cpp:788:39", "mat", "const auto&"),
        ("Blender/BlenderLoader.cpp:943:41", "pMat", "borrow pointee"),
        ("DXF/DXFLoader.cpp:457:55", "pl", "const auto&"),
    ):
        rows = [r for r in report["copy_audit"]["copies"] if r["location"].endswith("/" + suffix)]
        require(len(rows) == 1 and rows[0]["variable"] == variable, suffix)
        row = rows[0]
        # mat must still support the owning deque insertion.
        review = row["handle_reference"] if variable == "mat" else row
        require(review["status"] == "REVIEW" and review["suggestion"] == suggestion, suffix)
        require(row["lifetime"] == "UNPROVEN", suffix)
    field = "Assimp::Blender::CollectionChild::prev"
    rows = [r for r in report["field_audit"]["candidates"] if r["name"] == field]
    require(
        len(rows) == 1 and rows[0]["status"] == "REVIEW" and not rows[0]["edit_authorized"], field
    )


def validate(project, database, path):
    commands = json.loads((database / "compile_commands.json").read_text())
    sources = {(database / e["directory"] / e["file"]).resolve() for e in commands}
    skipped = sorted(str(p) for p in sources if p.suffix == ".c")
    cpp = {".cc", ".cpp", ".cxx", ".c++", ".cp", ".cppm", ".ixx", ".h", ".hh", ".hpp", ".hxx"}
    units = sum(p.suffix == ".C" or p.suffix.lower() in cpp for p in sources)
    require(
        units + len(skipped) == len(sources), "unexpected source suffix in compilation database"
    )
    data = json.loads(path.read_text())
    require(data["schema"] == "lifegraph.core.v1", "unexpected schema")
    require(units > 0 and data["units"] == units, f"expected {units} C++ units")
    require(sorted(data["skipped"]) == skipped, "C source inventory mismatch")

    def index(rows):
        result = {r["id"]: (r["name"], r["location"]) for r in rows}
        require(len(rows) == len(result) > 0, "missing or duplicate function IDs")
        return result

    functions = data["functions"]
    count = len(functions)
    require(index(functions) == index(data["ir"]), "findings differ from linked IR")
    scope = {"root": "", "definitions": count, "selected": count}
    require(data["entry_scope"] == scope, "expected whole-project entry scope")
    statuses = Counter(r["status"] for r in functions)
    require(set(statuses) <= set(STATUSES), "unrecognized status")
    check_coverage(data, statuses)
    conflicts = data["conflicting_functions"]
    unknown = {r["id"] for r in functions if r["status"] == "UNKNOWN"}
    require(
        len(set(conflicts)) == len(conflicts) and set(conflicts) <= unknown,
        "conflicting definitions must be unique and quarantined as UNKNOWN",
    )
    check_examples(project, data)
    return [project, units, len(skipped), len(conflicts), count, *(statuses[s] for s in STATUSES)]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--public",
        type=Path,
        default=ROOT / "build/public",
        help="parent of the four project-NAME database directories",
    )
    parser.add_argument(
        "--reports", type=Path, help="check existing NAME.json files without running"
    )
    parser.add_argument("--jobs", type=int, default=1, help="concurrent project scans")
    args = parser.parse_args()
    if args.jobs < 1:
        parser.error("--jobs must be positive")
    databases = {p: args.public.resolve() / f"project-{p}" for p in PROJECTS}
    reports = args.reports
    if reports is None:
        (ROOT / "build").mkdir(exist_ok=True)
        reports = Path(tempfile.mkdtemp(prefix="core-projects-", dir=ROOT / "build"))
        print(reports, flush=True)

        def scan(project):
            command = [
                ROOT / "lifegraph",
                "--core",
                "--project",
                databases[project],
                "--json",
                reports / f"{project}.json",
            ]
            with (reports / f"{project}.log").open("w") as log:
                subprocess.run(command, cwd=ROOT, check=True, stdout=log, stderr=subprocess.STDOUT)

        with ThreadPoolExecutor(max_workers=args.jobs) as pool:
            list(pool.map(scan, PROJECTS))

    rows = [["project", "C++ TU", "skipped", "conflicts", "entries", *STATUSES]]
    for project in PROJECTS:
        path = reports / f"{project}.json"
        try:
            rows.append(validate(project, databases[project], path))
        except (ValueError, KeyError, TypeError, OSError) as exc:
            raise SystemExit(f"{path}: {exc}") from exc
    widths = [max(len(str(v)) for v in column) for column in zip(*rows, strict=True)]
    for row in rows:
        print("  ".join(str(v).rjust(w) for v, w in zip(row, widths, strict=True)))


if __name__ == "__main__":
    main()
