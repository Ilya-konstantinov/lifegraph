"""Certify a partition of candidate sites and coverage of exported ownership constraints."""

import subprocess
from pathlib import Path

from lifegraph import PROJECT_DIR

from .verify import replay


def _certificate(plan):
    if (
        not isinstance(plan, dict)
        or plan.get("status") != "CHECKED"
        or plan.get("replayed") is not True
    ):
        raise ValueError("A checked and replayed core plan is required")
    labels = plan.get("labels")
    if not isinstance(labels, dict) or not all(isinstance(s, str) and s for s in labels):
        raise ValueError("Expected ownership site identifiers")
    ids = {site: i for i, site in enumerate(sorted(labels))}

    def encode(sites):
        if not isinstance(sites, list) or not all(isinstance(s, str) and s in ids for s in sites):
            raise ValueError("Expected a list of known ownership sites")
        return [ids[site] for site in sites]

    kept = encode(plan.get("kept"))
    borrowed = encode(plan.get("borrowed"))
    if not isinstance(plan.get("requirements"), list):
        raise ValueError("Missing ownership requirements")
    requirements = [encode(clause) for clause in plan["requirements"]]
    # The only data emitted into the Lean source are dense natural numbers.
    return "\n".join(
        [
            (PROJECT_DIR / "formal/Owners.lean").read_text(encoding="utf-8"),
            "set_option maxRecDepth 8192",
            "set_option maxHeartbeats 2000000",
            f"theorem owners_cover : Owners.Covers {len(ids)} {kept} {borrowed} {requirements} := by decide",
            "#print axioms owners_cover",
            '#eval ("lifegraph" ++ "-checked")',
            "",
        ]
    )


def verify(plan, certificate=None):
    try:
        code = _certificate(plan)
        replay(code)
        if certificate is not None:
            with Path(certificate).open("x", encoding="utf-8") as stream:
                stream.write(code)
    except (OSError, ValueError, subprocess.TimeoutExpired) as exc:
        return {"status": "UNKNOWN", "reason": str(exc)}
    return {
        "status": "PROVED",
        "sites": len(plan["labels"]),
        "requirements": len(plan["requirements"]),
    }
