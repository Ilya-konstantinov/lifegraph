"""Handwritten traces use the same Lean checker, without a compilation database."""
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]


def run(path, expected, *args, candidate='view'):
    result = subprocess.run([ROOT/'lifegraph', '--trace', path, '--prove', candidate, *args],
                            cwd=path.parent, capture_output=True, text=True, timeout=100)
    assert result.returncode == expected, result
    assert {0: '[MODEL SAFE]', 1: '[MODEL UNSAFE]', 3: '[UNKNOWN]'}[expected] in result.stdout, result
    return result.stdout


with tempfile.TemporaryDirectory() as work:
    trace = Path(work)/'manual.trace'
    proof = Path(work)/'manual.lean'
    sample = ROOT/'examples/manual.trace'
    run(sample, 0, '--certificate', proof)
    assert 'theorem verified1' in proof.read_text()
    run(sample, 3, candidate='owner')
    run(trace, 3)  # missing file
    trace.write_text(sample.read_text().replace('copy backup owner', '# no backup'))
    answer = run(trace, 1)
    line = next(i for i, row in enumerate(trace.read_text().splitlines(), 1)
                if row.strip() == 'clear owner')
    assert 'transfer=1' in answer and f'{line} clear owner' in answer, answer
    trace.write_text('slots owner view backup\npath -\ncopy view owner\ncopy backup owner\nclear owner')
    assert 'scope exit' in run(trace, 1)
    for malformed in ['', 'path -', 'slots owner owner view\npath -',
                      'slots owner view\ncopy view owner', 'slots owner view\npath x=0',
                      'slots owner view\npath -\npath -', 'slots owner view\npath - extra']:
        trace.write_text(malformed)
        run(trace, 3)
    for actions in ['use view', 'clear invalid', 'copy view', 'clear owner 0', 'use owner 9',
                    'copy view owner\ncopy owner view', 'drop owner', 'use owner\n' * 127]:
        trace.write_text('slots owner view\npath -\n' + actions)
        run(trace, 3)
    trace.write_bytes(b'\xff')
    run(trace, 3)

print('manual traces: verified branches, witness positions, implicit cleanup and invalid input')
