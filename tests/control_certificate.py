"""Replay a real control partition in Lean and test invalid certificates."""

import json
import subprocess
import sys
import tempfile
from copy import deepcopy
from pathlib import Path

root = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(root / "python"))
from lifegraph.formal.verify import replay  # noqa: E402


def certificate(blocks, pairs):
    # Dense indices prevent arbitrary block IDs from wrapping as Fin literals.
    index = {b["id"]: i for i, b in enumerate(blocks)}
    reps = dict(pairs)
    n = len(blocks)
    assert n and len(index) == n == len(pairs) and reps.keys() == index.keys()
    labels = {}
    rows = []
    for block in blocks:
        site = block["id"]
        label = ("site", site) if block["instructions"] else ("test", block["condition"])
        code = labels.setdefault(label, len(labels))
        rep = index[reps[site]]
        successors = [index[s] for s in block["successors"]]
        rows.append(f"⟨{code}, {rep}, {successors}⟩")
    return (
        (root / "formal/Control.lean").read_text()
        + f"""
def graph (i : Fin {n}) : Control.Block {n} :=
  ([{", ".join(rows)}] : List (Control.Block {n}))[i.val]'i.isLt
theorem certified : Control.Stable graph := by decide
theorem equivalent (word : List Nat) (x y : Fin {n}) (same : (graph x).rep = (graph y).rep) :
    Control.trace graph x word = Control.trace graph y word :=
  Control.same_trace graph certified word x y same
#print axioms equivalent
#eval ("lifegraph" ++ "-checked")
"""
    )


def reject(blocks, pairs):
    code = certificate(blocks, pairs)
    try:
        replay(code)
    except ValueError as exc:
        assert "decide" in str(exc) and "false" in str(exc), exc
    else:
        raise AssertionError("Lean accepted an invalid partition")


with tempfile.TemporaryDirectory() as work:
    source = Path(work) / "control.cpp"
    report = Path(work) / "control.json"
    source.write_text("""
void branches(bool x, bool y, int w) {
  auto p = new int;
  if (x) { if (y) ++w; }
  else   { if (y) --w; }
  delete p;
}
""")
    subprocess.run(
        [root / "lifegraph", "--core", source, "--json", report], check=True, capture_output=True
    )
    data = json.loads(report.read_text())

(row,) = data["functions"]
blocks = next(f["blocks"] for f in data["ir"] if f["id"] == row["id"])
pairs = row["control_classes"]
replay(certificate(blocks, pairs))

# Find a merged branch with distinguishable arms without relying on Clang block numbering.
reps = dict(pairs)
branch = next(
    i
    for i, b in enumerate(blocks)
    if reps[b["id"]] != b["id"] and len({reps[s] for s in b["successors"]}) == 2
)
swapped = deepcopy(blocks)
swapped[branch]["successors"].reverse()
reject(swapped, pairs)
changed = deepcopy(blocks)
changed[branch]["condition"] += "_different"
reject(changed, pairs)

# Forge a merge of a one-way empty block with an instruction site.
empty = next(b for b in blocks if not b["instructions"] and len(b["successors"]) == 1)
site = next(b for b in blocks if b["instructions"])
forged = dict(reps)
forged[empty["id"]] = site["id"]
reject(blocks, list(forged.items()))
print("Lean control partition checked. Rejected swapped arms, changed label and forged merge.")
