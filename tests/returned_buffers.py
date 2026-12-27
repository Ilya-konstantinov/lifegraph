"""Factory and callers in separate translation units. REVIEW is not a proof."""
from pathlib import Path
import tempfile
import json
import subprocess

root = Path(__file__).resolve().parents[1]
with tempfile.TemporaryDirectory() as work:
    d = Path(work)
    (d/'packet.h').write_text('''#include <memory>
#include <vector>
#include <string>
struct Reader {
    explicit Reader(char* p): bytes(p) {}
    char* bytes;
};
struct Packet {
    std::shared_ptr<Reader> view;
    std::shared_ptr<std::vector<char>> bytes;
    std::string message;
};
Packet load(bool ok);
''')
    source = '''#include "packet.h"
Packet load(bool ok) {
    if (!ok) return {{}, {}, "empty"};
    auto storage = std::make_shared<std::vector<char>>(16);
    auto stream = std::make_shared<Reader>(storage->data());
    return {stream, storage, {}};
}
'''
    client = '''#include "packet.h"
bool probe() { return load(false).message.empty(); }
void read() {
    auto packet = load(true);
    auto reader = std::move(packet.view);
}
'''
    (d/'compile_commands.json').write_text(json.dumps([
        dict(directory=work,file=f,arguments=['clang++','-std=c++17','-c',f])
        for f in ('load.cpp','read.cpp')]))

    def run(label, factory=source, user=client):
        (d/'load.cpp').write_text(factory)
        (d/'read.cpp').write_text(user)
        out=d/(label+'.json')
        proc=subprocess.run([root/'lifegraph','--project',d,'--synthesize','--json',out],
                            capture_output=True,text=True)
        assert proc.returncode==3,(proc.stdout,proc.stderr)
        index=json.loads(out.read_text())
        assert not index['errors'],index['errors']
        plan=index['architecture']
        assert plan['status']=='UNKNOWN' and not plan['problem']['groups']
        row,=plan['buffer_reviews']
        assert row['status']==('REVIEW' if label=='valid' else 'BLOCKED'),row
        return row

    row=run('valid')
    assert row['subject']=='Packet::bytes' and row['borrower']=='view'
    assert {c['kind'] for c in row['clients']}=={'local','temporary'}
    for label,extra in [('copy','auto copy = packet;'),('hold','auto more = packet.bytes;'),
                        ('capture','auto callback = [packet]{ return packet.bytes; };'),
                        ('share','auto copy = packet.view;')]:
        run(label,user=client.replace('auto reader',extra+' auto reader'))
    run('second',factory=source.replace('auto stream','auto second=storage; auto stream'))
    run('viewcopy',factory=source.replace('return {stream','auto other=stream; return {stream'))
    run('resize',factory=source.replace('return {stream','storage->resize(512); return {stream'))
    run('other',factory=source.replace('{}, {}, "empty"','{}, std::make_shared<std::vector<char>>(), "empty"'))
    run('otherfactory',factory=source+'Packet other() {return {};}')
print('Buffer review: cross-TU return, move, empty path, extra owners and escapes OK')
