"""Plan one arena for an explicit, closed, sequential lifetime trace.

Input: {"events":[{"op":"alloc","id":"a","size":64,"align":8},
                  {"op":"use","id":"a"},{"op":"free","id":"a"}]}.
Each id denotes one allocation. All events may have nondecreasing integer
timestamps t; ties follow array order. Otherwise time is the event index.
Use is instantaneous. Escape means external aliases may exist until free:
the allocation still contributes to live bytes but is excluded from reuse
and retention estimates. Every allocation needs an explicit free.
"""

import argparse
import json
from bisect import bisect_left, insort
from pathlib import Path


def _lifetimes(model):
    if not isinstance(model, dict) or set(model) != {"events"}:
        raise ValueError("expected an object with an events array")
    events = model["events"]
    if not isinstance(events, list) or not events:
        raise ValueError("expected a nonempty trace")
    timed = isinstance(events[0], dict) and "t" in events[0]
    common = {"op", "id", "t"} if timed else {"op", "id"}
    records = {}
    previous = -1
    for i, event in enumerate(events):
        if not isinstance(event, dict):
            raise ValueError(f"step {i} · expected an object")
        op, key, time = event.get("op"), event.get("id"), event.get("t", i)
        if not isinstance(key, str) or not key.strip():
            raise ValueError(f"step {i} · id must be nonempty")
        expected = common | {"size", "align"} if op == "alloc" else common
        if set(event) != expected or op not in ("alloc", "use", "escape", "free"):
            raise ValueError(f"step {i} · unknown event or invalid fields")
        if type(time) is not int or time < 0 or time < previous:
            raise ValueError(f"step {i} · t must be a nonnegative integer and must not decrease")
        previous = time
        if op == "alloc":
            size, align = event["size"], event["align"]
            if type(size) is not int or size < 1:
                raise ValueError(f"step {i} · size must be a positive integer")
            if type(align) is not int or align < 1 or align & (align - 1):
                raise ValueError(f"step {i} · align must be a power of two")
            if key in records:
                raise ValueError(f"step {i} · duplicate id {key}")
            records[key] = dict(
                size=size, align=align, alloc=i, start=time, last_use=None, escape=None
            )
            continue
        if key not in records or "free" in records[key]:
            raise ValueError(f"step {i} · {op} on inactive allocation {key}")
        row = records[key]
        if op == "use":
            row["last_use"] = time
        elif op == "escape":
            if row["escape"] is None:
                row["escape"] = i
        else:
            row.update(free=i, end=time)
            last = row["start"] if row["last_use"] is None else row["last_use"]
            row["retained_ticks"] = time - last if row["escape"] is None else None
    for key, row in records.items():
        if "free" not in row:
            raise ValueError(f"missing free for {key}")
    return records, events, "t" if timed else "event_index"


def _align(offset, alignment):
    return (offset + alignment - 1) & -alignment


def _verify(records, offsets, span, alignment):
    """Sweep by address, independently of the allocator's sweep by time.

    Intervals currently intersecting this byte must be disjoint in time.
    Half-open ranges permit adjacent objects and reuse after free.
    """
    if set(offsets) != {k for k, r in records.items() if r["escape"] is None}:
        raise ValueError("arena membership mismatch")
    endpoints = []
    for key, base in offsets.items():
        r = records[key]
        limit = base + r["size"]
        if (
            base < 0
            or limit > span
            or alignment <= 0
            or base % r["align"]
            or alignment % r["align"]
        ):
            raise ValueError(f"invalid bounds or alignment for {key}")
        life = (r["alloc"], r["free"], key)
        endpoints.extend([(base, 1, life), (limit, 0, life)])
    active = []
    for _, entering, life in sorted(endpoints):
        i = bisect_left(active, life)
        if not entering:
            active.pop(i)
        elif (i and active[i - 1][1] > life[0]) or (i < len(active) and active[i][0] < life[1]):
            raise ValueError(f"overlapping lifetimes at the same address for {life[2]}")
        else:
            active.insert(i, life)


def analyze(model):
    """Return a checked first-fit layout or UNKNOWN for malformed/open traces."""
    try:
        records, events, clock = _lifetimes(model)
        active, offsets = [], {}
        live = peak = external = outside_peak = inside_peak = 0
        span = monotonic = retained = 0
        alignment = 1
        for e in events:
            key = e["id"]
            row = records[key]
            if e["op"] not in ("alloc", "free"):
                continue
            size, align = row["size"], row["align"]
            delta = size if e["op"] == "alloc" else -size
            live += delta
            peak = max(peak, live)
            if row["escape"] is not None:
                external += delta
                outside_peak = max(outside_peak, external)
                continue
            inside_peak = max(inside_peak, live - external)
            if delta < 0:
                base = offsets[key]
                active.remove((base, base + size))
                continue

            # First fit in the active address map. Last use never releases
            # storage. Reuse starts only after the actual free event.
            base = 0
            for start, end in active:
                if base + size <= start:
                    break
                base = _align(end, align)
            insort(active, (base, base + size))
            offsets[key] = base
            alignment = max(alignment, align)
            span = max(span, base + size)
            monotonic = _align(monotonic, align) + size
            retained += size * row["retained_ticks"]
        _verify(records, offsets, span, alignment)
        return dict(
            status="CHECKED",
            clock=clock,
            peak_live_bytes=peak,
            retained_byte_ticks=retained,
            records=records,
            arena=dict(
                bytes=span,
                alignment=alignment,
                offsets=offsets,
                peak_live_bytes=inside_peak,
                no_reuse_bytes=monotonic,
                reserved_plus_external_peak=span + outside_peak,
            ),
        )
    except ValueError as exc:
        return dict(status="UNKNOWN", reason=str(exc))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("file", type=Path)
    parser.add_argument("--json", action="store_true")
    args = parser.parse_args()
    try:
        data = json.loads(args.file.read_text(encoding="utf-8"))
        profile = isinstance(data, dict) and set(data) == {"events", "stats"}
        result = analyze({"events": data["events"]} if profile else data)
        if profile and result["status"] == "CHECKED":
            stats = data["stats"]
            if not isinstance(stats, dict) or stats.get("clock") != "steady_ns":
                raise ValueError("expected a steady_ns profile")
            result["clock"] = "steady_ns"
            result["profile"] = stats
    except (ValueError, OSError) as exc:
        result = dict(status="UNKNOWN", reason=str(exc))
    if args.json:
        print(json.dumps(result, indent=2, ensure_ascii=False))
    elif result["status"] == "UNKNOWN":
        print("[UNKNOWN]", result["reason"])
    else:
        arena = result["arena"]
        if "profile" in result:
            print("Instrumented operations", result["profile"].get("totals", {}))
        print("Layout verified for the supplied trace only. C++ behavior remains unverified.")
        print(
            f"Peak live data {result['peak_live_bytes']} B · arena {arena['bytes']} B "
            f"with base alignment {arena['alignment']} B · without reuse "
            f"{arena['no_reuse_bytes']} B"
        )
        print(
            f"Arena reservation plus peak external storage {arena['reserved_plus_external_peak']} B"
        )
        print(
            f"Retention excluding escaped objects {result['retained_byte_ticks']} byte-ticks "
            f"({result['clock']}, measured from alloc when there is no use)"
        )
        for key, row in result["records"].items():
            if row["escape"] is not None:
                print(f"  {key} · outside arena, escaped at step {row['escape']}")
            else:
                start = arena["offsets"][key]
                print(
                    f"  {key} · bytes [{start}, {start + row['size']}) · steps "
                    f"[{row['alloc']}, {row['free']}) · retention {row['retained_ticks']}"
                )
    return 0 if result["status"] == "CHECKED" else 3
