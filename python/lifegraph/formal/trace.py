"""Translate a handwritten single-resource trace into the verifier's input."""

import re
from pathlib import Path

from .verify import IDENT, verify


def _encode(lines):
    # Source positions and the implicit destructor suffix belong to the
    # adapter, never to the input. parse() also validates branch coverage.
    slots = []
    suffix = []
    rows = []
    paths = 0
    steps = 0
    for number, line in enumerate(lines, 1):
        words = line.partition("#")[0].split()
        if not words:
            continue
        op, *args = words
        if not slots:
            if (
                op != "slots"
                or not 2 <= len(args) <= 64
                or len(set(args)) != len(args)
                or not all(re.fullmatch(IDENT, x) for x in args)
            ):
                raise ValueError(f"line {number} · expected slots followed by 2–64 distinct names")
            slots = args
            suffix = [f"clear {x} 0" for x in reversed(slots)]
        elif op == "path":
            if len(args) != 1 or paths >= 64:
                raise ValueError(f"line {number} · expected path - or path flag=0 (up to 64 paths)")
            if paths:
                rows.extend(suffix)
            paths += 1
            steps = 0
        else:
            if not paths or len(args) != {"copy": 2, "clear": 1, "use": 1}.get(op):
                raise ValueError(
                    f"line {number} · expected path, copy dst src, clear slot, or use slot"
                )
            for name in args:
                if name not in slots:
                    raise ValueError(f"line {number} · unknown slot {name}")
            steps += 1
            if steps + len(slots) > 128:
                raise ValueError(f"line {number} · more than 128 steps including scope exit")
            words.append(str(number))
        rows.append(" ".join(words))
    if not paths:
        raise ValueError("expected at least one path declaration")
    rows.extend(suffix)
    return "\n".join(rows)


def verify_file(path, candidate, certificate=None):
    try:
        with Path(path).open(encoding="utf-8-sig") as source:
            text = _encode(source)
    except (OSError, ValueError) as exc:
        print("[UNKNOWN]", exc)
        return 3
    return verify(text, candidate, certificate)
