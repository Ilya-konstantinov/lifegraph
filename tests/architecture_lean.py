"""Proof replay for complete group assignments and mutation checks."""
from pathlib import Path
import sys
import tempfile
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'python'))
from lifegraph.architecture.solver import solve
from lifegraph.formal.architecture import verify
from lifegraph.formal.verify import replay


def expect(m, plan, status, dest=None):
    verdict = verify(m, plan, dest)
    assert verdict['status'] == status, (plan, verdict)
    if status == 'UNKNOWN':
        assert verdict['reason']


m = dict(nodes=['u','v','w'], before=[['u','v']], groups={
    'one':[dict(id='x', cost=1, before=[['v','w']], requires=['p']),
           dict(id='y', cost=1, excludes=['p'])],
    'two':[dict(id='p', cost=2),dict(id='q', cost=2)]})
p = dict(status='OPTIMAL',cost=3,selected={'one':'x','two':'p'},order=['u','v','w'])
with tempfile.TemporaryDirectory() as work:
    dest = Path(work)/'Architecture.lean'
    expect(m,p,'PROVED',dest)
    code = dest.read_text()
    assert 'theorem plan_feasible' in code and 'native_decide' not in code
    replay(code)
    expect(m,p,'UNKNOWN',dest)
    assert dest.read_text() == code
    # Constraints that must actually fail inside Lean, even with well-formed names.
    for counterexample in [dict(p,cost=2), dict(p,order=['v','u','w']),
                           dict(p,order=['u','w','v']), dict(p,order=['u','v','w','w']),
                           dict(p,selected={'one':'x','two':'q'}),
                           dict(p,selected={'one':'y','two':'p'}),
                           dict(p,selected={'one':'p','two':'x'}),
                           dict(p,selected={'one':'x'},cost=1)]:
        other = Path(work)/'Rejected.lean'
        expect(m,counterexample,'UNKNOWN',other)
        assert not other.exists()
expect(m,dict(p,cost=True),'UNKNOWN')
expect(m,dict(p,order=['z']),'UNKNOWN')
expect(m,dict(p,status='UNKNOWN'),'UNKNOWN')
expect(dict(m,nodes=['u','v','v']),p,'UNKNOWN')
expect(dict(m,before=[['v','z']]),p,'UNKNOWN')
expect(dict(m,groups={'one':[dict(id='x',cost=0),dict(id='x',cost=0)]}),p,'UNKNOWN')
expect(dict(m,groups={'one':[dict(id='x',cost=0,requires=['z'])]}),p,'UNKNOWN')
with patch('lifegraph.formal.architecture.replay',side_effect=ValueError('Lean unavailable')):
    expect(m,p,'UNKNOWN')
for problem in [dict(nodes=[],groups={}),
                dict(nodes=['u\n#error "x"'], groups={'😄':[dict(id='v\n#error "x"',cost=0)]})]:
    expect(problem,solve(problem),'PROVED')

nodes = [str(i) for i in range(100)]
large = dict(nodes=nodes, before=list(zip(nodes,nodes[1:])), groups={
    str(i): [dict(id=f'a{i}',cost=i,before=[[nodes[i],nodes[-1]]]),
             dict(id=f'b{i}',cost=100)] for i in range(20)})
expect(large,solve(large),'PROVED')
print('architecture Lean: kernel replay, witness mutations and 100 nodes / 20 groups passed')
