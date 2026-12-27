"""Integration and negative checks for proof mode. Requires Lean."""
from pathlib import Path
import tempfile
import subprocess
import sys

ROOT=Path(__file__).resolve().parents[1]
sys.path.insert(0,str(ROOT / 'python'))
from lifegraph.formal.verify import parse, replay

def run(file,fn,candidate,status,*options):
    r=subprocess.run([ROOT/'lifegraph',file,'--root','Scene','--flow',fn,
                      '--prove',candidate,*options],text=True,capture_output=True,timeout=100)
    assert r.returncode==status, (fn,r.returncode,r.stdout,r.stderr)
    assert {0:'[MODEL SAFE]',1:'[MODEL UNSAFE]',3:'[UNKNOWN]'}[status] in r.stdout,r
    return r.stdout

source=ROOT/'examples/proof.cpp'
with tempfile.TemporaryDirectory() as work:
    folder=Path(work)
    good,bad=folder/'Good.lean',folder/'Bad.lean'
    run(source,'guarded','view',0,'--certificate',good)
    answer=run(source,'premature','view',1,'--certificate',bad)
    assert 'transfer=1' in answer and 'clear owner' in answer,answer
    assert 'theorem witness' in bad.read_text()
    run(source,'unsupported','view',3)
    run(source,'guarded','owner',3)
    # Test the kernel independently of the trace interpreter: alter the
    # statement of a proved theorem while retaining its original proof.
    forged = good.read_text().replace('verified0 : Life.Spec 1', 'verified0 : Life.Spec 0')
    assert forged != good.read_text()
    try:
        replay(forged)
    except ValueError as exc:
        assert 'Lean' in str(exc)
    else:
        raise AssertionError('tampered certificate accepted')
    cpp=folder/'case.cpp'
    for fields,expected in [('owner,view',0),('view,owner',1)]:
        cpp.write_text('#include <memory>\nstruct R{}; struct Scene { std::shared_ptr<R> '+
            fields+'; }; void test() { Scene s; s.owner=std::make_shared<R>(); s.view=s.owner; }')
        out=run(cpp,'test','view',expected)
        if expected: assert 'scope exit' in out
    for extra in ['extern void f(); f();', 'while (flag) { s.owner.reset(); }',
                  's.view.reset(); (void)s.view->value;', 's.view=std::make_shared<R>();']:
        cpp.write_text('#include <memory>\nstruct R{int value;}; struct Scene { std::shared_ptr<R> owner,view; }; '
            'void test(bool flag) { Scene s; s.owner=std::make_shared<R>(); s.view=s.owner; '+extra+' }')
        run(cpp,'test','view',3)
    for malformed in ['slots owner view\npath x=1\nclear owner 10',
                      'slots owner view\npath -\npath -', 'slots owner view\npath -\nclear bad 0']:
        try: parse(malformed,'view')
        except ValueError: pass
        else: raise AssertionError('missing or malformed path accepted')
print('proof mode: Lean certificates, rejection, branch coverage, implicit destruction and refusal checks passed')
