"""Compare explicit address queries on one synthetic C++ example. No linking."""
import os
from pathlib import Path
import re
import shutil
import subprocess

root = Path(__file__).resolve().parents[1]
os.chdir(root)
Path('build').mkdir(exist_ok=True)
source = 'benchmarks/oracle.cpp'
expected = {i: line.split('// ')[1] for i, line in enumerate(Path(source).read_text().splitlines(), 1)
            if line.strip().startswith('CHECK(')}
gcc = os.environ.get('ORACLE_GXX') or shutil.which('g++')
if not gcc:
    gcc = next(iter(sorted(Path('/nix/store').glob('*-gcc-wrapper-16.*/bin/g++'))), None)
if not gcc:
    raise SystemExit('Set ORACLE_GXX to a g++ executable with -fanalyzer support.')
commands = {
    'clang': [os.environ.get('ORACLE_CLANGXX', 'clang++'), '-std=c++20', '-Qunused-arguments',
              '--analyze', '-Xanalyzer', '-analyzer-checker=debug.ExprInspection',
              source, '-o', 'build/oracle.plist'],
    'gcc': [str(gcc), '-std=c++20', '-O0', '-fanalyzer', '-ftrack-macro-expansion=0',
            '-c', source, '-o', 'build/oracle.o'],
}
for name, cmd in commands.items():
    print(subprocess.check_output([cmd[0], '--version'], text=True).splitlines()[0])
    print(*cmd)
    result = subprocess.run(cmd, env=dict(os.environ, LC_ALL='C'), capture_output=True, text=True)
    log = Path(f'build/oracle-{name}.log')
    log.write_text(result.stderr)
    matches = re.findall(r'oracle\.cpp:(\d+):\d+: warning: (TRUE|FALSE|UNKNOWN)\b', result.stderr)
    actual = {int(i): answer for i, answer in matches}
    print(actual)
    if result.returncode or not expected or actual != expected or len(matches) != len(expected):
        raise SystemExit(f'Expected {expected}. Inspect {log}')
    print(f'{name}: {len(actual)}/{len(expected)}')
