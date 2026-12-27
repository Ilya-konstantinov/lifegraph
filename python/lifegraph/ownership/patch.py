"""Generate one review-only patch for an indexed, conditional hold proof."""

import argparse
import hashlib
import json
import re
import tempfile
from pathlib import Path

from lifegraph.formal import holds

from . import analysis, contracts

CALL = re.compile(rb"[ \t]*([A-Za-z_]\w*)->([A-Za-z_]\w*)\(\);[ \t]*\r?\n")


def require(condition, message):
    if not condition:
        raise ValueError(message)


def select(rows, location):
    found = [r for r in rows if r["location"] == location]
    require(len(found) == 1, "expected exactly one operation at " + location)
    return found[0]


def reconstruct(index, report, row, site):
    """Bind the proof to the indexed function, including all release sites."""
    with tempfile.TemporaryDirectory() as work:
        path = Path(work) / "contracts.json"
        path.write_text(json.dumps(report["model"]), encoding="utf-8")
        model = contracts.load_contracts(path)
    ops = contracts.operations(model)
    uid = site["caller"]
    fn = index["functions"][uid]
    require(
        fn["name"] == row["function"] and site["receiver"] == row["receiver"],
        "function or receiver mismatch",
    )
    entry = model.get("entries", {}).get(fn["name"])
    if row["rule"] == "isolated" and entry:
        expected = analysis.lower(
            analysis.expand(index["functions"], uid), entry, ops, analysis.key(site)
        )
    elif row["rule"] == "protected" and not entry and fn["guarded"] == row["guard"]:
        expected = analysis.protected_trace(fn, site, model["protected"], ops)
    else:
        raise ValueError("no matching isolated or protected contract")
    # The adapter returns tuples. Normalize exactly as the JSON writer does.
    actual = [row[k] for k in ("paths", "origins", "token", "release_sites")]
    require(
        json.loads(json.dumps(expected)) == json.loads(json.dumps(actual)) and row["release_sites"],
        "trace or release list differs from the index",
    )
    return fn, model["resources"][row["resource"]]


def check_source(path, report):
    content = path.read_bytes()
    require(
        hashlib.sha256(content).hexdigest() == report["source_sha256"].get(str(path)),
        "missing or stale SHA-256 digest for " + str(path),
    )
    return content


def edit_lines(source, content, report, row, site, fn, resource):
    require(
        content.endswith(b"\n")
        and b"\x00" not in content
        and b"\r" not in content.replace(b"\r\n", b""),
        "expected LF or CRLF line endings",
    )
    lines = [line + b"\n" for line in content.split(b"\n")[:-1]]
    cuts = set()
    for edit, op in [(row, "acquire")] + [(s, "release") for s in row["release_sites"]]:
        location = edit["location"]
        name, number = location.rsplit(":", 1)
        n = int(number) - 1
        require(
            name == str(source) and 0 < n < len(lines) and n not in cuts,
            "all edits must be on distinct lines of the same file",
        )
        event = select(report["sites"], location)
        indexed = select(fn["events"], location)
        require(
            all(event[k] == v for k, v in indexed.items())
            and event["caller"] == site["caller"]
            and event["function"] == row["function"]
            and event["op"] == op
            and event["resource"] == row["resource"]
            and event["callee"] == row["resource"] + "::" + resource[op]
            and event["arity"] == 0
            and event["usr"]
            and event["receiver_id"],
            "operation does not match the contract or function",
        )
        match = CALL.fullmatch(lines[n])
        require(
            match and match[1].decode() == event["receiver"] and match[2].decode() == resource[op],
            "expected p->method(); on its own line at " + location,
        )
        offset = sum(map(len, lines[:n])) + match.start(2)
        require(
            type(edit["offset"]) is int and edit["offset"] == event["offset"] == offset,
            "method offset mismatch at " + location,
        )
        # Reject unbraced if/else, labels, continuations and ambiguous preceding text.
        prev = next((s.strip() for s in reversed(lines[:n]) if s.strip()), b"")
        require(
            prev.endswith((b";", b"{", b"}"))
            and not any(t in prev for t in (b"//", b"/*", b"*/", b"#", b"\\")),
            "could not verify the statement boundary before " + location,
        )
        cuts.add(n)
    return lines, sorted(cuts)


def unified(lines, cuts, name):
    """Deletion-only diff pinned to exact lines, even for identical repeated calls."""
    require(not any(ord(c) < 32 or c in '\\"' for c in name), "unsupported file name")
    groups = []
    for n in cuts:
        start, end = max(0, n - 3), min(len(lines), n + 4)
        if groups and start <= groups[-1][1]:
            groups[-1][1] = end
        else:
            groups.append([start, end])
    out = [f"--- a/{name}\n+++ b/{name}\n".encode()]
    removed = 0
    selected = set(cuts)
    for start, end in groups:
        size = end - start
        count = sum(start <= n < end for n in cuts)
        out.append(f"@@ -{start + 1},{size} +{start + 1 - removed},{size - count} @@\n".encode())
        out.extend((b"-" if i in selected else b" ") + lines[i] for i in range(start, end))
        removed += count
    return b"".join(out)


def generate(index, location):
    require(index["errors"] == [] and index.get("skipped", []) == [], "incomplete index")
    name, number = location.rsplit(":", 1)
    source = Path(name).resolve(strict=True)
    require(source.is_file() and re.fullmatch("[1-9][0-9]*", number), "expected FILE:LINE")
    location = f"{source}:{number}"
    report = index["ownership"]
    row = select(report["results"], location)
    require(row["status"] == "PROVED", "PROVED status required")
    site = select(report["sites"], location)
    content = check_source(source, report)
    fn, resource = reconstruct(index, report, row, site)
    lines, cuts = edit_lines(source, content, report, row, site, fn, resource)
    # Never execute a certificate supplied by an index. Regenerate and replay it.
    verdict = holds.check(row["paths"], {row["token"]})
    require(verdict["status"] == "PROVED", "Lean could not verify the removal · " + str(verdict))
    check_source(source, report)
    root = Path.cwd() if source.is_relative_to(Path.cwd()) else source.parent
    return root, unified(lines, cuts, source.relative_to(root).as_posix())


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("index", type=Path)
    parser.add_argument("--site", required=True, metavar="FILE:LINE")
    parser.add_argument("--out", required=True, type=Path, metavar="NEW.diff")
    args = parser.parse_args()
    try:
        index = json.loads(
            args.index.read_text(encoding="utf-8"), object_pairs_hook=contracts.unique
        )
        root, diff = generate(index, args.site)
        with args.out.open("xb") as stream:
            stream.write(diff)
    except (
        OSError,
        ValueError,
        KeyError,
        TypeError,
        IndexError,
        AttributeError,
        RecursionError,
    ) as exc:
        parser.error(str(exc))
    print(f"Conditional patch for review · {args.out} · root directory for -p1 · {root}")
    print("Verified one change under the specified contracts. Source unchanged.")
