"""Integration cases for interprocedural queue shutdown detection."""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
example = (root / 'examples/join.cpp').read_text()
prefix = example[:example.index('    ~Engine()')]
cases = [
    ('forward', 'void close(){queue.stop(); queue.join();} ~Engine(){close();}', 'JOIN'),
    ('nested', 'void close(){this->halt(); wait();} void halt(){queue.stop();} '
     'void wait(){queue.join();} ~Engine(){this->close();}', 'JOIN'),
    ('outside', 'void close(); ~Engine(){close();} }; '
     'void Engine::close(){queue.stop(); queue.join();}', 'JOIN'),
    ('timeout', 'void wait(){queue.join_for(5);} ~Engine(){queue.stop(); wait();}', 'TIMEOUT'),
    ('unknown', 'void close(); ~Engine(){queue.stop(); close(); queue.join();}', 'UNKNOWN'),
    ('virtual', 'virtual void close(){queue.stop(); queue.join();} ~Engine(){close();}', 'UNKNOWN'),
    ('recursion', 'void close(){wait();} void wait(){close();} ~Engine(){close();}', 'UNKNOWN'),
    ('early', 'void close(){if(renderer)return; queue.stop(); queue.join();} ~Engine(){close();}', 'UNKNOWN'),
    ('other', 'Engine* p; void close(){queue.stop(); queue.join();} ~Engine(){p->close();}', 'UNKNOWN'),
    ('late', 'void again(); ~Engine(){queue.stop(); queue.join(); again();}', 'UNKNOWN'),
    ('mismatch', 'Queue another; ~Engine(){queue.stop(); another.join();}', 'UNKNOWN'),
]
with tempfile.TemporaryDirectory() as directory:
    src = Path(directory) / 'engine.cpp'
    for label, code, expected in cases:
        src.write_text(prefix + code + ('\n' if label == 'outside' else '\n};\n'))
        p = subprocess.run([root / 'lifegraph', src, '--root', 'Engine'], text=True,
                           capture_output=True, timeout=30)
        markers = [s for s in ('JOIN', 'TIMEOUT', 'UNKNOWN') if f'[{s}]' in p.stdout]
        assert p.returncode == 0 and markers == [expected], (label, p.stdout, p.stderr)
        print(label, expected, 'OK')
