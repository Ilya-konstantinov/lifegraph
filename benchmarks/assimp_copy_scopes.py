"""Check two local conditional certificates using an existing Assimp compile database."""

import json
import subprocess
import tempfile
from collections import Counter
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
DB = ROOT / "build/public/project-assimp"
SOURCE = ROOT / "build/public/assimp-5.4.3/code/AssetLib/Blender/BlenderLoader.cpp"
WORK = Path(tempfile.mkdtemp(prefix="assimp-copy-scopes-", dir=ROOT / "build"))
PROOFS = WORK / "proofs"
PATCH = WORK / "material.diff"
REPORT = WORK / "review.json"

# One-based coordinates in the stock 5.4.3 source, independent of the CFG IDs.
DECL = {"mat": "788:39", "pMat": "943:41"}
USES = {
    "mat": {"791:52": "handle_comparison", "797:51": "container_owner_copy"},
    "pMat": {"947:17": "null_check", "947:34": "read", "949:89": "field_string_copy"},
}
UNEVALUATED = {"mat": [], "pMat": ["945:40", "945:61"]}
EDITS = {
    "mat": "const auto& mat = mesh->mat[it.first];",
    "pMat": "auto* const pMat = (mesh->mat[m]).get();",
}


def location(pos):
    return f"{SOURCE}:{pos}"


def check_model(model, audit):
    name = model["resource"]
    decl = location(DECL[name])
    assert model["location"] == audit["location"] == decl
    assert model["name"] == "Assimp::BlenderImporter::ConvertMesh"
    assert model["status"] == "CHECKED" and model["mode"] == "stable_copy"
    assert model["holds"] == 1 and model["assumptions"]
    assert model["states"] and all(s[2:] == [1, False] for s in model["states"])
    assert audit["lifetime"] == "UNPROVEN"
    assert model["effects_to_review"] == audit["effects"]
    if name == "pMat":
        assert audit["effects"] == [
            {"effect": "check_readonly_call_effects", "location": location("949:41")}
        ]

    expected = [(location(pos), kind) for pos, kind in USES[name].items()]
    skipped = [(location(pos), "unevaluated") for pos in UNEVALUATED[name]]
    assert sorted((u["location"], u["use"]) for u in audit["uses"]) == sorted(expected + skipped)
    uses = sorted(loc for loc, _ in expected)
    assert sorted(model["expected_uses"]) == sorted(model["projected_uses"]) == uses

    # A release has its own identity, even if several exits use one source location.
    events = [(b["id"], e) for b in model["blocks"] for e in b["events"]]
    cleanup = []
    for block, event in events:
        if event["kind"] == "release":
            loc = event["location"]
            assert loc.startswith(f"{decl}@cleanup:{block}:") and loc.split(":")[-1].isdigit()
            cleanup.append(loc)
    assert len(cleanup) == 1, cleanup
    assert Counter((e["kind"], e["location"]) for _, e in events) == Counter(
        [("acquire", decl), ("release", cleanup[0])] + [("use", loc) for loc in uses]
    )
    assert sorted(model["remove"]) == sorted([decl, *cleanup])
    proof = model["proof"]
    certificate = Path(proof["certificate"])
    assert proof["status"] == "PROVED" and certificate.parent == PROOFS
    text = certificate.read_text()
    assert "theorem stable_copy_shape" in text and "theorem stable_copy_event" in text
    print(
        name,
        "conditional PROVED",
        certificate.name,
        "uses",
        list(USES[name]),
        "removed",
        [DECL[name], cleanup[0].split("@")[-1]],
    )
    return certificate


print(WORK, flush=True)
command = [ROOT / "lifegraph", "--core", SOURCE, "-p", DB]
for pos in DECL.values():
    command.extend(["--copy-site", location(pos.split(":")[0])])
command.extend(
    ["--assume-stable-copies", "--cert-dir", PROOFS, "--review-diff", PATCH, "--json", REPORT]
)
original = SOURCE.read_bytes()
with (WORK / "review.log").open("w") as log:
    subprocess.run(command, cwd=ROOT, check=True, stdout=log)
report = json.loads(REPORT.read_text())
assert report["units"] == 1 and not report["skipped"]
review = report["copy_review"]
assert review["status"] == "REVIEW" and review["parsed"]
assert review["lifetime"] == "UNPROVEN" and review["replay"]["status"] == "UNKNOWN"
print("Joint edit REVIEW, lifetime UNPROVEN, replay UNKNOWN")
assert len(review["edits"]) == 2 and {e["variable"]: e["new"] for e in review["edits"]} == EDITS
models = review["stable_copies"]
assert sorted(m["resource"] for m in models) == sorted(DECL)
certificates = set()
for model in models:
    (audit,) = (c for c in report["copy_audit"]["copies"] if c["location"] == model["location"])
    certificates.add(check_model(model, audit))
assert len(certificates) == 2 and certificates == set(PROOFS.glob("*.lean"))
subprocess.run(["git", "apply", "--check", PATCH], cwd=ROOT, check=True)
assert SOURCE.read_bytes() == original
print("Both sizeof operands excluded, git apply --check passed, source unchanged")
