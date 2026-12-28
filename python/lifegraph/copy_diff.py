"""Format syntax-checked, opt-in declaration edits from the native analyzer."""

import difflib
import hashlib
import os
from collections import defaultdict
from pathlib import Path


def sites(values):
    result = []
    for value in values:
        path, sep, line = value.rpartition(":")
        if not sep or not path or not line.isdecimal() or not 1 <= int(line) < 2**32:
            raise ValueError("Expected --copy-site FILE:LINE")
        row = {"file": str(Path(path).resolve(strict=True)), "line": int(line)}
        if row in result:
            raise ValueError(f"Duplicate copy site {value}")
        result.append(row)
    return result


def write_review(data, output, selected):
    if data["status"] != "REVIEW" or not data["parsed"] or len(data["edits"]) != len(selected):
        raise ValueError("Missing or incomplete source review")
    groups = defaultdict(list)
    for row in [*data["edits"], *data.get("argument_edits", ())]:
        groups[Path(row["file"])].append(row)
    base = Path.cwd()
    if not all(path.is_relative_to(base) for path in groups):
        base = Path(os.path.commonpath([path.parent for path in groups]))
    lines = []
    for path, group in sorted(groups.items()):
        label = path.relative_to(base).as_posix()
        if any(c in label for c in "\n\r\t"):
            raise ValueError("Unsupported filename in review diff")
        before = after = path.read_bytes()
        if hashlib.sha256(before).hexdigest() != data["sha256"].get(str(path)):
            raise ValueError(f"Source changed during analysis: {path}")
        stop = len(before)
        for edit in sorted(group, key=lambda e: -e["start"]):
            first, last = edit["start"], edit["end"]
            if not (0 <= first < last <= stop) or before[first:last] != edit["old"].encode():
                raise ValueError(f"Stale or overlapping copy at {edit['location']}")
            after = after[:first] + edit["new"].encode() + after[last:]
            stop = first
        for line in difflib.diff_bytes(
            difflib.unified_diff,
            before.splitlines(True),
            after.splitlines(True),
            fromfile=("a/" + label).encode(),
            tofile=("b/" + label).encode(),
        ):
            lines.append(line)
            if not line.endswith(b"\n"):
                lines.append(b"\n\\ No newline at end of file\n")
    if not lines:
        raise ValueError("No changes to review")
    with output.open("xb") as stream:
        stream.writelines(lines)
    data["base"] = str(base)
    data["path"] = str(output)
