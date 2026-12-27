"""Cross-TU lifetime checks on a synthetic project. The C++ is only indexed."""
import json
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
with tempfile.TemporaryDirectory() as work:
    d = Path(work)
    (d / 'item.h').write_text('''#include <memory>
struct Item { int x; };
void read(Item* p);
void opaque(Item* p);
std::shared_ptr<Item> make();
''')
    (d / 'helper.cpp').write_text('''#include "item.h"
void read(Item* p) { p->x = 1; }
std::shared_ptr<Item> make() { return std::make_shared<Item>(); }
''')
    (d / 'client.cpp').write_text('''#include "item.h"
void retained() {
    auto owner = std::make_shared<Item>();
    auto keep = owner;
    Item* alias = owner.get();
    owner.reset();
    read(alias);
}
void released() {
    auto owner = std::make_shared<Item>();
    Item* alias = owner.get();
    owner.reset();
    read(alias);
}
void conditional(bool stop) {
    auto owner = std::make_shared<Item>();
    Item* alias = owner.get();
    if (stop) { owner.reset(); }
    read(alias);
}
void distinct() {
    auto a = std::make_shared<Item>();
    auto b = std::make_shared<Item>();
    Item* left = a.get();
    Item* right = b.get();
    read(left);
    a.reset();
    read(right);
}
void choices(){
    auto a = make();
    auto b = a;
    auto c = a;
    a.reset();
    b->x=1;
    c->x=2;
}
void two_sites(){
    auto a=make(); auto b=make();
    read(a.get()); read(b.get());
}
void filtered(bool flag){
    auto a=make();
    if(flag) a.reset();
    if(a) read(a.get());
}
void external() {
    auto owner = std::make_shared<Item>();
    Item* alias = owner.get();
    opaque(alias);
    read(alias);
}
''')
    db = [dict(directory=work, file=f, arguments=['clang++', '-std=c++17', '-c', f])
          for f in ('client.cpp', 'helper.cpp')]
    (d / 'compile_commands.json').write_text(json.dumps(db))
    out = d / 'index.json'
    proc = subprocess.run([root / 'lifegraph', '--project', d, '--synthesize', '--json', out],
                          capture_output=True, text=True)
    assert proc.returncode in (0, 3) and out.is_file(), (proc.stdout, proc.stderr)
    data = json.loads(out.read_text())
    assert not data['errors'] and not data['skipped'], (data['errors'], data['skipped'])
    assert data['stats']['units'] == 2, data['stats']
    rows = data['architecture']['memory_analysis']['functions']
    by_name={r['name']:r for r in rows}
    opt=by_name['choices']['copy_plan']
    assert opt['replayed']
    assert any(r['name']=='read' and 'assumption' in r
               for r in data['architecture']['memory_analysis']['conditional'])
    assert opt['cost']==1 and len(opt['borrowed'])==1 and len(opt['kept'])==1,opt
    assert len({o['object'] for o in by_name['two_sites']['observations']})==2
    assert by_name['retained']['copy_plan']['borrowed']==[]
    assert len(by_name['conditional']['observations'])==2
    native=subprocess.run([root/'build/memory-analysis'],input=out.read_text(),
                          capture_output=True,text=True,check=True)
    assert json.loads(native.stdout)==data['architecture']['memory_analysis']
    expected = dict(choices='LIVE',two_sites='LIVE',filtered='LIVE',retained='LIVE', released='INVALID', conditional='MAYBE',
                    distinct='LIVE', external='UNKNOWN')
    for name, status in expected.items():
        matches = [row for row in rows if row['name'] == name]
        assert len(matches) == 1 and matches[0]['status'] == status, (name, status, matches)
print('Memory IR: shared copy, borrowed aliases, final reset, branch join, distinct calls and opaque effects OK')
