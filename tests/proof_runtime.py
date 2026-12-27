"""Cross-check classify against two real C++ executions for every trace up to length 4."""
from collections import Counter
from itertools import product
import os
from pathlib import Path
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'python'))

CPP = r"""
#include <iostream>
#include <memory>
#include <sstream>
#include <string>

const char* replay(std::istringstream& trace) {
    std::shared_ptr<int> original[3]{std::make_shared<int>(42)};
    std::shared_ptr<int> revised[3]{std::make_shared<int>(42)};
    std::weak_ptr<int> before = original[0], after = revised[0];
    int* borrowed = nullptr;  // replaces revised[1], which always stays empty

    std::string op;
    int dst, src;
    while (trace >> op) {
        if (!(trace >> dst) || dst < 0 || dst > 2) return "BAD_INPUT";
        if (op == "copy") {
            if (!(trace >> src) || (src != 0 && src != 2)) return "BAD_INPUT";
            original[dst] = original[src];
            if (dst == 1) borrowed = revised[src].get();
            else revised[dst] = revised[src];
        } else if (op == "clear") {
            original[dst].reset();
            if (dst == 1) borrowed = nullptr;
            else revised[dst].reset();
        } else if (op == "use") {
            if (!original[dst]) return "UNKNOWN";
            // A valid original use implies the resource is alive. Check the
            // other resource before even reading the raw pointer. Never dereference it.
            if (after.expired()) return "UNSAFE";
            if (!(dst == 1 ? borrowed : revised[dst].get())) return "UNSAFE";
        } else {
            return "BAD_INPUT";
        }
        // Do not continue into a later use once the two lifetimes diverge.
        if (before.expired() != after.expired()) return "UNSAFE";
    }
    return "SAFE";
}

int main() {
    std::string line;
    while (std::getline(std::cin, line)) {
        std::istringstream trace(line);
        std::cout << replay(trace) << '\n';
    }
}
"""


def traces():
    ops = [('copy', dst, src) for dst in range(3) for src in (0, 2)]
    ops += [(op, i) for op in ('clear', 'use') for i in range(3)]
    for length in range(5):
        yield from product(ops, repeat=length)


def runtime():
    # One line per independent trace. The first, empty line tests the initial state.
    data = ''.join(' '.join(str(token) for op in trace for token in op) + '\n'
                   for trace in traces())
    with tempfile.TemporaryDirectory() as tmp:
        exe = Path(tmp) / 'proof_runtime'
        subprocess.run([os.environ.get('CXX', 'clang++'), '-std=c++20', '-x', 'c++',
                        '-', '-o', exe], input=CPP, text=True, check=True, timeout=60)
        return subprocess.run([exe], input=data, text=True, stdout=subprocess.PIPE,
                              check=True, timeout=30).stdout.splitlines()


def main():
    from lifegraph.formal.verify import classify

    results = runtime()
    counts = Counter(results)
    if len(results) != 22621 or set(counts) != {'SAFE', 'UNSAFE', 'UNKNOWN'}:
        raise AssertionError(f'Unexpected runtime coverage: {counts}')
    for trace, observed in zip(traces(), results, strict=True):
        predicted = classify(1, list(trace))
        if predicted != observed:
            raise AssertionError(f'{trace!r}: C++={observed}, classify={predicted!r}')
    print(f'proof_runtime: {len(results)} traces agree, {dict(counts)}')


if __name__ == '__main__':
    main()
