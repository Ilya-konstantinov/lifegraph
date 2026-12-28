#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")"
./build.sh
ctest --test-dir build/cmake --output-on-failure
python3 tests/protocol.py
if [[ $(<build/cmake/core-enabled) == 1 ]]; then
    python3 tests/core.py
    python3 tests/entry_coverage.py
    python3 tests/domain.py
    python3 tests/retention.py
    python3 tests/heap.py
    python3 tests/parameters.py
    python3 tests/copy_audit.py
    python3 tests/copy_diff.py
    python3 tests/edit_replay.py
    python3 tests/get_arguments.py
    python3 tests/review_safety.py
    python3 tests/range_copies.py
    python3 tests/container_owners.py
    python3 tests/scalar.py
    python3 tests/semantics.py
    python3 tests/short_circuit.py
    python3 tests/predicates.py
    python3 tests/lifetimes.py
    python3 tests/lifecycle.py
    python3 tests/allocation.py
    python3 tests/destructor_order.py
    python3 tests/release_plan.py
    python3 tests/joint.py
    python3 tests/standard_types.py
    python3 tests/inheritance.py
    python3 tests/field_audit.py
    python3 tests/manual.py
    python3 tests/transfers.py
    python3 tests/field_plan.py
    python3 tests/constructors.py
    python3 tests/count_cfg.py
    python3 tests/shutdown.py
fi

run_tests() {
    local test
    for test in "$@"; do
        python3 "tests/$test.py"
    done
}

run_tests check stages queue compdb template_identity memory_ir
bash tests/container_moves.sh
run_tests returned_buffers multitu identity flow_runtime flow_ownership proof_runtime
run_tests scan project_graph project_integration contracts ownership_schedule regions
run_tests region_project profile architecture_solver architecture_fields architecture_policy

if [[ -x .deps/lean-4.12.0-linux/bin/lean ]] || command -v lean >/dev/null; then
    lean=.deps/lean-4.12.0-linux/bin/lean
    if [[ ! -x "$lean" ]]; then lean=lean; fi
    "$lean" formal/Domain.lean
    "$lean" -o build/Reachability.olean formal/Reachability.lean
    LEAN_PATH=build "$lean" formal/Retention.lean
    "$lean" formal/Protocol.lean
    if [[ $(<build/cmake/core-enabled) == 1 ]]; then
        run_tests core_certificate control_certificate count_certificate copy_scope
    fi
    run_tests proofs manual_trace holds ownership ownership_interleave
    run_tests threads minimize ownership_patch
    run_tests architecture_lean buffer_lifetimes placement_lean automatic_inference
    run_tests architecture_project architecture_patch
else
    echo "Lean unavailable. Skipping proof-dependent tests. --prove will report UNKNOWN."
fi
