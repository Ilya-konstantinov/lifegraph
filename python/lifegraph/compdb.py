"""Read the supported subset of compiler arguments for source analysis."""

import json
import re
import shlex
from pathlib import Path


def parse_flags(words, cwd, source):
    """Extract a small allowlist from the database, never execute a build command."""
    if (
        not isinstance(words, list)
        or not words
        or not all(isinstance(s, str) and s and "\0" not in s for s in words)
    ):
        raise ValueError("Expected a nonempty list of compiler arguments")
    flags = []
    tokens = iter(words[1:])  # Skip compiler name.
    prefixes = ("-I", "-D", "-U", "-isystem", "-iquote", "-idirafter")
    for arg in tokens:
        if arg in ("-c", "-MD", "-MMD", "-MP", "-w", "-pipe") or re.fullmatch(
            r"-W[\w=+.-]+|-g(?:[0123]|gdb[0123]?|dwarf-\d+)?", arg
        ):
            continue
        if arg in (*prefixes, "-include", "-imacros", "-x", "-std", "-o", "-MF", "-MT", "-MQ"):
            value = next(tokens, "")
            if not value or value.startswith(("-", "@")):
                raise ValueError(f"Invalid argument for {arg}")
            if arg in ("-o", "-MF", "-MT", "-MQ"):
                continue
            if arg == "-x" and value != "c++":
                raise ValueError("Only -x c++ is supported")
            if arg == "-std":
                flags.append("-std=" + value)
            else:
                flags.extend([arg, value])
        elif arg.startswith(prefixes) or re.fullmatch(
            r"-std=(?:gnu|c)\+\+[a-z0-9]+|-O[0123sgz]|-pthread|"
            r"-fvisibility=hidden|-fno-strict-aliasing|-maes|-msse4\.1|"
            r"-f(?:no-)?(?:exceptions|rtti|PIC|pic|PIE|pie|signed-char|unsigned-char)",
            arg,
        ):
            flags.append(arg)
        elif not arg.startswith(("-", "@")) and (cwd / arg).resolve() == source:
            continue
        else:
            raise ValueError(f"Unsupported compilation database argument: {arg}")
    return flags


def group_commands(db, *, errors=None, sources=None):
    """Group by absolute source path. Only project scans recover from bad entries."""
    entries = json.loads(db.read_text(encoding="utf-8"))
    if not isinstance(entries, list):
        raise ValueError("Expected an array of compilation commands")
    groups = {} if sources is None else {source: [] for source in sources}
    for number, entry in enumerate(entries, start=1):
        try:
            if not isinstance(entry, dict) or not all(
                isinstance(entry.get(k), str) and entry[k] for k in ("file", "directory")
            ):
                raise ValueError("file and directory are required")
            cwd = (db.parent / entry["directory"]).resolve()
            source = (cwd / entry["file"]).resolve()
            if sources is None or source in groups:
                groups.setdefault(source, []).append((cwd, entry))
        except (OSError, ValueError, RuntimeError) as exc:
            if errors is None:
                raise ValueError("Invalid compile_commands.json entry") from exc
            errors.append(f"{db}, entry {number}: {exc}")
    return groups


def load_commands(database, sources):
    path = Path(database)
    if path.is_dir():
        path /= "compile_commands.json"
    matches = group_commands(path, sources=sources)
    return {s: command(s, options) for s, options in matches.items()}


def command(source, matches):
    if len(matches) != 1:
        raise ValueError(f"Expected one command for {source}, found {len(matches)}")
    cwd, entry = matches[0]
    if "arguments" in entry:
        words = entry["arguments"]
    elif isinstance(entry.get("command"), str):
        words = shlex.split(entry["command"])
    else:
        raise ValueError("Missing arguments or command")
    return cwd, parse_flags(words, cwd, source)


def source_commands(source, additional, database):
    """Keep the primary source first, including when using selected database entries."""
    sources = [Path(s).resolve(strict=True) for s in [source, *additional]]
    if len(set(sources)) != len(sources):
        raise ValueError("Each source file may be specified only once")
    if database:
        return load_commands(database, sources)
    return {s: (Path.cwd(), []) for s in sources}
