"""Regression cases for constructor dependencies and staged teardown."""
from pathlib import Path
import tempfile
import subprocess
import os

os.chdir(Path(__file__).resolve().parents[1])
staged = Path("examples/staged.cpp").read_text()


def expect(source, *terms, status=1, absent=()):
    with tempfile.TemporaryDirectory() as folder:
        path = Path(folder) / "case.cpp"
        path.write_text(source)
        result = subprocess.run(["./lifegraph", path, "--root", "Engine"],
                                text=True, capture_output=True, timeout=30)
        assert result.returncode == status, (result.stderr, result.stdout)
        for t in terms:
            assert t in result.stdout, (t, result.stdout)
        for t in absent:
            assert t not in result.stdout, (t, result.stdout)


expect(staged, "[CYCLE]", "[STAGES]", "renderer->detach();", "~Scene → cleanup",
       "Then destroy: scene → renderer", absent=["[REVIEW]"])
for old, new in [
    ("void detach() noexcept { active.reset(); }", "private: void detach() noexcept { active.reset(); } public:"),
    ("void detach() noexcept", "void detach()"),
    ("active.reset();", "if (active) active.reset();"),
    ("active.reset();", "active.reset(); release();"),
    ("void detach()", "~Renderer() { if (active) release(); } void detach()"),
    ("void detach()", "virtual void detach()"),
    ("void cleanup() { backend->release(); }", "void cleanup();"),
]:
    expect(staged.replace(old, new), "[CYCLE]", absent=["[STAGES]"])

expect("""struct Device {};
struct Renderer { Renderer(Device&); };
struct Engine {
 Renderer renderer;
 Device device;
 Engine(): device{}, renderer(device) {}
};""", "initializer list", "Declaration order: device → renderer", status=0)
expect("""struct Engine {
 int a,b;
 Engine(): a(b), b(1) {}
 Engine(int): a(1), b(a) {}
};""", "[CYCLE]", absent=["[STAGES]"])
expect(staged.replace('scene->backend = renderer;', 'scene->backend = renderer; scene->backend = {};'),
       '[UNKNOWN]', absent=['[STAGES]'])
print("constructor and stage regressions passed")
combined = staged.replace("struct Engine {", """
struct Queue {
  template<class F> void submit(F) {}
  void stop() noexcept;
  void join() noexcept;
  void join_for(int) noexcept;
};
struct Engine {
  Queue queue;
  void render() { queue.submit([r=renderer] { r->release(); }); }
  void shutdown() { queue.stop(); queue.join(); }
  ~Engine() { shutdown(); }
""")
expect(combined, "[JOIN]", "[STAGES]", "renderer->detach();")
expect(combined.replace("queue.join();", "queue.join_for(5);"), "[TIMEOUT]", absent=["[STAGES]"])
print("queue + cycle regressions passed")
