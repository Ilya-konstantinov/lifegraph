#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")"
./build.sh
ctest --test-dir build/cmake --output-on-failure
python3 tests/protocol.py
if [[ $(<build/cmake/core-enabled) == 1 ]]; then
    python3 tests/core.py
    python3 tests/domain.py
    python3 tests/retention.py
    python3 tests/heap.py
    python3 tests/transfers.py
    python3 tests/field_plan.py
    python3 tests/constructors.py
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
    "$lean" formal/Reachability.lean
    "$lean" formal/Protocol.lean
    if [[ $(<build/cmake/core-enabled) == 1 ]]; then
        run_tests core_certificate
    fi
    run_tests proofs manual_trace holds ownership ownership_interleave
    run_tests threads minimize ownership_patch
    run_tests architecture_lean buffer_lifetimes placement_lean automatic_inference
    run_tests architecture_project architecture_patch
else
    echo "Lean unavailable. Skipping proof-dependent tests. --prove will report UNKNOWN."
fi
