"""One owner decision across clients, forwarded aliases and order constraints."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile

root=Path(__file__).resolve().parents[1]
sys.path.insert(0,str(root / 'python'))
from lifegraph.formal.architecture import verify

header = '''#include <memory>
#include <vector>
struct View { explicit View(int *p) : p(p) {} int* p; };
using Handle = std::shared_ptr<View>;
struct Borrow { Handle h; };
struct Result { Handle view; std::shared_ptr<std::vector<int>> data; };
Result make();
Result constrained(Borrow&);
void keep(Borrow&, Handle);
void pass(Handle, Borrow&);
void opaque(Handle);
'''
factory = '''#include "api.h"
Result make() {
    auto owner=std::make_shared<std::vector<int>>(3);
    auto view=std::make_shared<View>(owner->data());
    return {view, owner};
}
'''
helpers = '''#include "api.h"
void keep(Borrow& box, Handle p) { box.h=p; }
void pass(Handle p, Borrow& dest) { keep(dest,std::move(p)); }
'''
users = '''#include "api.h"
void first() {
    Borrow cache;
    auto r=make();
    auto moved=std::move(r.view);
    pass(std::move(moved),cache);
}
void second() {
    auto r=make();
    Borrow cache;
    auto moved=std::move(r.view);
    keep(cache,moved);
}
'''
with tempfile.TemporaryDirectory() as work:
    d=Path(work)
    (d/'api.h').write_text(header)
    (d/'compile_commands.json').write_text(json.dumps([
        dict(directory=work,file=f,arguments=['clang++','-std=c++17','-c',f])
        for f in ('make.cpp','helpers.cpp','users.cpp')]))

    def run(label, src=users, make=factory, impl=helpers):
        for file,text in [('make.cpp',make),('helpers.cpp',impl),('users.cpp',src)]:
            (d/file).write_text(text)
        out=d/(label+'.json')
        proc=subprocess.run([root/'lifegraph','--project',d,'--synthesize','--json',out,
                             '--cert-dir',d/label],capture_output=True,text=True)
        assert proc.returncode==3,(proc.stdout,proc.stderr)
        index=json.loads(out.read_text())
        assert not index['errors'],index['errors']
        report=index['architecture']
        row,=report['buffer_reviews']
        return row,report.get('buffer_plan')

    row,plan=run('good')
    assert plan and plan['status']=='CHECKED',row
    assert (d/'good/buffers/architecture.lean').is_file()
    assert len(plan['problem']['groups'])==1 and plan['solution']['cost']==0
    ctx={c['caller']:c for c in row['contexts']}
    assert len(ctx['first']['stores'][0]['path'])==3
    assert ctx['first']['stores'][0]['field']=='h'
    assert ctx['second']['stores'][0]['target']!=ctx['first']['stores'][0]['target']
    orders={o['scope']:o for o in row['orders']}
    assert orders['first']['proposed'].index('r')<orders['first']['proposed'].index('cache')
    assert orders['second']['current']==orders['second']['proposed']
    assert orders['Result']['proposed']==['data','view']
    tampered=plan['solution']
    tampered['order'].reverse()
    assert verify(plan['problem'],tampered)['status']=='UNKNOWN'
    for label,src,impl in [
        ('opaque',users.replace('keep(cache,moved);','opaque(moved);'),helpers),
        ('alias',users.replace('keep(cache,moved);','auto another=moved;'),helpers),
        ('recursive',users,helpers.replace('keep(dest,std::move(p))','pass(std::move(p),dest)')),
        ('escape',users,helpers.replace('box.h=p;', 'auto copy=p; box.h=p;'))]:
        row,plan=run(label,src,impl=impl)
        assert row['status']=='BLOCKED' and not plan,(label,row)
    row,plan=run('constraint',users.split('void second')[0].replace('make()', 'constrained(cache)'),
                 factory.replace('make()', 'constrained(Borrow&)'))
    assert plan and plan['solution']['cost']==1 and row['selected']=='defer',row
print('Buffer lifetimes: cross-file forwarding, two clients, conflicts, escape and Lean replay OK')
