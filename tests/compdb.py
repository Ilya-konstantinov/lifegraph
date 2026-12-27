"""Integration tests for the compilation database launcher."""
import json
from pathlib import Path
import sys
import shlex
import subprocess
import tempfile

tool = Path(__file__).resolve().parents[1] / 'lifegraph'
sys.path.insert(0, str(tool.parent / 'python'))
from lifegraph.compdb import parse_flags
with tempfile.TemporaryDirectory() as folder:
    root = Path(folder)
    build = root / 'build dir'
    build.mkdir()
    inc = build / 'include dir'
    inc.mkdir()
    (inc / 'config.hpp').write_text('struct Engine { int device; };')
    source = root / 'my file.cpp'
    source.write_text('''#include <config.hpp>
#if VERSION != 3 || __cplusplus != 201703L
#error unexpected build configuration
#endif
''')
    db = build / 'compile_commands.json'
    rel = '../' + source.name
    words = ['not-a-real-compiler', '-MD', '-MF', 'out.d', '-g', '-Wall', '-std=c++17',
             '-I', inc.name, '-DVERSION=3', '-o', 'out.o', '-c', rel]
    entry = dict(directory=str(build), file=rel, arguments=words)

    # Preserve the exact build flags even on test hosts without an x86 target.
    flags = ['-fvisibility=hidden', '-fno-strict-aliasing', '-maes', '-msse4.1']
    assert parse_flags(['clang++', *flags, '-c', rel], build, source) == flags

    def check(entries, *options, status=0):
        db.write_text(json.dumps(entries))
        p = subprocess.run([tool, source.name, '--root', 'Engine', *options], cwd=root,
                           capture_output=True, text=True, timeout=30)
        assert p.returncode == status, (p.returncode, p.stdout, p.stderr)
        assert 'Traceback' not in p.stderr, p.stderr
        if not status:
            assert 'device' in p.stdout, p.stdout
        assert not (build / 'out.o').exists() and not (build / 'out.d').exists()

    check([entry], '-p', build, '--dot', 'graph.dot')
    assert (root / 'graph.dot').exists()
    check([dict(directory='.', file=rel, command=shlex.join(words))], '--compdb', db)
    check([entry], '-p', db, '--', '-std=c++20', status=2)
    check([], '-p', db, status=2)
    check([entry, entry], '-p', db, status=2)
    for bad in [['-Xclang', '-load'], ['@args'], ['-I'], ['-fplugin=test'], ['-include', '-bad'],
                ['-msse4x1'], ['-maes-extra'], ['-fvisibility=invalid'], ['-fno-strict-aliasing=1']]:
        check([dict(entry, arguments=words+bad)], '-p', db, status=2)
    check([dict(directory='.', file=rel, command='touch unexpected')], '-p', db, status=2)
    assert not (build / 'unexpected').exists()
    db.write_text('{')
    p = subprocess.run([tool, source, '--root', 'Engine', '-p', db], capture_output=True)
    assert p.returncode == 2 and b'Traceback' not in p.stderr
    print('compdb: arguments, command, paths, flags, rejection cases OK')
