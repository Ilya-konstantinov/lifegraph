"""One review diff for simultaneous, independently scoped hold removals.

The project index and its effect contracts are inputs to the proof. Only
indexed calls and recorded callback/worker targets are visible. All files
being edited must live under the current directory and match their hashes.
"""

from collections import defaultdict
from pathlib import Path

from lifegraph.formal import holds
from lifegraph.ownership.patch import (
    check_source,
    edit_lines,
    reconstruct,
    require,
    select,
    unified,
)


def _independent(functions, contexts):
    """Reject any nonempty indexed path from a selected entry to a selected entry."""
    names = defaultdict(set)
    for uid, fn in functions.items():
        names[fn["name"]].add(uid)
    pending = list(contexts)
    seen = set(pending)
    while pending:
        uid = pending.pop()
        fn = functions[uid]
        edges = {callee for callee, _ in fn["calls"]}
        for event in fn["events"]:
            edges.add(event["usr"])
            edges.update(event["callbacks"])
        for path in fn.get("hold_paths") or ():
            edges.update(e["usr"] for e in path if e.get("helper"))
        for effect in (fn.get("guarded") or {}).get("effects", ()):
            edges.update(names[effect])
        edges.update((fn.get("spawn") or {}).get("workers", ()))
        for callee in edges:
            if callee in contexts:
                raise ValueError(
                    "dependency between selected contexts via "
                    + fn["name"]
                    + " → "
                    + functions[callee]["name"]
                )
            if callee in functions and callee not in seen:
                pending.append(callee)
                seen.add(callee)


def generate(index, rows):
    """Return all edits as a single bytes object or raise before exposing any diff."""
    require(isinstance(rows, list) and rows, "expected a nonempty list of edits")
    require(index["errors"] == [] and index.get("skipped", []) == [], "incomplete index")
    root = Path.cwd()
    report = index["ownership"]
    contexts = defaultdict(list)
    files = {}
    cuts = defaultdict(set)
    identities = set()
    for selected in rows:
        location = selected["location"]
        row = select(report["results"], location)
        require(
            row == selected and row["status"] == "PROVED", "expected the original PROVED result"
        )
        site = select(report["sites"], location)
        source = Path(location.rsplit(":", 1)[0]).resolve(strict=True)
        require(
            source.is_file() and source.is_relative_to(root),
            "path is outside the working directory or does not refer to a regular file",
        )
        if source not in files:
            stat = source.stat()
            identity = (stat.st_dev, stat.st_ino)
            require(identity not in identities, "different edit paths refer to the same file")
            identities.add(identity)
            files[source] = check_source(source, report)
        fn, resource = reconstruct(index, report, row, site)
        _, lines = edit_lines(source, files[source], report, row, site, fn, resource)
        require(cuts[source].isdisjoint(lines), "overlapping edits in " + str(source))
        cuts[source].update(lines)
        contexts[site["caller"]].append(row)

    _independent(index["functions"], contexts)
    for group in contexts.values():
        first = group[0]
        require(
            all(r[k] == first[k] for r in group for k in ("rule", "resource", "paths", "origins")),
            "inconsistent models within one function",
        )
        tokens = {r["token"] for r in group}
        require(len(tokens) == len(group), "duplicate removal of the same hold")
        verdict = holds.check(first["paths"], tokens)
        require(
            verdict["status"] == "PROVED",
            "Lean could not verify simultaneous removal in "
            + first["function"]
            + " · "
            + str(verdict),
        )

    parts = []
    for source in sorted(files):
        # Split on LF only, as in edit_lines. Keep CRLF and non-ASCII bytes intact.
        lines = [s + b"\n" for s in files[source].split(b"\n")[:-1]]
        parts.append(unified(lines, sorted(cuts[source]), source.relative_to(root).as_posix()))
    for source in files:
        require(source.resolve(strict=True) == source, "path changed for " + str(source))
        check_source(source, report)
    return b"".join(parts)
