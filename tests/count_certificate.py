"""Check an intrusive CFG, then mutate its invariant, effects and removal set."""

import sys
import tempfile
from copy import deepcopy
from pathlib import Path

root = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(root / "python"))
from lifegraph.formal.count import verify  # noqa: E402
from lifegraph.formal.verify import replay  # noqa: E402


def event(kind, loc):
    return {"kind": kind, "location": loc, "reason": ""}


def block(i, events, successors):
    return {"id": i, "events": events, "successors": successors}


model = {
    "id": "test",
    "name": "loop",
    "status": "CHECKED",
    "mode": "isolated",
    "resource": "resource",
    "holds": 0,
    "entry": 20,
    "remove": ["inc", "dec"],
    "blocks": [
        block(20, [event("acquire", "first")], [30]),
        block(30, [event("acquire", "inc"), event("use", "read")], [40, 50]),
        block(40, [event("use", "read")], [50]),
        block(50, [event("release", "dec")], [30, 60]),
        block(60, [event("release", "last")], [70]),
        block(70, [], []),
    ],
    "states": [
        [20, 0, 0, False],
        [30, 1, 1, False],
        [40, 2, 1, False],
        [50, 2, 1, False],
        [60, 1, 1, False],
        [70, 0, 0, True],
    ],
}


def reject(bad, *, kernel=False):
    with tempfile.TemporaryDirectory() as work:
        cert = Path(work) / "Bad.lean"
        result = verify(bad, cert)
        assert result["status"] == "UNKNOWN" and not cert.exists(), result
        if kernel:
            assert "decide" in result["reason"] and "false" in result["reason"], result


with tempfile.TemporaryDirectory() as work:
    dest = Path(work) / "Count.lean"
    result = verify(model, dest)
    assert result["status"] == "PROVED" and result["certificate"] == str(dest), result
    text = dest.read_text()
    assert "count_safe" in text and "sorry" not in text and "read" not in text
    assert verify(model, dest)["status"] == "UNKNOWN" and dest.read_text() == text

# First block, one branch and post-death successor must all have their actual state.
for i in [0, 2, 5]:
    bad = deepcopy(model)
    bad["states"].pop(i)
    reject(bad, kernel=True)


# These are event-level failures in one block. The final state alone may look balanced.
def linear(events, holds=0):
    return dict(
        model,
        blocks=[block(20, [event(k, str(i)) for i, k in enumerate(events.split())], [])],
        states=[[20, holds, holds, False]],
        remove=["0", "1"],
        holds=holds,
        mode="protected" if holds else "isolated",
    )


ok = linear("acquire release use", 1)
assert verify(ok)["status"] == "PROVED"
reject(linear("acquire release"), kernel=True)  # temporary loss of liveness
reject(linear("release acquire", 1), kernel=True)  # release of protected owner
reject(linear("acquire release acquire", 1), kernel=True)  # unbalanced exit
reject(dict(linear("acquire release acquire release", 1), remove=["2", "1"]), kernel=True)
for suffix in ["use", "acquire release"]:
    bad = deepcopy(model)
    bad["blocks"][-1]["events"] = [event(k, k) for k in suffix.split()]
    reject(bad, kernel=True)

cyclic = deepcopy(ok)
cyclic["blocks"][0]["successors"] = [20]
reject(cyclic)
unreachable = deepcopy(ok)
unreachable["blocks"].append(block(10, [], []))
unreachable["entry"] = 10
unreachable["states"] = [[10, 1, 1, False]]
reject(unreachable)

for change in [
    {"status": "UNKNOWN"},
    {"remove": []},
    {"remove": ["read"]},
    {"remove": ["unknown"]},
    {"remove": ["inc", "inc"]},
    {"mode": "protected"},
    {"entry": True},
    {"states": [[20, 0, 0, 0]]},
    {"blocks": [block(20, [], [99])]},
    {"blocks": [block(20, [event("unknown", "inc")], [])]},
]:
    reject(dict(model, **change))
print("Lean count certificate checked a loop and rejected invalid tables, edits and effects.")

# A local copy can have a distinct destructor at each return site. An iteration
# may also end its lifetime and flow back to the same declaration.
copy = dict(
    model,
    mode="stable_copy",
    holds=1,
    remove=["copy", "early", "normal"],
    blocks=[
        block(20, [event("acquire", "copy")], [30, 40]),
        block(30, [event("release", "early")], []),
        block(40, [event("use", "read"), event("release", "normal")], [20, 50]),
        block(50, [], []),
    ],
    states=[[20, 1, 1, False], [30, 2, 1, False], [40, 2, 1, False], [50, 1, 1, False]],
)
with tempfile.TemporaryDirectory() as work:
    dest = Path(work) / "Stable.lean"
    result = verify(copy, dest)
    assert result["status"] == "PROVED", result
    code = dest.read_text()
    assert "theorem stable_copy_event" in code
    # Bypass the encoder. This second complete lifetime is individually safe
    # but violates the one-declaration constraint on the static graph.
    forged = code.replace("[0, 1, 3], [⟨", "[0, 1, 3, 4, 5], [⟨").replace(
        "[.release 1]", "[.release 1, .acquire 4, .release 5]"
    )
    assert ".acquire 4" in forged and "[0, 1, 3, 4, 5]" in forged
    try:
        replay(forged)
    except ValueError as exc:
        assert "decide" in str(exc) and "false" in str(exc), exc
    else:
        raise AssertionError("Lean accepted two declarations in a stable-copy projection")

reject(dict(copy, holds=0))
reject(dict(copy, remove=["copy", "early"]))
reject(dict(copy, remove=["copy", "early", "normal", "read"]))
reject(dict(linear("acquire release", 1), mode="stable_copy"))
reject(dict(linear("acquire use", 1), mode="stable_copy", remove=["0"]))
reject(
    dict(
        linear("acquire use release acquire release", 1),
        mode="stable_copy",
        remove=["0", "2", "3", "4"],
    )
)
# Ordinary protected use remains legal outside a local copy. The stricter
# copy projection must reject both use before acquisition and use after release.
reject(dict(ok, mode="stable_copy"), kernel=True)
reject(dict(linear("use acquire release", 1), mode="stable_copy", remove=["1", "2"]), kernel=True)
# Even a closed but unreachable extra row must satisfy the copy invariant.
extra = deepcopy(copy)
extra["blocks"].append(block(60, [], [60]))
extra["states"].append([60, 2, 2, False])
reject(extra, kernel=True)
print("Lean stable-copy certificate checked multiple returns and rejected out-of-scope uses.")
