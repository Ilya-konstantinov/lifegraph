"""Read C++ launch sites from a different TU. No schedules in the inputs."""
import json
from pathlib import Path
import tempfile
import subprocess
import shutil

root = Path(__file__).resolve().parents[1]
example = root/'examples/threads'
with tempfile.TemporaryDirectory() as tmp:
    d = Path(tmp)
    for p in example.iterdir():
        if p.is_file():
            shutil.copyfile(p,d/p.name)
    def run(label):
        out=d/(label+'.json')
        subprocess.run([root/'lifegraph','--project',d,'--contracts',d/'contracts.json',
                        '--json',out,'--cert-dir',d/label],check=True,capture_output=True)
        a=json.loads(out.read_text())['ownership']
        return {r['launch']:r for r in a['launches']}
    a=run('initial')
    ok,bad=a['together'],a['interrupted']
    assert ok['status']=='PROVED' and ok['checks'][0]['schedules']==2, ok
    assert bad['status']=='REFUTED' and bad['checks'][0]['schedules']==6, bad
    witness=bad['checks'][0]['witness']
    assert witness['event']=='t1: replace State::current'
    assert witness['locations'][witness['event_index']].endswith('workers.cpp:25')
    assert Path(ok['checks'][0]['certificate']).is_file()
    src=d/'workers.cpp'
    cfg=d/'contracts.json'
    contract=json.loads(cfg.read_text())
    contract['concurrency']['mutexes']={'Gate':{'lock':'enter','unlock':'leave'}}
    cfg.write_text(json.dumps(contract))
    initial=src.read_text()
    h=d/'state.hpp'
    text=h.read_text()
    h.write_text(text.replace('struct State {','struct Gate { void enter(); void leave(); };\nstruct State {').replace('std::mutex gate;', 'Gate gate;'))
    src.write_text(initial.replace('.lock()', '.enter()').replace('.unlock()', '.leave()'))
    custom=run('custom')
    assert [custom[x]['status'] for x in ('together','interrupted')]==['PROVED','REFUTED']
    h.write_text(text)
    cfg.write_text((example/'contracts.json').read_text())
    src.write_text(initial)
    original=src.read_text()
    header=d/'state.hpp'
    header.write_text(header.read_text().replace('std::mutex gate;', 'std::mutex gate, other;'))
    left,writer=original.split('void writer(')
    src.write_text(left+'void writer('+writer.replace('gate','other'))
    assert all(r['status']=='UNKNOWN' for r in run('other').values())
    src.write_text(original.replace('p->pin();','if (p) p->pin();'))
    assert all(r['status']=='UNKNOWN' for r in run('branch').values())
    launcher=d/'launch.cpp'
    launcher.write_text(launcher.read_text().replace('b.join();','b.detach();'))
    assert all(r['status']=='UNKNOWN' for r in run('detach').values())
print('C++ launch extraction: two TUs, matching locks, witness, different mutex, branch and detach passed')
