"""Translate source and compilation database options into a single typed-core request."""

import json
import os
import subprocess
from pathlib import Path

from . import PROJECT_DIR
from .compdb import command, group_commands, source_commands
from .core_report import display, write_json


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
        write_json(report, args.json)
    display(report, count_failure=count_failure, coverage_requested=bool(args.certificate))
    if count_failure or (args.certificate and report["coverage"]["status"] != "PROVED"):
        return 3
    return 0
