"""One plan across declarations, anchored constraints and closed worker launches."""
from pathlib import Path
import json
import subprocess
import tempfile
import sys

root=Path(__file__).resolve().parents[1]
sys.path.insert(0,str(root / 'python'))
from lifegraph.architecture.synthesis import synthesize
from lifegraph.architecture.solver import solve

with tempfile.TemporaryDirectory() as work:
    d=Path(work)
    def run(folder,label,*args):
        path=d/(label+'.json')
        proc=subprocess.run([root/'lifegraph','--project',root/'examples'/folder,'--synthesize',
                             '--json',path,'--cert-dir',d/label,*args],text=True,capture_output=True)
        assert not proc.returncode,(proc.stdout,proc.stderr)
        assert (d/label/'architecture.lean').is_file()
        return json.loads(path.read_text())
    data=run('architecture','fields')
    plan=data['architecture']
    assert (plan['baseline_cost'],plan['solution']['cost'])==(7,3)
    assert plan['status']=='CHECKED' and len(plan['evidence'])==6
    choices={i['subject']:i['kind'] for i in plan['decisions']}
    assert choices['media::Encoder::sink']=='retain'
    assert all(choices['media::'+cls+'::encoder']=='borrow' for cls in ('Camera','Preview'))
    assert all(choices['media::'+cls+'::encoder']=='value' for cls in ('Recording','Monitoring'))
    assert synthesize(data,budget=0)['status']=='UNKNOWN'
    assert synthesize(dict(data,skipped=['other.cc']))['status']=='UNKNOWN'
    assert synthesize(dict(data,errors=['partial']))['status']=='UNKNOWN'
    anchored=run('architecture','anchored','--architecture-policy',root/'examples/architecture/anchors.json')
    a=anchored['architecture']
    assert a['solution']['cost']==11
    # Encoder is retained by Camera or borrowed from a longer-lived root slot.
    # In neither case can Camera act as guarantor for Encoder's scratch.
    problem=a['problem']
    problem['groups']['policy:resource:scratch']=problem['groups']['policy:resource:scratch'][1:]
    assert solve(problem)['status']=='INFEASIBLE'
    threads=run('threads','threads','--contracts',root/'examples/threads/contracts.json')['architecture']
    assert len(threads['launch_checks'])==1 and threads['launch_checks'][0]['launch']=='together'
    assert threads['solution']['cost']==1
print('global project: shared declarations, conditional destruction, policy conflict, threads and limits OK')
