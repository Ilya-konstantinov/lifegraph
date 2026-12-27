"""Cross-TU object identities, storage placement and negative owner evidence."""
import json
from pathlib import Path
import shutil
import subprocess
import tempfile

root=Path(__file__).resolve().parents[1]
with tempfile.TemporaryDirectory() as work:
    d=Path(work)
    def run(folder,label,code=0):
        out=d/(label+'.json')
        proc=subprocess.run([root/'lifegraph','--project',folder,'--synthesize','--json',out,
                             '--cert-dir',d/label],capture_output=True,text=True)
        assert proc.returncode==code,(proc.stdout,proc.stderr)
        return json.loads(out.read_text())['architecture']

    plan=run(root/'examples/infer','layouts')
    assert (plan['baseline_cost'],plan['solution']['cost'])==(4,2)
    scopes={s['function']:s for s in plan['inferred_storage']}
    seq=scopes['sequential']['objects']
    assert seq['decode']['aliases'][0]['name']=='view'
    assert {'prepare','stamp'}<=set(seq['decode']['clients'])
    assert seq['decode']['end']<seq['upload']['start']
    assert scopes['nested']['objects']['tile']['strategy']=='transfer'
    packet=scopes['transferred']['objects']['packet']
    assert packet['delegated'] and packet['freed_by']=='consume'
    assert scopes['external']['status']=='UNKNOWN' and 'publish' in scopes['external']['reason']
    assert len(plan['placement_checks'])==2
    for check in plan['placement_checks']:
        assert check['status']=='PROVED' and Path(check['certificate']).is_file()
        a,b=check['rows']
        assert a['region']==b['region']
        if check['function']=='nested':
            assert a['capacity']==16 and a['offset']!=b['offset']
        else:
            assert a['capacity']==8 and a['offset']==b['offset']

    folder=shutil.copytree(root/'examples/promotion',d/'source')
    plan=run(folder,'parent')
    owner,=plan['inferred_owners']
    assert owner['owner']=='Session' and owner['clients']==['decoder.image','display.image']
    assert (plan['baseline_cost'],plan['solution']['cost'])==(2,1)
    order=plan['solution']['order']
    assert all(order.index(e['dst'][0])<order.index(owner['node']) for e in owner['events'])
    path=folder/'promote.cpp'
    original=path.read_text()
    for i,extra in enumerate(['Image* escape() { return image.get(); }',
                              'void clear() { image.reset(); }']):
        path.write_text(original.replace('void decode()',extra+'\n    void decode()'))
        plan=run(folder,'reject'+str(i),3)
        assert plan['blocked'] and not plan['inferred_owners']
    path.write_text(original.replace('display.image = decoder.image;', 'display.image = decoder.image; decoder.image = display.image;'))
    assert run(folder,'rewrite',3)['blocked']

    folder=shutil.copytree(root/'examples/architecture',d/'getter')
    header=folder/'pipeline.hpp'
    header.write_text(header.read_text().replace('void capture()', 'Encoder* get() { return encoder.get(); } void capture()'))
    plan=run(folder,'escape')
    assert any('camera.encoder' in message and 'return' in message for message in plan['blocked'])
    assert not any(d['subject']=='media::Camera::encoder' for d in plan['decisions'])
    assert not any(d['kind']=='value' and d['subject'].endswith('::encoder') for d in plan['decisions'])

    folder=shutil.copytree(root/'examples/infer',d/'bad')
    path=folder/'pipeline.cpp'
    path.write_text(path.read_text().replace('delete decode;', 'delete decode; prepare(view);')
                    .replace('delete frame;', ''))
    plan=run(folder,'invalid',3)
    assert len(plan['blocked'])==3 and not plan['problem']['groups']
print('Automatic ownership and region inference OK')
