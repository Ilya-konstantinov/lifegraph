"""Explicit contracts must change only the requested types and fields."""
import json
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
options = ['--shared-type', 'app::Handle', '--shared-field', 'app::Manual::device',
           '--shared-field', 'app::Worker::target']
with tempfile.TemporaryDirectory() as tmp:
    d = Path(tmp)
    src = d/'main.cpp'
    src.write_text((root/'examples/contracts.cpp').read_text() + '''
namespace other { template<class T> struct Handle {}; }
struct Demo {
    app::Handle<Demo> loop[2];
    other::Handle<Demo> unrelated;
};
''')
    (d/'compile_commands.json').write_text(json.dumps([
        dict(directory=tmp, file=src.name, arguments=['clang++', '-c', src.name])]))

    def scan(label, *args):
        path = d/(label+'.json')
        subprocess.run([root/'lifegraph', '--project', d, '--json', path, *args], check=True,
                       stdout=subprocess.PIPE)
        return json.loads(path.read_text())

    plain = scan('plain')
    assert plain['stats']['shared'] == 0 and not plain['cycles']
    data = scan('custom', *options)
    assert data['stats']['misses'] == 1
    assert data['stats']['shared'] == 5 and data['stats']['nested_shared'] == 1, data['stats']
    assert len(data['cycles']) == 1 and not data['proofs']
    assert sorted(b['field'] for b in data['bindings']) == ['client.target','worker.target'], data['bindings']
    assert scan('again', *options)['stats']['hits'] == 1
    assert scan('default')['stats'] == dict(plain['stats'], hits=1, misses=0)
    for cls, edge in [('Engine', 'client → device'), ('Manual', 'worker → device')]:
        out = subprocess.check_output([root/'lifegraph', src, '--root', 'app::'+cls, *options], text=True)
        assert edge in out and 'assignment' in out, out
        if cls == 'Manual':
            assert 'observer : raw/ref' in out
    src.write_text(src.read_text().replace('~Manual();', 'void change() { device = nullptr; }'))
    changed = scan('changed', *options)
    assert 'worker.target' in {x['field'] for x in changed['unknown']}, changed['unknown']
    assert 'worker.target' not in {x['field'] for x in changed['reviews']}
print('ownership contracts, nested cycles, namespace isolation and cache OK')
