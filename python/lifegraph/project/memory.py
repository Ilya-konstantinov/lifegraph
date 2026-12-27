"""Interface to the native memory interpreter."""

import json
import subprocess


def analyze_memory(binary, functions):
    """Send only summaries with memory IR to the native interpreter."""
    payload = {
        uid: {k: fn[k] for k in ("name", "location", "memory_ir")}
        for uid, fn in functions.items()
        if fn.get("memory_ir")
    }
    try:
        native = subprocess.run(
            [binary.parent / "memory-analysis"],
            input=json.dumps(payload),
            text=True,
            capture_output=True,
            check=True,
            timeout=120,
        )
        memory = json.loads(native.stdout)
        print(
            "[MEMORY IR]",
            memory["summaries"],
            "functions in IR ·",
            memory["counts"],
            "· conditional analyses",
            len(memory["conditional"]),
        )
        for move in memory.get("transfers", []):
            if move["status"] == "REVIEW":
                print(
                    "[REVIEW]",
                    move["function"],
                    move["field"] + ".push_back(" + move["argument"] + ")",
                    "·",
                    move["location"],
                )
        for entry in memory["functions"]:
            plan = entry.get("copy_plan", {})
            for key in plan.get("borrowed", []):
                print(
                    "[REVIEW]", entry["name"], plan["slots"][key], "→ borrow ·", entry["location"]
                )
        return memory
    except (OSError, ValueError, subprocess.SubprocessError) as exc:
        print("[MEMORY IR] UNKNOWN", exc)
        return dict(status="UNKNOWN", reason=str(exc))
