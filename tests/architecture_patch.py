"""Generate one diff for independent files, fail closed for stale and interacting edits."""
import json
from pathlib import Path
import subprocess
import tempfile
import sys
import os

root=Path(__file__).resolve().parents[1]
sys.path.insert(0,str(root / 'python'))
from lifegraph.architecture.patch import generate

with tempfile.TemporaryDirectory() as work:
    d=Path(work)
    names=['alpha','beta']
    (d/'box.hpp').write_text('struct Box { void pin(); void drop(); void read(); };\n')
    for name in names:
        (d/(name+'.cpp')).write_text('''#include "box.hpp"
void '''+name+'''(Box* p) {
    p->pin();
    p->read();
    p->drop();
}
''')
    (d/'compile_commands.json').write_text(json.dumps([
        dict(directory=work,file=n+'.cpp',arguments=['clang++','-c',n+'.cpp']) for n in names]))
    config=dict(version=1,resources={'Box':dict(acquire='pin',release='drop',use=['read'],
                        initial=0,destruction='last_release')},
                entries={n:dict(resource='Box',holds=1,effects='isolated_count_only') for n in names})
    (d/'contracts.json').write_text(json.dumps(config))
    proc=subprocess.run([root/'lifegraph','--project',d,'--synthesize','--contracts','contracts.json',
                         '--review-diff','both.diff','--json','index.json'],cwd=d,text=True,capture_output=True)
    assert proc.returncode==0,(proc.stdout,proc.stderr)
    data=json.loads((d/'index.json').read_text())
    assert len(data['architecture']['hold_checks'])==2
    rows=data['ownership']['results']
    assert len(rows)==2 and len(data['architecture']['patch']['sites'])==2
    patch=(d/'both.diff').read_text()
    assert patch.count('-    p->pin();')==2 and patch.count('-    p->drop();')==2
    subprocess.run(['git','apply','--check','both.diff'],cwd=d,check=True)
    def reject(candidates):
        try:
            generate(data,candidates)
        except ValueError:
            return
        raise AssertionError('unsafe combined diff accepted')
    cwd=Path.cwd()
    try:
        os.chdir(d)
        reject([rows[0],rows[0]])
        fns={f['name']:f for f in data['functions'].values()}
        fns['alpha']['calls'].append([fns['beta']['id'],'example'])
        reject(rows)
        fns['alpha']['calls'].pop()
        (d/'beta.cpp').write_text('// changed')
        reject(rows)
    finally:
        os.chdir(cwd)
print('architecture diff: both files, independent replay, duplicates, dependencies and stale edits OK')
