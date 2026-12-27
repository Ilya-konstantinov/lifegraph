"""Full compile database, independent site oracle, two profiles and a negative control."""
from collections import Counter
import json
from pathlib import Path
import subprocess
import tempfile

root=Path(__file__).resolve().parents[1]
db=root/'build/public/project-leveldb'
source=root/'build/public/leveldb-1.23'
expected=Counter(tuple(row) for row in json.loads((root/'benchmarks/leveldb_sites.json').read_text()))
files={str(Path(c['file']).resolve()) for c in json.loads((db/'compile_commands.json').read_text())}
out=Path(tempfile.mkdtemp(prefix='ownership-',dir=root/'build'))
print(out,flush=True)


def run(label,profile):
    index=out/(label+'.json')
    cert=out/label
    subprocess.run([root/'lifegraph','--project',db,'--contracts',profile,'--jobs','3',
                    '--cert-dir',cert,'--json',index],check=True,stdout=(out/(label+'.log')).open('w'))
    data=json.loads(index.read_text())
    assert files==set(data['sources']) and not data['errors'] and not data['skipped']
    a=data['ownership']
    actual=Counter()
    for e in a['sites']:
        path,line=e['location'].rsplit(':',1)
        actual[str(Path(path).relative_to(source)),int(line),e['resource'].split('::')[-1],
               e['callee'].split('::')[-1]]+=1
    assert actual==expected,(expected-actual,actual-expected)
    assert a['totals']==dict(acquire=17,release=19)
    assert len(a['results'])==17
    assert any(cb['callback'].endswith('::CleanupIteratorState') for cb in a['callbacks'])
    assert all(r.get('callback_releases') for r in a['results'] if r['function'].endswith('::NewInternalIterator'))
    links = [(int(r['location'].split(':')[-1]), int(t['release'].split(':')[-1]))
             for r in a['results'] for t in r.get('payload_links',[])]
    assert links==[(1086,1068),(1089,1069),(1094,1070)],links
    print(label,data['stats'],a['statuses'],flush=True)
    return a


basic=run('base',root/'benchmarks/leveldb-1.23.json')
assert basic['statuses']=={'UNKNOWN':17}
profile=root/'benchmarks/leveldb-protected.json'
strong=run('protected',profile)
assert strong['statuses']=={'UNKNOWN':16,'PROVED':1}
proof=next(r for r in strong['results'] if r['status']=='PROVED')
assert proof['location'].endswith('db_impl.cc:1453') and proof['release_sites'][0]['location'].endswith('db_impl.cc:1464')
assert Path(proof['certificate']).is_file()
changed=json.loads(profile.read_text())
changed['protected'][0]['preserves'].remove('leveldb::VersionSet::ApproximateOffsetOf')
negative=out/'missing-effect.json'
negative.write_text(json.dumps(changed))
assert run('negative',negative)['statuses']=={'UNKNOWN':17}
assert run('warm',root/'benchmarks/leveldb-1.23.json')==basic
print('All 36 source positions and types match, guard ablation and repeatability passed')
