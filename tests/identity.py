"""Compare instantiated constructor edges against addresses from a compiled C++ program."""
import itertools
import os
from pathlib import Path
import re
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
tool = root / 'lifegraph'
pattern = r'^\[BIND\] (\w+\.\w+) → (\w+) ·'

def analyze(file, cls='Engine'):
    text = subprocess.check_output([tool, file, '--root', cls], text=True, timeout=30)
    pairs = re.findall(pattern, text, re.M)
    assert len(set(pairs)) == len(pairs), text
    return set(pairs), text

with tempfile.TemporaryDirectory() as folder:
    file = Path(folder) / 'cases.cpp'
    exe = Path(folder) / 'probe'
    fields, inits, checks = [], [], []
    for i, args in enumerate(itertools.product('abc', repeat=3)):
        fields.append(f'Block f{i};')
        inits.append(f'f{i}(' + ','.join('&'+n for n in args)+')')
        for field in ('x', 'y', 'z'):
            for n in 'abc':
                checks.append(f'if(e.f{i}.{field}==&e.{n}) puts("f{i}.{field} {n}");')
    file.write_text('''#include <cstdio>
struct R {};
struct Block {
  R *x, *y, *z;
  Block(R *p, R *q, R *r): x(r),y(p),z(q) {}
};
struct Engine { R a,b,c;
''' + '\n'.join(fields)+'\nEngine():'+','.join(inits)+'{} };\nint main(){Engine e;\n'+'\n'.join(checks)+'\n}')
    subprocess.run([os.environ.get('CXX','clang++'),'-std=c++20',file,'-o',exe],check=True)
    observed = {tuple(line.split()) for line in subprocess.check_output([exe],text=True).splitlines()}
    predicted, text = analyze(file)
    assert len(observed)==81 and predicted==observed, (predicted^observed,text)
    print('runtime vs Lifegraph: 27 receivers, 81/81 field addresses')

    pre = 'struct R{}; struct H {R* p; H(R* a):p(a){} H(int,R* b):p(b){} };'
    for ctor,expected in [
        ('Engine():h(1,&b){}', {('h.p','b')}),
        ('Engine():h(&this->a){}', {('h.p','a')}),
        ('Engine():h(&a){} Engine(int):h(&b){}', set()),
        ('Engine():h(&a){} Engine(int):h(nullptr){}', set()),
        ('Engine(Engine& other):h(&other.a){}', set()),
        ('Engine(bool t):h(t?&a:&b){}', set()),
        ('Engine():h(&a){} Engine(int);', set()),
    ]:
        file.write_text(pre + 'struct Engine{R a,b; H h; '+ctor+'};')
        got, text=analyze(file)
        assert got==expected and '[REVIEW]' not in text, text

    file.write_text('''#include <memory>
struct R{};
struct H { R& v; std::shared_ptr<R> s;
 H(R& p, std::shared_ptr<R> t):v(p),s(t){} };
struct Engine { R a,b; std::shared_ptr<R> x,y; H h; Engine():h(b,x){} };''')
    got,text=analyze(file)
    assert got=={('h.v','b'),('h.s','x')} and '[REVIEW]' not in text, text
    got,text=analyze(root/'benchmarks/oracle.cpp','Rep')
    assert got=={('data.target','options'),('index.target','index_options')}, text
    assert '[WRITE] index.target' in text and '[PARTIAL]' in text, text
    print('overloads, ambiguous calls, foreign receiver, shared_ptr, reference and overwrite OK')

    file.write_text(pre + 'struct Engine{R a; H h; Engine(Engine&other):h(&other.a){} };')
    got,text=analyze(file)
    assert not got and '[UNKNOWN] h.p' in text and '  h → a ·' not in text, text
