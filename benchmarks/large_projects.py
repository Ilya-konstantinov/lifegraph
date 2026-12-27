"""Re-run the Assimp 5.4.3 / Abseil 20240722.0 regressions on local builds."""
import argparse
import json
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('assimp', type=Path)
parser.add_argument('abseil', type=Path)
parser.add_argument('--jobs', default=4, type=int)
args = parser.parse_args()


def run(project, out, cache):
    proc = subprocess.run([root/'lifegraph', '--project', project, '--synthesize',
                           '--jobs', str(args.jobs), '--json', out, '--cache-dir', cache],
                          capture_output=True, text=True)
    if proc.returncode not in (0, 3) or not out.is_file():
        raise RuntimeError(proc.stderr or proc.stdout)
    data = json.loads(out.read_text())
    assert not data['errors'], data['errors']
    print(out.stem, data['stats'], data['architecture']['status'])
    return data


with tempfile.TemporaryDirectory() as work:
    d = Path(work)
    build = args.assimp.resolve()
    cache = build/'.lifegraph-cache'
    mixed = run(build, d/'mixed.json', cache)
    db = json.loads((build/'compile_commands.json').read_text())
    cpp = [row for row in db if Path(row['file']).suffix != '.c']
    assert len(cpp) == 228 and len(mixed['skipped']) == len(db)-len(cpp)
    if mixed['skipped']:
        assert mixed['architecture']['status']=='UNKNOWN'
    # Keep command working directories unchanged in the temporary database.
    for row in cpp:
        row['directory'] = str((build/row['directory']).resolve())
    (d/'compile_commands.json').write_text(json.dumps(cpp))
    index = run(d, d/'cpp.json', cache)
    assert not index['skipped'] and index['stats']['units']==228
    plan = index['architecture']
    row, = [r for r in plan['buffer_reviews'] if r['status']=='REVIEW'
            and r['subject']=='Assimp::BlenderImporter::StreamOrError::input']
    assert row['strategy']=='unique_ptr' and row['borrower']=='stream'
    assert row['allocation'].endswith('BlenderLoader.cpp:1324')
    assert row['borrows'][0].endswith('BlenderLoader.cpp:1331')
    assert row['returns'][0].endswith('BlenderLoader.cpp:1336')
    assert {c['kind'] for c in row['clients']} == {'temporary','local'}
    assert any(u['kind']=='move' and u['location'].endswith('BlenderLoader.cpp:142')
               for c in row['clients'] for u in c['uses'])
    assert plan['buffer_plan']['status']=='CHECKED' and row['selected']=='unique'
    ctx, = row['contexts']
    store, = ctx['stores']
    assert (store['name'],store['field'],store['kind']) == ('file','reader','construct')
    assert [s.rsplit(':',1)[1] for s in store['path']]==['155','165']
    orders={o['scope'].split('::')[-1]:o['proposed'] for o in row['orders']}
    assert orders['StreamOrError'][:2]==['input','stream']
    assert orders['InternReadFile'].index('streamOrError')<orders['InternReadFile'].index('file')
    index = run(args.abseil, d/'abseil.json', args.abseil/'.lifegraph-cache')
    assert not index['skipped'] and index['stats']['units']==155
    print('Assimp ownership review and Abseil template regression OK')
