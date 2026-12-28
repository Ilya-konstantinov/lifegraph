"""Validate command arguments and dispatch to the native scanner or Lean."""

import argparse
import os
import re
import subprocess
import sys
from pathlib import Path

from . import PROJECT_DIR
from .compdb import source_commands


def argument_parser():
    parser = argparse.ArgumentParser(
        description="Analyze C++ ownership, lifetimes and member destruction order. Pass Clang flags after --."
    )
    parser.add_argument("source", nargs="?", help="C++ source for single-file analysis")
    parser.add_argument(
        "--protocol", type=Path, metavar="FILE", help="check a JSON callback shutdown protocol"
    )
    parser.add_argument(
        "--core",
        action="store_true",
        help="run the typed CFG ownership analyzer on SOURCE or --project BUILD",
    )
    parser.add_argument(
        "--shared-type",
        action="append",
        default=[],
        metavar="NS::PTR",
        help="shared ownership template with the object type as its first argument",
    )
    parser.add_argument(
        "--shared-field",
        action="append",
        default=[],
        metavar="CLASS::FIELD",
        help="T* field with manually managed shared ownership",
    )
    parser.add_argument(
        "--trace", type=Path, help="check an explicit ownership trace with Lean without parsing C++"
    )
    parser.add_argument(
        "--regions",
        action="store_true",
        help="find reusable storage for direct new/delete pairs across the project",
    )
    parser.add_argument(
        "--synthesize", action="store_true", help="synthesize a project-wide ownership plan"
    )
    parser.add_argument(
        "--architecture-policy", type=Path, help="additional resources bound to member fields"
    )
    parser.add_argument(
        "--review-diff",
        type=Path,
        help="new diff for --synthesize or syntax-checked manual review with --core --copy-site",
    )
    parser.add_argument("--contracts", type=Path, help="JSON ownership contracts for --project")
    parser.add_argument(
        "--cert-dir",
        type=Path,
        help="new certificate directory for --contracts, --assume-stable-copies or --synthesize",
    )
    parser.add_argument(
        "--project", metavar="BUILD", help="index the full compile_commands.json database"
    )
    parser.add_argument("--json", type=Path, help="write the report to a new file")
    parser.add_argument("--jobs", type=int, help="parallel project workers (default: 2)")
    parser.add_argument("--cache-dir", type=Path, help="override the project cache directory")
    parser.add_argument("--no-cache", action="store_true", help="disable cache reads and writes")
    parser.add_argument(
        "--root", help="class name, e.g. app::Engine, or exact qualified function name with --core"
    )
    parser.add_argument(
        "--flow",
        metavar="NAME",
        help="trace pointer states in a function or method, e.g. app::Engine::run without parentheses",
    )
    parser.add_argument(
        "--prove",
        metavar="FIELD",
        help="check replacing one shared owner with a borrow in the Lean model",
    )
    parser.add_argument(
        "--certificate", type=Path, help="write a self-contained Lean certificate to a new file"
    )
    parser.add_argument(
        "--copy-site",
        action="append",
        default=[],
        metavar="FILE:LINE",
        help="select a local copy for --core --review-diff, repeatable",
    )
    parser.add_argument(
        "--assume-stable-copies",
        action="store_true",
        help="assume each --copy-site has a stable independent owner for scoped CFG checks",
    )
    parser.add_argument("--dot", help="new Graphviz output file")
    parser.add_argument(
        "--with-tu",
        action="append",
        default=[],
        metavar="PATH",
        help="include definitions from an additional translation unit (repeatable)",
    )
    parser.add_argument(
        "-p",
        "--compdb",
        help="path to compile_commands.json or its directory. "
        "Flags after -- are relative to the compilation directory when using a database.",
    )
    return parser


def configure(parser, args, has_flags):
    """Validate mutually exclusive modes and configure the native environment."""
    if args.protocol:
        if has_flags or any(
            key not in {"protocol", "json"} and value != parser.get_default(key)
            for key, value in vars(args).items()
        ):
            parser.error("--protocol FILE accepts only --json FILE")
        if args.json and os.path.lexists(args.json):
            parser.error("JSON file already exists")
        return
    for value in args.shared_type:
        if not re.fullmatch(
            r"[A-Za-z_]\w*(?:::[A-Za-z_]\w*)*", value, re.ASCII
        ) or value.startswith("std::"):
            parser.error("Invalid name for --shared-type " + value)
    if args.core:
        from .core import validate

        validate(parser, args)
        return
    if args.copy_site or args.assume_stable_copies:
        parser.error("--copy-site requires --core")
    if args.jobs is None:
        args.jobs = 2
    os.environ.pop("LIFEGRAPH_EVENTS", None)
    os.environ.pop("LIFEGRAPH_INFER", None)
    if args.synthesize:
        os.environ["LIFEGRAPH_INFER"] = "1"
    os.environ.pop("LIFEGRAPH_REGIONS", None)
    if args.regions:
        if not args.project:
            parser.error("--regions requires --project")
        os.environ["LIFEGRAPH_REGIONS"] = "1"
    if args.synthesize and not args.project:
        parser.error("--synthesize requires --project")
    if args.architecture_policy and not args.synthesize:
        parser.error("--architecture-policy requires --synthesize")
    if args.review_diff and (
        not args.synthesize or not args.contracts or os.path.lexists(args.review_diff)
    ):
        parser.error("--review-diff requires --synthesize, --contracts and a new file")
    targets = [
        Path(p).resolve() for p in (args.review_diff, args.json, args.dot, args.cert_dir) if p
    ]
    if len(set(targets)) != len(targets):
        parser.error("choose distinct output paths")
    if args.cert_dir and (
        not (args.contracts or args.synthesize) or os.path.lexists(args.cert_dir)
    ):
        parser.error("--cert-dir requires --contracts or --synthesize and a new directory")
    if args.contracts:
        if not args.project:
            parser.error("--contracts requires --project")
        from lifegraph.ownership.contracts import load_contracts

        try:
            args.contracts = load_contracts(args.contracts)
        except (ValueError, OSError) as exc:
            parser.error(str(exc))
        args.shared_field.extend(args.contracts.get("shared_fields", []))
        os.environ["LIFEGRAPH_EVENTS"] = "1"
    for value in args.shared_field:
        if not re.fullmatch(r"[A-Za-z_]\w*(?:::[A-Za-z_]\w*)+", value, re.ASCII):
            parser.error("Invalid name for --shared-field " + value)
    os.environ["LIFEGRAPH_SHARED_TYPE"] = ",".join(sorted(set(args.shared_type)))
    os.environ["LIFEGRAPH_SHARED_FIELD"] = ",".join(sorted(set(args.shared_field)))
    if args.trace:
        if (
            not args.prove
            or args.project
            or args.source
            or args.root
            or args.flow
            or args.dot
            or args.compdb
            or args.with_tu
            or args.json
            or args.shared_type
            or args.shared_field
            or args.cache_dir
            or args.no_cache
            or has_flags
        ):
            parser.error("--trace FILE requires --prove FIELD and accepts --certificate FILE")
        return
    if args.shared_type or args.shared_field:
        if args.flow:
            parser.error("Explicit contracts apply to the graph. Use --trace for proofs.")
        print(
            "[CONTRACT] Explicit shared ownership for "
            + ", ".join(args.shared_type + args.shared_field),
            file=sys.stderr,
        )
    if args.project:
        if (
            args.source
            or args.with_tu
            or args.flow
            or args.compdb
            or args.prove
            or args.certificate
        ):
            parser.error(
                "--project takes a compilation database without SOURCE, -p, --flow, --prove or --with-tu"
            )
        if args.json and os.path.lexists(args.json):
            parser.error("JSON file already exists")
        if args.dot and args.json and args.json.resolve() == Path(args.dot).resolve():
            parser.error("Use different files for JSON and DOT")
    elif not args.source or not args.root or args.json or args.no_cache or args.cache_dir:
        parser.error("Specify SOURCE --root CLASS or --project BUILD")
    os.environ.pop("LIFEGRAPH_PROVE", None)
    if args.prove is not None:
        if not args.flow or not re.fullmatch(r"[A-Za-z_][A-Za-z_0-9]*", args.prove) or args.dot:
            parser.error("--prove FIELD requires --flow NAME, a simple field name and no --dot")
        os.environ["LIFEGRAPH_PROVE"] = args.prove
    if args.certificate and not args.prove:
        parser.error("--certificate requires --prove")
    if args.flow is None:
        os.environ.pop("LIFEGRAPH_FLOW", None)
    elif not args.flow or "(" in args.flow or ")" in args.flow:
        parser.error("Pass a function or method name to --flow without parentheses or arguments")
    else:
        os.environ["LIFEGRAPH_FLOW"] = args.flow


def system_flags():
    """Probe the active compiler for system headers, including on NixOS."""
    probe = subprocess.run(
        [os.environ.get("CXX", "clang++"), "-x", "c++", "-E", "-v", "-"],
        input="",
        text=True,
        capture_output=True,
        check=True,
        env=dict(os.environ, LC_ALL="C"),
    )
    paths = probe.stderr.split("#include <...> search starts here:")[-1].split(
        "End of search list."
    )[0]
    return [
        "-isystem" + p.strip() for p in paths.splitlines() if p.strip() and Path(p.strip()).is_dir()
    ]


def run_sources(args, binary, flags, extra):
    commands = source_commands(args.source, args.with_tu, args.compdb)
    primary = next(iter(commands))
    cwd = commands[primary][0]
    if args.compdb:
        args.source = str(primary)
        if args.dot:
            args.dot = os.path.abspath(args.dot)
    argv = [str(binary), args.source, args.root, args.dot or ""]
    for index, (source, (directory, build_flags)) in enumerate(commands.items()):
        if index:
            argv.extend(["--lifegraph-tu", str(source), str(directory)])
        argv.extend(["-x", "c++", "-std=c++20", *build_flags, *extra, *flags])
    if args.prove:
        from lifegraph.formal.verify import verify

        result = subprocess.run(argv, cwd=cwd, text=True, stdout=subprocess.PIPE)
        if result.returncode:
            print("[UNKNOWN] Could not extract a complete C++ model")
            return 3 if result.returncode == 3 else 2
        return verify(result.stdout, args.prove, args.certificate)
    os.chdir(cwd)
    os.execv(binary, argv)


def main():
    parser = argument_parser()
    split = sys.argv.index("--") if "--" in sys.argv else len(sys.argv)
    args = parser.parse_args(sys.argv[1:split])
    configure(parser, args, split < len(sys.argv))
    extra = sys.argv[split + 1 :]
    try:
        if args.protocol:
            from .protocol import run

            return run(args)
        if args.trace:
            from lifegraph.formal.trace import verify_file

            return verify_file(args.trace, args.prove, args.certificate)
        if "--lifegraph-tu" in extra:
            parser.error("Use --with-tu for additional source files")
        if args.core:
            from .core import run

            return run(args, system_flags(), extra)
        binary = PROJECT_DIR / "build/lifegraph"
        if not binary.is_file():
            parser.error("Run ./build.sh first")
        if args.dot and os.path.lexists(args.dot):
            parser.error("DOT file already exists")
        flags = system_flags()
        if args.project:
            from lifegraph.project.pipeline import run

            return run(args, binary, flags, extra)
        return run_sources(args, binary, flags, extra)
    except (OSError, ValueError, subprocess.CalledProcessError) as exc:
        parser.error(str(exc))
