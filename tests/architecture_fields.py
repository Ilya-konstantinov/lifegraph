"""One declaration choice across roots. Keep independent constructor constraints."""
from pathlib import Path
import sys
import json
import tempfile
import subprocess

root = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(root / 'python'))
from lifegraph.architecture.fields import generate
from lifegraph.architecture.solver import solve

with tempfile.TemporaryDirectory() as work:
    d = Path(work)
    code = '''#include <memory>
struct Device {};
struct Client { std::shared_ptr<Device> target; };
struct A { std::shared_ptr<Device> dev; std::shared_ptr<Client> client;
  A() { client = std::make_shared<Client>(); dev = std::make_shared<Device>();
        client->target = dev; } };
struct B { std::shared_ptr<Client> source; std::shared_ptr<Device> dst;
  B() { source = std::make_shared<Client>(); dst = std::make_shared<Device>();
        source->target = dst; } };
'''
    (d/'main.cpp').write_text(code)
    (d/'compile_commands.json').write_text(json.dumps([
        dict(directory=work,file='main.cpp',arguments=['clang++','-c','main.cpp'])]))
    subprocess.run([root/'lifegraph','--project',d,'--json',d/'index.json'],
                   check=True, capture_output=True)
    data = json.loads((d/'index.json').read_text())
    model = generate(data)
    assert not model['before'] and len(model['evidence']) == 2, model
    assert len(model['groups']) == 3, model
    group = model['evidence'][0]['group']
    keep, borrow = model['groups'][group]
    assert len(borrow['before']) == 2
    assert all(v[1]['requires'] == [borrow['id']] for k,v in model['groups'].items() if k != group)
    solution = solve(model)
    assert solution['cost'] == 0, solution
    a,b = model['evidence']
    data['plans'][a['root']]['constraints'].append([a['receiver_name'],a['owner_name'],'source.cpp:10'])
    data['plans'][b['root']]['constraints'].append([b['owner_name'],b['receiver_name'],'source.cpp:20'])
    model = generate(data)
    assert [a['receiver'],a['owner']] in model['before']
    solution = solve(model)
    assert solution['selected'][group] == keep['id'] and solution['cost']==3, solution
    data['unknown'].append(data['bindings'].pop())
    model = generate(data)
    assert not model['groups'] and model['blocked']
    data['bindings'].extend(data['unknown'])
    data['unknown'] = []
    data['errors'].append('missing TU')
    assert not generate(data)['groups']
print('Field synthesis: shared declarations, constructor constraints, value requirements and conflicts OK')
