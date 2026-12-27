"""End-to-end C++ extraction, contract validation and Lean certificates."""
from pathlib import Path
import tempfile
import json
import subprocess

root = Path(__file__).resolve().parents[1]
with tempfile.TemporaryDirectory() as work:
    d = Path(work)
    (d/'resource.hpp').write_text('''struct Box {
    void pin(); void drop(); void read(); void unknown();
};
void observe(Box* other);
''')
    (d/'helper.cpp').write_text('#include "resource.hpp"\nvoid observe(Box* other){ other->read(); }')
    code = '''#include "resource.hpp"
void branch(Box* p, bool early) {
    Box* q=p;
    q->pin();
    if(early){ p->drop(); return; }
    observe(q);
    q->drop();
}
void last(Box* p) { p->pin(); p->read(); p->drop(); }
void opaque(Box* p) { p->pin(); p->unknown(); p->drop(); }
void nested(Box* p) { p->pin(); p->pin(); p->read(); p->drop(); p->drop(); }
void unsupported(Box* p, Box* b) { p->pin(); b->drop(); }
struct Lock { Lock(int*); ~Lock(); };
struct Store { Box* current(); void inspect(Box*); };
struct Db {
    int mu, other;
    Store* store;
    void read() { Lock hold(&mu); Box* p=store->current(); p->pin();
        store->inspect(p); p->drop(); }
    void wrong() { Lock hold(&other); Box* p=store->current(); p->pin();
        store->inspect(p); p->drop(); }
    void side() { Lock hold(&mu); Box* p=store->current(); p->pin();
        p->unknown(); p->drop(); }
};
'''
    (d/'main.cpp').write_text(code)
    (d/'compile_commands.json').write_text(json.dumps([
        dict(directory=work,file=name,arguments=['clang++','-c',name])
        for name in ['main.cpp','helper.cpp']]))
    config = dict(version=1,resources={'Box':dict(acquire='pin',release='drop',use=['read'],
                        initial=0,destruction='last_release')},
                  entries={name:dict(resource='Box',holds=int(name!='last'),effects='isolated_count_only')
                           for name in ['branch','opaque','last','nested','unsupported']},
                  protected=[dict(mutex='Db::mu',guard='Lock::Lock',container='Db::store',
                                  getter='Store::current',resource='Box',preserves=['Store::inspect'],
                                  effects='exclusive_guard_stable_owner_count_only')])
    def run(label,expected=0):
        cfg=d/'contracts.json'
        cfg.write_text(json.dumps(config))
        output=d/(label+'.json')
        proc=subprocess.run([root/'lifegraph','--project',d,'--contracts',cfg,'--json',output,
                             '--cert-dir',d/label],capture_output=True,text=True)
        assert proc.returncode==expected,(proc.stdout,proc.stderr)
        if expected==2: return
        return json.loads(output.read_text())
    data=run('base')
    a=data['ownership']
    status={r['function']:r['status'] for r in a['results']}
    assert status=={'branch':'PROVED','last':'REFUTED','nested':'PROVED','opaque':'UNKNOWN',
                   'unsupported':'UNKNOWN','Db::read':'PROVED','Db::wrong':'UNKNOWN',
                   'Db::side':'UNKNOWN'}, a['results']
    assert a['joint'][0]['status']=='PROVED'
    b=next(r for r in a['results'] if r['function']=='branch')
    assert len(b['release_sites'])==2 and len(b['paths'])==2 and Path(b['certificate']).is_file()
    assert any('helper.cpp' in s for path in b['origins'] for s in path)
    config['resources']['Box']['release']='missing'
    partial=run('missing',3)
    assert partial['ownership']['statuses']=={'UNKNOWN':len(a['results'])}
    config['resources']['Box']['release']='pin'
    run('duplicate',2)
print('ownership: contracts, cross-file alias, multiple exits, mutex and partial index OK')
