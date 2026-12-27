"""Parse and validate explicit ownership contracts."""

import json
import re

NAME = r"[A-Za-z_]\w*"
QUALIFIED = NAME + r"(?:::" + NAME + ")*"


def unique(items):
    result = {}
    for key, value in items:
        if key in result:
            raise ValueError(f"duplicate contract key {key}")
        result[key] = value
    return result


def valid(value, pattern=QUALIFIED):
    return isinstance(value, str) and re.fullmatch(pattern, value, re.ASCII)


def load_contracts(path):
    d = json.loads(path.read_text(encoding="utf-8"), object_pairs_hook=unique)
    lists = {"shared_fields", "callbacks", "unlock"}
    if (
        not isinstance(d, dict)
        or set(d) - lists - {"version", "resources", "entries", "protected", "concurrency"}
        or type(d.get("version")) is not int
        or d["version"] != 1
        or not isinstance(d.get("resources"), dict)
        or not d["resources"]
    ):
        raise ValueError("expected contract version 1 and a nonempty resources object")
    for key in lists:
        v = d.get(key, [])
        if not isinstance(v, list) or not all(valid(x) for x in v) or len(set(v)) != len(v):
            raise ValueError("invalid list for " + key)
    for cls, model in d["resources"].items():
        if (
            not valid(cls)
            or not isinstance(model, dict)
            or set(model) - {"acquire", "release", "use", "initial", "destruction"}
            or model.get("destruction") != "last_release"
            or type(model.get("initial")) is not int
            or model["initial"] not in (0, 1)
            or not isinstance(model.get("use", []), list)
        ):
            raise ValueError("invalid model for " + cls)
        names = [model.get("acquire"), model.get("release"), *model.get("use", [])]
        if not all(valid(x, NAME) for x in names) or len(set(names)) != len(names):
            raise ValueError("invalid operations for " + cls)
    entries = d.get("entries", {})
    if not isinstance(entries, dict):
        raise ValueError("entries must be an object")
    for fn, entry in entries.items():
        if (
            not valid(fn)
            or not isinstance(entry, dict)
            or set(entry) != {"resource", "holds", "effects"}
            or not isinstance(entry["resource"], str)
            or entry["resource"] not in d["resources"]
            or type(entry["holds"]) is not int
            or entry["holds"] not in (0, 1)
            or entry["effects"] != "isolated_count_only"
        ):
            raise ValueError("invalid precondition for " + fn)
    rules = d.get("protected", [])
    if not isinstance(rules, list):
        raise ValueError("protected must be an array")
    keys = {"mutex", "guard", "container", "getter", "resource", "preserves", "effects"}
    for rule in rules:
        if (
            not isinstance(rule, dict)
            or set(rule) != keys
            or not all(valid(rule[k]) for k in keys - {"preserves", "effects"})
            or rule["resource"] not in d["resources"]
            or rule["effects"] != "exclusive_guard_stable_owner_count_only"
            or not isinstance(rule["preserves"], list)
            or not all(valid(x, r"(?:[A-Za-z_]\w*::)*~?[A-Za-z_]\w*") for x in rule["preserves"])
        ):
            raise ValueError("invalid protected contract")
    if "concurrency" in d:
        rule = d["concurrency"]
        if (
            not isinstance(rule, dict)
            or set(rule) - {"scope", "replace", "mutexes"}
            or "replace" not in rule
            or "scope" not in rule
            or rule["scope"] != "closed_joined_pair"
            or not isinstance(rule["replace"], dict)
            or not d.get("shared_fields")
            or any(
                not valid(name) or field not in d["shared_fields"] or name in operations(d)
                for name, field in rule["replace"].items()
            )
        ):
            raise ValueError("invalid concurrency contract")
        mutexes = rule.get("mutexes", {})
        if not isinstance(mutexes, dict):
            raise ValueError("invalid mutexes contract")
        for cls, pair in mutexes.items():
            if (
                not valid(cls)
                or cls.startswith("std::")
                or not isinstance(pair, dict)
                or set(pair) != {"lock", "unlock"}
                or not all(valid(x, NAME) for x in pair.values())
                or pair["lock"] == pair["unlock"]
                or any(cls + "::" + x in operations(d) for x in pair.values())
            ):
                raise ValueError("invalid locking methods for " + cls)
    return d


def operations(config):
    ops = {}
    for cls, model in config["resources"].items():
        for op in ("acquire", "release"):
            ops[cls + "::" + model[op]] = (cls, op)
        for method in model.get("use", []):
            ops[cls + "::" + method] = (cls, "use")
    return ops
