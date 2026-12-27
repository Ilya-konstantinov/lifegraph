"""Review-only suggestions. A moved consumer can outlive the returned record."""

from collections import Counter, defaultdict


def review(data):
    factories, callers, calls, uses = (defaultdict(list) for _ in range(4))
    functions = data["functions"]
    for uid, fn in functions.items():
        if fn.get("returned_record"):
            factories[fn["returned_record"]].append(uid)
        for client in fn.get("returned_clients", []):
            callers[client["callee"]].append(dict(client, caller=fn["name"], uid=uid))
        for callee, site in fn.get("calls", []):
            calls[callee].append((uid, site))
        for fid, site in fn.get("uses", []):
            uses[fid].append((uid, site))

    def conflict(uid, fact, clients):
        if fact["issue"]:
            return fact["issue"]
        if factories[fact["record"]] != [uid]:
            return "multiple functions return this type"
        if not clients or Counter(calls[uid]) != Counter(
            (c["uid"], c["location"]) for c in clients
        ):
            return "could not match all call sites"
        if uses[fact["field"]]:
            return "separate access to the owner · " + uses[fact["field"]][0][1]
        moves = []
        for c in clients:
            if c["kind"] not in ("local", "temporary"):
                return "unknown use of the result · " + c["location"]
            moved = False
            for u in c["uses"]:
                if u["kind"] == "observe" and u["field"] not in (fact["field"], fact["consumer"]):
                    continue
                if (
                    c["kind"] == "local"
                    and u["field"] == fact["consumer"]
                    and u["kind"] == "move"
                    and not moved
                ):
                    moved = True
                    moves.append((c["uid"], u["location"]))
                else:
                    return "unsupported field use · " + u["location"]
        if Counter(moves) != Counter(uses[fact["consumer"]]):
            return "additional access to the consumer"
        if not moves:
            return "could not trace a move of the consumer"

    result = []
    for uid, fn in functions.items():
        for fact in fn.get("returned_buffers", []):
            record = data["records"].get(fact["record"], {})
            fields = {f["id"]: f["name"] for f in record.get("fields", [])}
            clients = callers[uid]
            reason = conflict(uid, fact, clients)
            if not reason and not {fact["field"], fact["consumer"]} <= fields.keys():
                reason = "missing aggregate fields"
            row = dict(fact, factory=fn["name"], clients=clients)
            if reason:
                row.update(status="BLOCKED", reason=reason)
            else:
                row.update(
                    status="REVIEW",
                    subject=record["name"] + "::" + fields[fact["field"]],
                    borrower=fields[fact["consumer"]],
                    strategy="unique_ptr",
                    changes=[
                        "replace make_shared with make_unique",
                        "std::move(" + fact["name"] + ") on return",
                    ],
                    obligations=[
                        "Check for aggregate copies and calls outside the index.",
                        "Verify that the address stays valid after passing data() and that no reallocation occurs.",
                        "The buffer must outlive the last read, including reads in destructors and on error paths.",
                        "Check the ABI, allocator effects and whether std::move actually transfers ownership.",
                    ],
                )
            result.append(row)
    return result
