"""Cross-check explicit releases without reading an expired pointer."""
from pathlib import Path
import tempfile
import subprocess
import os

root = Path(__file__).resolve().parents[1]
src = root/'examples/ownership_flow.cpp'

def flow(file, fn='unload', status=0):
    p = subprocess.run([root/'lifegraph', file, '--root', 'Scene', '--flow', fn],
                       capture_output=True, text=True, timeout=30)
    assert p.returncode == status, (p.returncode, p.stdout, p.stderr)
    return p.stdout

with tempfile.TemporaryDirectory() as directory:
    exe = Path(directory)/'check'
    subprocess.run([os.environ.get('CXX','clang++'), '-std=c++20', '-DOBSERVE',src,'-o',exe],check=True)
    observed = subprocess.check_output([exe], text=True).splitlines()
    result = flow(src)
    drops = [line for line in result.splitlines() if line.startswith('[DROP]')]
    assert '[SOLE] s.queued' in result and len(drops)==1 and 's.preview' in drops[0],result
    assert [line.split(' · ')[-1] for line in drops]==observed==['wait=false'],result
    print('shared_ptr release and weak_ptr witness agree for both branches')

    case = Path(directory)/'case.cpp'
    case.write_text(src.read_text().split('void unload')[0]+'''
    void unload(bool wait) {
        Scene s;
        s.current = std::make_shared<Texture>();
        s.preview = s.current.get();
        s.queued = std::move(s.current);
        if(wait) s.preview = nullptr;
        if(!wait) return;
        s.queued.reset();
    }
    void opaque(Scene&);
    void unknown() { Scene s; opaque(s); }
    void loop(bool flag) { Scene s; while(flag) s.current.reset(); }
    void nested() { { Scene s; } }
    ''')
    output = flow(case)
    assert '[MOVE] s.current → s.queued' in output and '[DROP]' not in output,output
    assert '[EXIT] s.current → {nullptr}' in output and '[EXIT] s.queued → {alloc#1, nullptr}' in output,output
    for name in ('unknown','loop','nested'):
        text=flow(case,name,3)
        assert '[UNKNOWN]' in text and '[EXIT]' not in text, text
    assert 'found 0' in subprocess.run([root/'lifegraph',case,'--root','Scene','--flow','missing'],
                                               capture_output=True,text=True).stderr
    print('move, correlated branches, early return and unsupported statements OK')

    case.write_text('''
    struct T { void release(); };
    struct Scene {
        T* first;
        T* second;
        void clear() {
            if (nullptr != first) {
                first->release();
                first = nullptr;
            }
        }
        void escape() {
            if (first == nullptr) return;
            second = nullptr;
            first->release();
        }
    };
    ''')
    output=flow(case,'Scene::clear')
    assert '[EXIT] this.first → {nullptr}' in output and '[HAVOC]' in output, output
    output=flow(case,'Scene::escape')
    assert '[EXIT] this.second → {?}' in output,output
    print('null refinement and opaque effects OK')
