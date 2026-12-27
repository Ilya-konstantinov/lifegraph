"""Run both address oracles and compare their raw diagnostics with Lifegraph."""
from pathlib import Path
import re
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
SOURCE = 'benchmarks/oracle.cpp'
DIAGNOSTIC = re.compile(r'oracle\.cpp:(\d+):\d+: warning: (TRUE|FALSE|UNKNOWN)\b')
EVAL = re.compile(r'\[EVAL\]\s+(TRUE|FALSE|UNKNOWN)\s+·\s+'
                  rf'(?:{re.escape(str(ROOT))}/)?{re.escape(SOURCE)}:(\d+)')


def parse_flow(output):
    answers = {}
    for line in output.splitlines():
        if '[EVAL]' not in line:
            continue
        match = EVAL.fullmatch(line.strip())
        if not match:
            raise SystemExit(f'Malformed evaluation: {line}')
        answer, number = match.groups()
        number = int(number)
        if number in answers:
            raise SystemExit(f'Duplicate evaluation at {SOURCE}:{number}')
        answers[number] = answer
    return answers


def main():
    # oracle.py checks for duplicate and missing answers against the source comments.
    subprocess.run([sys.executable, 'benchmarks/oracle.py'], cwd=ROOT, check=True)
    oracles = []
    for name in ('clang', 'gcc'):
        raw = (ROOT / f'build/oracle-{name}.log').read_text()
        oracles.append({int(n): v for n, v in DIAGNOSTIC.findall(raw)})
    clang, gcc = oracles
    if len(clang) != 7 or clang != gcc:
        raise SystemExit(f'Expected seven matching oracle answers: {clang=} {gcc=}')

    cmd = ['./lifegraph', SOURCE, '--root', 'Rep', '--flow', 'probe']
    result = subprocess.run(cmd, cwd=ROOT, stdout=subprocess.PIPE, text=True)
    log = ROOT / 'build/oracle-lifegraph.log'
    log.write_text(result.stdout)
    if result.returncode:
        raise SystemExit(f'Lifegraph exited with {result.returncode}. Inspect {log}')
    flow = parse_flow(result.stdout)
    print('Line  Clang    GCC      Lifegraph')
    for n in sorted(clang.keys() | flow.keys()):
        print(f'{n:4}  {clang.get(n, "-"):7}  {gcc.get(n, "-"):7}  {flow.get(n, "-")}')
    if flow != clang:
        raise SystemExit(f'Address evaluations differ. Inspect {log}')
    print('Lifegraph, Clang and GCC agree on 7/7 address queries.')


if __name__ == '__main__':
    main()
