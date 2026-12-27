from pathlib import Path
import tempfile
import subprocess
import os

os.chdir(Path(__file__).resolve().parents[1])
def check(file,*terms,status=0,extra=(),absent=()):
    p=subprocess.run(['./lifegraph',file,'--root','Engine',*extra],text=True,capture_output=True,timeout=30)
    assert p.returncode==status and all(t in p.stdout for t in terms) and not any(
        t in p.stdout for t in absent), (file,p.stdout,p.stderr)
    print(file,'OK')

with tempfile.TemporaryDirectory() as folder:
    dot=Path(folder)/'graph.dot'
    check('examples/engine.cpp','[REVIEW]','Device device;', 'assignment','device → renderer → scene',
          'scene → renderer → device',extra=['--dot',dot])
    assert '"scene" -> "renderer"' in dot.read_text()
    check('examples/engine.cpp',extra=['--dot',dot],status=2)
    check('examples/cycle.cpp','[CYCLE]','b → a → b',status=1,absent=['[REVIEW]'])
    check('examples/join.cpp','[JOIN]',absent=['[TIMEOUT]'])
    check('examples/timeout.cpp','[TIMEOUT]',absent=['[JOIN]','[REVIEW]'])
    check('examples/by_value.cpp','scene → renderer → device',absent=['[REVIEW]'])
    src=Path(folder)/'case.cpp'
    src.write_text(Path('examples/join.cpp').read_text().replace('queue.join();','if (renderer) queue.join();'))
    check(src,'[UNKNOWN]',absent=['[JOIN]'])
    engine=Path('examples/engine.cpp').read_text()
    src.write_text(engine.replace('scene->renderer = renderer;', 'scene->renderer = std::make_shared<Renderer>();'))
    check(src,'type match only',absent=['[REVIEW] scene.renderer','Device device;'])
    src.write_text(engine.replace('Engine() {','std::shared_ptr<Renderer> second; Engine() {').replace('scene->renderer = renderer;', ''))
    check(src,'[PARTIAL]','[UNKNOWN]',absent=['[REVIEW]'])
    src.write_text('struct Engine { Nonexistent bad; };')
    check(src,status=2,absent=['[REVIEW]'])
    src.write_text(engine.replace('Engine() {','void replace(){ renderer.reset(); } Engine() {'))
    check(src,'[PARTIAL]','reset',absent=['[REVIEW]'])
