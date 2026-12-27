"""Integration test for the project collector, using an instrumented fake analyzer."""
from pathlib import Path
import json
import os
import sys
import tempfile
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[1]
# Keep tests/queue.py from shadowing the standard library queue module.
sys.path[:] = [p for p in sys.path if Path(p).resolve() != ROOT / "tests"]
sys.path.insert(0, str(ROOT / 'python'))
from lifegraph.compdb import command
from lifegraph.project.scan import scan

fake = """#!/usr/bin/env python3
from pathlib import Path
import json, sys, time
source = Path(sys.argv[1])
assert source.is_absolute() and sys.argv[2:7] == ['@project', '', '-x', 'c++', '-std=c++20']
assert Path.cwd() == source.parent / 'build'
assert '-DBUILD' in sys.argv and '-DSYSTEM' in sys.argv
if source.stem == 'a':
    time.sleep(0.03)
with open('calls.txt', 'a') as log:
    print(source.name, file=log)
if source.read_text() == 'bad':
    sys.exit('test failure')
if source.read_text() == 'malformed':
    print('invalid JSON')
else:
    header = Path(source.stem + '.h')
    system = Path('system.h').absolute()
    print(json.dumps(dict(includes=[str(header),str(system)],
                          content=source.read_text()+header.read_text()+system.read_text())))
"""

with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp)
    build = root / 'build'
    build.mkdir()
    analyzer = root / 'fake analyzer'
    analyzer.write_text(fake)
    analyzer.chmod(0o700)
    db = root / 'compile_commands.json'
    entries = []
    for stem in ('b', 'a'):
        source = root / (stem + '.cpp')
        source.write_text(stem)
        (build / (stem + '.h')).write_text('1')
        entries.append(dict(directory='build', file='../'+source.name,
                            arguments=['unused-compiler', '-DBUILD', '-c', '../'+source.name]))
    entries += [entries[0], dict(directory='.', file='ignore.c', command='unused')]
    db.write_text(json.dumps(entries))
    (build / 'system.h').write_text('S')

    def check(hits, misses, errors=0, extra=(), **kwargs):
        result = scan(root, analyzer, ['-DSYSTEM'], extra, command, **kwargs)
        assert (result['hits'], result['misses']) == (hits, misses), result
        assert len(result['errors']) == errors, result
        assert result['skipped'] == [str(root / 'ignore.c')], result
        sources = [u['source'] for u in result['units']]
        assert sources == sorted(set(sources)), sources
        return [u['content'] for u in result['units']]

    assert check(0, 2) == ['a1S', 'b1S']
    assert check(2, 0, jobs=1) == ['a1S', 'b1S']
    assert len((build / 'calls.txt').read_text().splitlines()) == 2
    (build / 'a.h').write_text('2')
    assert check(1, 1) == ['a2S', 'b1S']
    (build / 'system.h').write_text('T')
    assert check(0, 2) == ['a2T', 'b1T']
    check(0, 2, extra=['-DFEATURE'])
    with patch.dict(os.environ, CPATH=str(root / 'custom')):
        check(0, 2)
        check(2, 0)
    check(2, 0)
    analyzer.write_text(fake+'\n# new version\n')
    check(0, 2)
    for problem in ('bad', 'malformed'):
        (root / 'b.cpp').write_text(problem)
        assert check(1, 1, errors=1) == ['a2T']
        check(1, 1, errors=1)
    (root / 'b.cpp').write_text('v2')
    assert check(1, 1) == ['a2T', 'v21T']
    private = root / 'custom-cache'
    check(0, 2, no_cache=True, cache_dir=private)
    assert not private.exists()
    check(0, 2, cache_dir=private)
    next(private.glob('*.json')).write_text('broken cache')
    check(1, 1, cache_dir=private)
    assert not list(private.glob('.tmp-*'))
    entries.append(dict(entries[0], arguments=['unused-compiler', '-DBUILD', '-DOTHER']))
    db.write_text(json.dumps(entries))
    assert check(1, 0, errors=1) == ['a2T']
    print('scan: cache, per-TU invalidation, ordering, duplicates, failures OK')
