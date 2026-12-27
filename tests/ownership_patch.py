"""Generate review diffs from a real Clang index. Requires Lean and git."""
from copy import deepcopy
import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile
from unittest.mock import patch

root = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(root / 'python'))
from lifegraph.ownership.patch import generate

code = """// Check byte offsets → UTF-8
struct Box { void pin(); void drop(); void read(); };
void branch(Box* p, bool early) {
    p->pin();
    if (early) {
        p->drop();
        return;
    }
    p->read();
    p->drop();
}
void inline_call(Box* p) {
    p->pin(); p->drop();
}
void unbraced(Box* p, bool early) {
    if (early)
        p->pin();
    if (early)
        p->drop();
}
struct Lock { Lock(int*); ~Lock(); };
struct Store { Box* current(); void inspect(Box*); };
struct Db {
    int mu;
    Store* store;
    void read() {
        Lock hold(&mu);
        Box* p = store->current();
        p->pin();
        store->inspect(p);
        p->drop();
    }
};
"""
model = dict(version=1, resources={'Box': dict(acquire='pin', release='drop', use=['read'],
              destruction='last_release', initial=0)},
             entries={name: dict(resource='Box', holds=1, effects='isolated_count_only')
                      for name in ['branch', 'inline_call', 'unbraced']},
             protected=[dict(mutex='Db::mu', guard='Lock::Lock', container='Db::store',
                             getter='Store::current', resource='Box', preserves=['Store::inspect'],
                             effects='exclusive_guard_stable_owner_count_only')])

with tempfile.TemporaryDirectory() as work:
    directory = Path(work).resolve()
    src = directory / 'main.cpp'
    src.write_bytes(code.replace('\n', '\r\n').encode())
    original = src.read_bytes()
    cfg = directory / 'contracts.json'
    cfg.write_text(json.dumps(model))
    index = directory / 'index.json'
    (directory / 'compile_commands.json').write_text(json.dumps([
        dict(directory=work, file=src.name, arguments=['clang++', '-c', src.name])]))
    subprocess.run([root/'lifegraph', '--project', directory, '--contracts', cfg,
                    '--json', index], check=True, capture_output=True, timeout=90)
    data = json.loads(index.read_text())
    report = data['ownership']
    digest = hashlib.sha256(original).hexdigest()
    assert report['source_sha256'][str(src)] == digest
    sites = {row['function']: row['location'] for row in report['results']}
    assert all(row['status'] == 'PROVED' for row in report['results']), report['results']

    def run(name, output, ok=False):
        result = subprocess.run([sys.executable, root/'python/ownership_patch.py', index,
                                 '--site', sites[name], '--out', output], cwd=directory,
                                text=True, capture_output=True, timeout=95)
        assert result.returncode == (0 if ok else 2), result
        assert 'Traceback' not in result.stderr, result.stderr

    for name, count in [('branch', 2), ('Db::read', 1)]:
        out = directory / (name + '.diff')
        run(name, out, True)
        diff = out.read_bytes()
        assert diff.startswith(b'--- a/main.cpp\n+++ b/main.cpp\n')
        assert sum(s.startswith(b'-') and s.endswith(b'p->drop();') for s in diff.splitlines()) == count, diff
        subprocess.run(['git', 'apply', '--check', out], cwd=directory, check=True)
        run(name, out)
        assert out.read_bytes() == diff and src.read_bytes() == original

    rejected = directory / 'rejected.diff'
    for name in ['inline_call', 'unbraced']:
        run(name, rejected)
        assert not rejected.exists()

    def reject(obj, name='branch'):
        try:
            generate(obj, sites[name])
        except ValueError:
            return
        raise AssertionError('unexpected patch')

    for change in ['errors', 'status', 'offset', 'release', 'trace', 'contract', 'hash', 'duplicate']:
        altered = deepcopy(data)
        a = altered['ownership']
        row = next(r for r in a['results'] if r['function'] == 'branch')
        if change == 'errors':
            altered['errors'].append('incomplete')
        elif change == 'status':
            row['status'] = 'UNKNOWN'
        elif change == 'offset':
            row['offset'] += 1
        elif change == 'release':
            row['release_sites'].pop()
        elif change == 'trace':
            row['paths'].pop()
        elif change == 'contract':
            a['model']['entries']['branch']['holds'] = 0
        elif change == 'hash':
            a['source_sha256'].clear()
        elif change == 'duplicate':
            a['results'].append(row)
        reject(altered)

    bad = deepcopy(data)
    bad['ownership']['model']['protected'][0]['preserves'].clear()
    reject(bad, 'Db::read')
    with patch('lifegraph.formal.holds.check', return_value={'status': 'UNKNOWN'}) as replay:
        reject(data)
        replay.assert_called_once()
    src.write_bytes(original + b'\n')
    run('branch', rejected)
    assert not rejected.exists()

print('ownership patch: real index, Lean replay, guarded and branched diffs, stale input OK')
