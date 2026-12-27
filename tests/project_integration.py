"""Integration with real libclang: split constructors, cross-TU calls, Lean and cache."""
import json
from pathlib import Path
import tempfile
import subprocess
import shutil
import sys

ROOT=Path(__file__).resolve().parents[1]
with tempfile.TemporaryDirectory() as work:
    d=Path(work)
    header=d/'scene.hpp'
    header.write_text('''#pragma once
#include <memory>
namespace app {
struct Device { void release(); };
struct Client {
    std::shared_ptr<Device> target;
    void finish();
    ~Client();
};
struct Engine { std::shared_ptr<Client> client; std::shared_ptr<Device> device; Engine(); };
struct Options {};
struct Holder { const Options* ptr; Holder(const Options*); };
struct Pair { Options first,second; Holder l,r; Pair(); };
}
''')
    sources={
        'init.cpp':'''#include "scene.hpp"
namespace app {
Engine::Engine() { device = std::make_shared<Device>(); client = std::make_shared<Client>();
client->target = device; }
Pair::Pair() : l(&second), r(&first) {}
Client::~Client(){finish();}
}''',
        'end.cpp':'''#include "scene.hpp"
namespace app {
void Device::release(){}
void Client::finish(){target->release();}
Holder::Holder(const Options* o) : ptr(o) {}
}''',
        'cycle.cpp':'''#include <memory>
namespace other {
struct Device;
struct Client { std::shared_ptr<Device> target; };
struct Device { std::shared_ptr<Client> subscriber; };
}'''}
    db=d/'compile_commands.json'
    def setup():
        rows=[]
        for file in sources:
            rows.append(dict(directory=str(d),file=file,arguments=['clang++','-std=c++20','-c',file]))
        db.write_text(json.dumps(rows))
    for file,body in sources.items():
        (d/file).write_text(body)
    setup()
    def check(i,hits,misses,status=0):
        out=d/f'run{i}.json'
        dot=d/f'run{i}.dot'
        p=subprocess.run([ROOT/'lifegraph','--project',d,'--json',out,'--dot',dot],cwd=d,
                         capture_output=True,text=True,timeout=90)
        assert p.returncode==status,(p.stdout,p.stderr)
        result=json.loads(out.read_text())
        stats=result['stats']
        assert (stats['hits'],stats['misses'])==(hits,misses),stats
        assert 'other::Client' in dot.read_text()
        print('project run',i,stats)
        return result
    cold=check(1,0,3)
    records={r['name']:uid for uid,r in cold['records'].items()}
    assert len(cold['cycles'])==1 and set(cold['cycles'][0])=={records['other::Device'],records['other::Client']}
    assert cold['plans'][records['app::Engine']]['order']==['client','device']
    assert {(b['field'],b['targets'][0]) for b in cold['bindings']}=={
        ('client.target','device'),('l.ptr','second'),('r.ptr','first')},cold['bindings']
    assert len(cold['reviews'])==1 and cold['reviews'][0]['destructor']['calls']==[
        'app::Client::~Client','app::Client::finish'],cold['reviews']
    warm=check(2,3,0)
    assert all(cold[k]==warm[k] for k in cold if k!='stats')
    header.write_text(header.read_text()+'\n// invalidate two TUs\n')
    check(3,1,2)
    (d/'end.cpp').write_text(sources['end.cpp'].replace('target->release();','target.reset();'))
    assert not check(4,2,1)['reviews']
    (d/'end.cpp').write_text('not a C++ source')
    partial=check(5,2,1,3)
    assert partial['errors'] and not partial['reviews']
    (d/'end.cpp').write_text(sources['end.cpp'])
    if (ROOT/'.deps/lean-4.12.0-linux/bin/lean').exists() or shutil.which('lean'):
        sources['proof.cpp']=''
        shutil.copyfile(ROOT/'examples/proof.cpp', d/'proof.cpp')
        setup()
        data=check(6,2,2)
        by_func={(p['function'],p['field']):p['status'] for p in data['proofs']}
        assert by_func['guarded','view']=='MODEL SAFE' and by_func['premature','view']=='MODEL UNSAFE',by_func
print('project integration passed')
