"""Dependent overloads with a colliding libclang USR across two units."""
from pathlib import Path
import tempfile
import json
import subprocess

root = Path(__file__).resolve().parents[1]
with tempfile.TemporaryDirectory() as folder:
    d = Path(folder)
    (d/'shared.h').write_text('''struct A { int a; };
struct B { int b; };
template<class T> auto get(T x) -> decltype(x.a);
template<class T> auto get(T x) -> decltype(x.b);
template<class T> auto get(T x) -> decltype(x.a) { return x.a; }
template<class T> auto get(T x) -> decltype(x.b) { return x.b; }
template<class T> int exact(T) { return 1; }
template<> inline int exact<int>(int) { return 2; }
''')
    commands = []
    for suffix in ('A', 'B'):
        name = suffix+'.cpp'
        (d/name).write_text('#include "shared.h"\nint read'+suffix+'('+suffix+
                            ' x) { return get(x) + exact(0); }\n')
        commands.append(dict(directory=folder,file=name,arguments=['clang++','-std=c++17','-c',name]))
    (d/'compile_commands.json').write_text(json.dumps(commands))
    out = d/'out.json'
    subprocess.run([root/'lifegraph','--project',d,'--json',out],check=True)
    data = json.loads(out.read_text())
    assert not data['errors'], data['errors']
    fns = data['functions']
    assert len([fn for fn in fns.values() if fn['name']=='get']) == 2
    for name, line in [('readA',5),('readB',6)]:
        caller, = (fn for fn in fns.values() if fn['name']==name)
        locations = {fns[uid]['location'] for uid,_ in caller['calls'] if uid in fns}
        assert locations == {str(d/'shared.h')+':'+str(i) for i in [line,8]}, locations
print('Templates: SFINAE overloads, repeated definitions and explicit specialization OK')
