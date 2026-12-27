"""Exercise the actual Clang layout adapter and distinguish cache modes."""
import json
from pathlib import Path
import tempfile
import subprocess
import shutil

root = Path(__file__).resolve().parents[1]
with tempfile.TemporaryDirectory() as work:
    d=Path(work)
    for name in ['compile_commands.json','regions.cpp']:
        shutil.copy(root/'examples/storage'/name,d/name)

    def scan(name, *args):
        path=d/(name+'.json')
        subprocess.run([root/'lifegraph','--project',d,'--json',path,*args],check=True,capture_output=True)
        return json.loads(path.read_text())
    assert 'regions' not in scan('off')
    data=scan('on','--regions')
    assert data['stats']['hits']==0
    regions={v['function']:v for v in data['regions']}
    layout=regions['build_frame']['arena']
    assert layout['offsets']['decode']==layout['offsets']['upload']
    assert layout['bytes']<layout['no_reuse_bytes']
    assert regions['notify']['arena']['offsets']=={}
    assert scan('warm','--regions')['stats']['hits']==1
    src=d/'regions.cpp'
    src.write_text(src.read_text().replace('delete decode;', 'if (decode) delete decode;'))
    assert [r['function'] for r in scan('changed','--regions')['regions']]==['notify']
print('C++ memory regions: cache isolation, reuse, escape and unsupported control flow OK')
