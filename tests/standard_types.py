"""Standard value queries must preserve the lifetime of the receiver."""

import json
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SOURCE = r"""
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>
using Numbers = std::vector<unsigned>;
struct Data {
  std::string text;
  Numbers numbers;
  bool blank() const { return text.empty(); }
};
unsigned measure(const std::string &text) { return text.length(); }
unsigned count(const Numbers &values) { return values.size(); }
unsigned fields(const Data &data) { return data.numbers.size() + data.text.size(); }
bool local_values() {
  std::string text;
  std::vector<double> numbers{};
  return text.capacity() == numbers.max_size();
}
unsigned pass_values() {
  std::string text;
  return measure(text);
}
unsigned pass_field() {
  Data data{};
  return count(data.numbers);
}
bool factory() {
  auto owner = std::make_shared<Data>();
  return owner->text.empty();
}
struct Explicit {
  Numbers numbers;
  std::string text;
  Explicit() : numbers(), text{} {}
  ~Explicit() {}
};
unsigned explicit_members() {
  Explicit value;
  return value.numbers.size();
}
bool dead_field() {
  auto owner = std::make_shared<Data>();
  auto p = owner.get();
  owner.reset();
  return p->numbers.empty();
}
unsigned dead_local() {
  const std::string *p = nullptr;
  {
    std::string text;
    p = &text;
  }
  return p->size();
}
unsigned null_receiver() {
  std::string *p = nullptr;
  return p->length();
}
void discarded_query() {
  Numbers *p = nullptr;
  p->size();
}
std::string *missing();
unsigned receiver_effects() { return missing()->size(); }
unsigned external_count();
unsigned argument_effects() {
  Numbers values(external_count());
  return values.size();
}
struct WithEffects {
  Numbers values = Numbers(external_count());
};
bool field_effects() {
  auto data = std::make_shared<WithEffects>();
  return data->values.empty();
}
struct Fake { unsigned size(unsigned = external_count()) const; };
unsigned user_type(const Fake &x) { return x.size(); }
template<class T> struct Alloc : std::allocator<T> {};
using Custom = std::vector<int, Alloc<int>>;
unsigned allocator_query(const Custom &x) { return x.size(); }
struct Traits : std::char_traits<char> {};
using CustomString = std::basic_string<char, Traits>;
bool traits_query(const CustomString &x) { return x.empty(); }
bool pointer_vector(const std::vector<int*> &x) { return x.empty(); }
bool owner_vector(const std::vector<std::shared_ptr<int>> &x) { return x.empty(); }
void volatile_object() { volatile std::string value; }
void mutated() { Numbers v; v.push_back(1); }
const char *borrow_data(const std::string &s) { return s.data(); }
const char *borrow_c_str(const std::string &s) { return s.c_str(); }
struct Indirect { const std::string &ref; };
bool reference_field(const Indirect &x) { return x.ref.empty(); }
using View = std::string_view;
unsigned view_metadata(View v) { return v.size() + v.length() + v.empty(); }
char view_index(View v, unsigned i) { return v[i]; }
char view_forward(const View v) {
  const auto copy = v;
  return view_index(copy, 0);
}
char view_bad_index(View v) {
  int *index = nullptr;
  return v[*index];
}
char view_effect(View v) { return v[external_count()]; }
char view_from_pointer(const char *p) { return view_index(p, 0); }
char view_from_string(const std::string &s) { return view_index(s, 0); }
unsigned view_default() { View v; return v.size(); }
unsigned view_reference(const View &v) { return v.size(); }
unsigned view_pointer(View *v) { return v->size(); }
unsigned view_user_traits(std::basic_string_view<char, Traits> v) { return v.size(); }
struct Holder { View v; };
bool view_field(const Holder &h) { return h.v.empty(); }
void view_mutation(View v) { v.remove_prefix(1); }
void view_assignment(View a, View b) { a = b; }
const char *view_escape(View v) { return v.data(); }
View view_return(View v) { return v; }
using Guard = std::lock_guard<std::mutex>;
struct Protected {
  std::mutex mutex;
  void enter() { Guard guard(mutex); }
};
void local_guard() {
  std::mutex m;
  const Guard guard(m);
}
void guard_field() {
  Protected box{};
  std::lock_guard guard{box.mutex};
}
void guard_scope() {
  auto box = std::make_shared<Protected>();
  { Guard guard(box->mutex); }
  box.reset();
}
void guard_unlock_dead() {
  auto box = std::make_shared<Protected>();
  Guard guard(box->mutex);
  box.reset();
}
void guard_early_return(bool retire) {
  auto box = std::make_shared<Protected>();
  Guard guard(box->mutex);
  if (!retire) return;
  box.reset();
}
void guard_lock_dead() {
  std::mutex *m = nullptr;
  Guard guard(*m);
}
void guard_by_ref(std::mutex &m) { Guard guard(m); }
void guard_adopt(std::mutex &m) { Guard guard(m, std::adopt_lock); }
struct CustomMutex { void lock(); void unlock(); };
void guard_custom(CustomMutex &m) { std::lock_guard<CustomMutex> guard(m); }
void guard_manual(std::mutex &m) { Guard guard(m); m.unlock(); }
void guard_escape(std::mutex &m) { Guard guard(m); auto p = &guard; }
void inspect_guard(const Guard &);
void guard_pass(std::mutex &m) { Guard guard(m); inspect_guard(guard); }
std::mutex &external_mutex();
void guard_unresolved() { Guard guard(external_mutex()); }
struct ReferenceMutex { std::mutex &m; };
void guard_reference_member(ReferenceMutex &box) { Guard guard(box.m); }
"""


with tempfile.TemporaryDirectory() as tmp:
    source = Path(tmp) / "standard_types.cpp"
    output = Path(tmp) / "standard_types.json"
    source.write_text(SOURCE)
    subprocess.run(
        [ROOT / "lifegraph", "--core", source, "--json", output],
        check=True,
        capture_output=True,
    )
    report = json.loads(output.read_text())
    rows = {r["name"]: r for r in report["functions"]}
    assert rows["guard_early_return"]["status"] == "MAYBE", rows["guard_early_return"]
    for name in ("local_guard", "guard_field", "guard_scope", "guard_by_ref", "Protected::enter"):
        expected = "CONDITIONAL" if name in {"guard_by_ref", "Protected::enter"} else "LIVE"
        assert rows[name]["status"] == expected, rows[name]
        events = rows[name]["observations"]
        assert [o["live"] for o in events] == [True, True], rows[name]
        assert events[0]["object"] == events[1]["object"]
    for name, expected in (("guard_lock_dead", [False]), ("guard_unlock_dead", [True, False])):
        assert rows[name]["status"] == "INVALID", rows[name]
        assert [o["live"] for o in rows[name]["observations"]] == expected, rows[name]
    for name in ("local_values", "pass_values", "pass_field", "factory", "explicit_members"):
        assert rows[name]["status"] == "LIVE", rows[name]
    for name in ("measure", "count", "fields", "Data::blank"):
        assert rows[name]["status"] in {"LIVE", "CONDITIONAL"}, rows[name]
        assert rows[name]["observations"], rows[name]
    for name in ("view_metadata", "view_index", "view_forward"):
        assert rows[name]["status"] == "CONDITIONAL", rows[name]
    assert not rows["view_metadata"]["observations"]
    for name in ("view_index", "view_forward"):
        observations = rows[name]["observations"]
        assert len(observations) == 1 and observations[0]["live"], rows[name]
        assert "view_index" in observations[0]["path"], rows[name]
    for name in ("dead_field", "dead_local", "null_receiver", "discarded_query", "view_bad_index"):
        assert rows[name]["status"] == "INVALID", rows[name]
        assert not rows[name]["observations"][-1]["live"], rows[name]
    for name in (
        "receiver_effects",
        "argument_effects",
        "field_effects",
        "user_type",
        "allocator_query",
        "traits_query",
        "pointer_vector",
        "owner_vector",
        "volatile_object",
        "mutated",
        "borrow_data",
        "borrow_c_str",
        "reference_field",
        "view_effect",
        "view_from_pointer",
        "view_from_string",
        "view_default",
        "view_reference",
        "view_pointer",
        "view_user_traits",
        "view_field",
        "view_mutation",
        "view_assignment",
        "view_escape",
        "view_return",
        "guard_adopt",
        "guard_custom",
        "guard_manual",
        "guard_escape",
        "guard_pass",
        "guard_unresolved",
        "guard_reference_member",
    ):
        assert rows[name]["status"] == "UNKNOWN", rows[name]

print("Standard values, string views, guard lifetimes and unsupported effects OK")
