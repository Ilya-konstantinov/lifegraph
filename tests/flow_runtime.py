"""Compare Lifegraph exit sets against every Boolean input of small C++ programs."""
import os
from pathlib import Path
import subprocess
import tempfile

tool = Path(__file__).resolve().parents[1] / 'lifegraph'
source_text = r"""
struct Options { int value = 0; };
struct Block {
    const Options *target;
    explicit Block(const Options *o) : target(o) {}
};
struct Rep {
    Options options, index_options;
    Block data, index;
    Rep() : data(&options), index(&index_options) {}
};

#ifdef OBSERVE
#include <cstdio>
const char *identify(const Rep &r, const Options *p) {
    if (p == &r.options) return "r.options";
    if (p == &r.index_options) return "r.index_options";
    if (p == nullptr) return "nullptr";
    return "unexpected";
}
#endif

void probe(bool flag) {
    Rep r;
    /* case */
#ifdef OBSERVE
    std::puts(identify(r, r.data.target));
    std::puts(identify(r, r.index.target));
#endif
}

#ifdef OBSERVE
int main() {
    probe(false);
    probe(true);
}
#endif
"""

cases = {
    'copy': 'r.index.target = r.data.target;',
    'keep_or_copy': 'if (flag) { r.index.target = r.data.target; }',
    'two_addresses': '''if (flag) { r.index.target = &r.options; }
                        else { r.index.target = &r.index_options; }''',
    'nullable': 'if (flag) { r.index.target = nullptr; }',
    'both_overwrite': '''if (flag) { r.index.target = nullptr; }
                         else { r.index.target = r.data.target; }''',
    'overwrite_after_merge': '''if (flag) { r.index.target = nullptr; }
                                r.index.target = &r.options;''',
    'copy_before_source_changes': '''r.index.target = r.data.target;
                                     if (flag) { r.data.target = nullptr; }''',
    'clear': 'r.index.target = r.data.target; r.index.target = nullptr;',
}


def run(argv):
    result = subprocess.run(argv, capture_output=True, text=True, timeout=30,
                            env=dict(os.environ, LIFEGRAPH_FLOW='ignored_environment_value'))
    assert result.returncode == 0, (argv, result.stdout, result.stderr)
    return result.stdout.splitlines()


with tempfile.TemporaryDirectory() as folder:
    root = Path(folder)
    for label, body in cases.items():
        source = root / (label + '.cpp')
        source.write_text(source_text.replace('/* case */', body))
        binary = root / label
        run([os.environ.get('CXX', 'clang++'), '-std=c++20', '-DOBSERVE', source, '-o', binary])
        observed = run([binary])
        assert len(observed) == 4 and 'unexpected' not in observed, (label, observed)
        lines = run([tool, source, '--root', 'Rep', '--flow', 'probe'])
        for offset, field in enumerate(('data', 'index')):
            prefix = f'[EXIT] r.{field}.target → '
            targets = sorted(set(observed[offset::2]))
            expected = prefix + '{' + ', '.join(targets) + '}'
            assert [line for line in lines if line.startswith(prefix)] == [expected], (label, expected, lines)
    # With no --flow, a stray environment variable cannot silently change the analysis.
    assert not any(line.startswith('[EXIT]') for line in run([tool, source, '--root', 'Rep']))
    print(f'flow: {2 * len(cases)} exit sets matched all {2 * len(cases)} Boolean executions')
