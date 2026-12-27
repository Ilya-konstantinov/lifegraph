"""Check candidate borrows extracted from project summaries."""

import subprocess


def proofs(functions, records):
    from lifegraph.formal.verify import certificate, parse, replay

    results = []
    for fn in functions.values():
        model = fn.get("proof")
        if not model or model["class"] not in records:
            continue
        text = model["text"]
        candidates = sorted(
            {row.split()[1] for row in text.splitlines() if row.startswith("copy ")}
        )
        for candidate in candidates:
            entry = dict(
                function=fn["name"], location=fn["location"], root=model["class"], field=candidate
            )
            try:
                slots, paths = parse(text, candidate)
                code, failures = certificate(slots, candidate, paths)
                replay(code)
                entry.update(status="MODEL UNSAFE" if failures else "MODEL SAFE", paths=len(paths))
                if failures:
                    t, i = min(failures, key=lambda x: x[1])
                    entry.update(witness=t.path, line=t.lines[i])
            except (OSError, ValueError, subprocess.TimeoutExpired) as exc:
                entry.update(status="UNKNOWN", reason=str(exc))
            results.append(entry)
    return results
