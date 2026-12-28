"""Automatic objects, scoped member effects and explicit lifetime calls."""

import json
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PROGRAM = r"""
#include <memory>
struct Image { int x; };
struct Holder {
  std::shared_ptr<Image> object;
  explicit Holder(std::shared_ptr<Image> arg):object(std::move(arg)){}
  Image* get() const { return object.get(); }
};
struct Manual {
  int *data;
  Manual():data(new int(0)){}
  ~Manual(){ delete data; }
  int read() const { return *data; }
};
struct Counter {int p; Counter(int arg):p(arg){} };
int use(const Image& img) { return img.x; }
int view(const std::shared_ptr<Image>& h) { return h->x; }
void simple(){Image a{}; a.x=2; use(a); auto ptr=&a; ptr->x=1;}
void stack(){auto x=std::make_shared<Image>(); Holder h(x); x.reset(); h.get()->x=2; }
void raw(){Image *ptr; {Image a{}; ptr=&a;} ptr->x=3; }
void raw2(){Image *ptr=nullptr; {Image a{}; ptr=&a;} ptr->x=3; }
void drop(){ Image *raw=nullptr; {auto x=std::make_shared<Image>(); Holder h(x); raw=h.get();} raw->x=3; }
void pass(){ auto x=std::make_shared<Image>();auto y=x; view(y); use(*x); }
void manual(){Manual m; m.read();}
void dtor(){int *p=nullptr; {Manual m; p=m.data;} *p=1;}
void count(){ Counter c(2); c.p=3;}
struct Link {std::shared_ptr<Image> child;};
void stored(){ Link l; l.child=std::make_shared<Image>(); l.child->x=3; }
void braced(){Link l{std::make_shared<Image>()};l.child->x=1;}
void scoped(){ Link l; auto x=std::make_shared<Image>(); l.child=x; auto y=x; x.reset();y->x=3; }

struct Mutator { Image *image; explicit Mutator(Image *p):image(p){} };
int use_ref(const int& a) { return a; }
void alias_ref(){ Image a{}; Image &r=a; use_ref(r.x); r.x=1; }
Image *badreturn(){ Image a{}; return &a; }
struct Observer { Image *image; Observer(Image *im):image(im){} ~Observer(){ image->x=1; } };
void observe_early(){ auto p=std::make_shared<Image>(); {Observer o(p.get());} p.reset(); }
void observe_late(){ auto p=std::make_shared<Image>(); Observer o(p.get()); p.reset(); }
"""


def check(tmp, *inputs):
    result = tmp / "report.json"
    subprocess.run(
        [ROOT / "lifegraph", "--core", *inputs, "--json", result], capture_output=True, check=True
    )
    data = json.loads(result.read_text())
    return data, {r["name"]: r for r in data["functions"]}


with tempfile.TemporaryDirectory() as tmp:
    directory = Path(tmp)
    source = directory / "objects.cpp"
    source.write_text(PROGRAM)
    data, rows = check(directory, source)
    for name in (
        "simple",
        "count",
        "braced",
        "scoped",
        "stack",
        "manual",
        "stored",
        "alias_ref",
        "observe_early",
        "pass",
    ):
        assert rows[name]["status"] == "LIVE", rows[name]
    for name in ("drop", "dtor", "raw2", "observe_late", "badreturn"):
        assert rows[name]["status"] == "INVALID", rows[name]
    assert rows["Manual::Manual"]["status"] == "UNKNOWN"
    assert rows["Holder::Holder"]["status"] == "CONDITIONAL"
    assert rows["Manual::read"]["nonnull_suffices"]
    assert rows["view"]["status"] == "CONDITIONAL"
    plan = data["plan"]
    assert any("scoped::y" in plan["labels"][s] for s in plan["borrowed"]), plan

# A header seen under two configurations cannot supply a common body.
with tempfile.TemporaryDirectory() as tmp:
    directory = Path(tmp)
    (directory / "common.hpp").write_text("""
inline void different(int *p) {
#ifdef READ
  *p = 2;
#endif
}
""")
    a, b = directory / "a.cpp", directory / "b.cpp"
    a.write_text('#define READ\n#include "common.hpp"\nvoid use(int *p){ different(p); }')
    b.write_text('#include "common.hpp"\nvoid independent(){}')
    data, rows = check(directory, a, "--with-tu", b)
    assert data["conflicting_functions"] == [rows["different"]["id"]]
    assert rows["different"]["status"] == rows["use"]["status"] == "UNKNOWN"
    assert rows["independent"]["status"] == "LIVE"
print("Automatic records, constructor/destructor calls, references and conflicting headers OK")
