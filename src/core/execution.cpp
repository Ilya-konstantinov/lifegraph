#include "execution.hpp"
#include "lifegraph/core/liveness.hpp"
#include "lifegraph/graph/prune.hpp"
#include "snapshot.hpp"
#include <algorithm>
#include <stdexcept>
#include <utility>

namespace lifegraph::core::detail {
std::string site(const Function &f, const Slot &s) {
  return std::to_string(f.id.size()) + ":" + f.id + "/" + s;
}
namespace {
struct Unsupported : std::runtime_error {
  using runtime_error::runtime_error;
};
void require(bool ok, const std::string &why) {
  if (!ok)
    throw Unsupported(why);
}
bool owner(Kind k) { return k == Kind::Shared || k == Kind::Unique; }
using namespace domain;
struct Frame {
  const Function *fn;
  BlockId block;
  std::size_t next = 0;
  std::map<Slot, Value> values;

  std::size_t pathBase = 0;
  Slot destination;
  Value result;
  explicit Frame(const Function &f) : fn(&f), block(f.entry) {}
  Kind kind(const Slot &s) const { return fn->slots.at(s).kind; }
  Value read(const Slot &s) const {
    require(values.contains(s), "uninitialized slot " + s);
    return values.at(s);
  }
};
struct State {
  std::vector<Frame> stack;
  Objects manual, external;
  Fields fields;
  bool touched = false;
  std::optional<graph::Snapshot> beforeCleanup;
  std::vector<std::string> path;
  unsigned allocations = 0;
  Frame &frame() { return stack.back(); }
  bool failed = false;
};

// A single static layout slot cannot represent overlapping generations.
// Conservatively omit allocation instructions on a CFG cycle from placement.
bool cyclic(const Function &f, BlockId start) {
  auto todo = f.blocks.at(start).successors;
  std::set<BlockId> seen;
  while (!todo.empty()) {
    auto next = todo.back();
    todo.pop_back();
    if (next == start)
      return true;
    if (!seen.insert(next).second)
      continue;
    const auto &edges = f.blocks.at(next).successors;
    todo.insert(todo.end(), edges.begin(), edges.end());
  }
  return false;
}

class Engine {
  const Program &program;
  const Sites &candidates, &borrowed;
  const Policy &policy;
  Run out;
  std::string location;
  unsigned steps = 0, splits = 0, failures = 0;
  std::size_t cells = 0;
  std::vector<State> pending;
  std::map<Control, Disjunction> reached;
  std::map<const Function *, LiveSlots> liveness;
  std::map<const Function *, std::map<BlockId, BlockId>> classes;
  std::map<BlockId, bool> repeats;
  std::size_t stateCells = 0;
  std::map<std::string, std::string> names;
  std::set<std::string> coallocated;

  bool discover(State &s) {
    auto &active = s.frame();
    auto [info, first] = liveness.try_emplace(active.fn);
    if (first) {
      info->second = liveIn(*active.fn);
      const auto &ids =
          classes.emplace(active.fn, controlClasses(*active.fn)).first->second;
      for (auto [id, representative] : ids)
        out.finding.mergedBlocks += id != representative;
    }
    const auto &needed = info->second.at(active.block);
    // Keep owners until their explicit release. Suspended callers retain
    // all values. Dropping a pointer must never erase a manual allocation.
    out.finding.forgotten +=
        std::erase_if(active.values, [&](const auto &binding) {
          return active.kind(binding.first) == Kind::Raw &&
                 binding.second.kind == Kind::Raw &&
                 !active.fn->slots.at(binding.first).root &&
                 !needed.contains(binding.first);
        });

    Control control;
    Memory heap{{}, s.manual, s.external, s.fields};
    for (const auto &[_, members] : s.fields)
      stateCells += 1 + members.size();
    stateCells += s.manual.size() + s.external.size();
    for (const auto &f : s.stack) {
      stateCells += 1 + f.values.size();
      require(stateCells <= 100000, "state budget");
      control.push_back(
          {f.fn->id, classes.at(f.fn).at(f.block), f.next, f.destination});
      heap.frames.push_back({f.values, f.result});
    }
    auto &domain = reached[control];
    auto change = domain.join(std::move(heap));
    require(change != Change::Overflow, "abstract heap widened to top");
    if (change == Change::Covered) {
      ++out.finding.merged;
      return false;
    }
    out.finding.maxAlternatives =
        std::max(out.finding.maxAlternatives, domain.size());
    ++out.finding.states;
    return true;
  }
  // A fixed owner needs no constraint. Otherwise at least one of the
  // currently owning copy sites must survive the simultaneous rewrite.
  Objects live(const State &s, bool record = false) {
    Objects fixed = s.manual;
    fixed.insert(s.external.begin(), s.external.end());
    std::map<Object, Sites> optional;
    auto visit = [&](const Value &v) {
      if (v.control().empty() || (!owner(v.kind) && v.kind != Kind::Pool))
        return;
      if (v.candidate.empty())
        fixed.insert(v.control());
      else
        optional[v.control()].insert(v.candidate);
    };
    for (const auto &f : s.stack) {
      for (const auto &[_, v] : f.values)
        visit(v);
      visit(f.result);
    }
    for (const auto &[obj, sites] : optional) {
      if (record && !fixed.contains(obj))
        out.requirements.insert(sites);
      fixed.insert(obj);
    }
    if (s.fields.empty())
      return fixed;
    Objects objects = fixed;
    std::map<Object, std::vector<Object>> edges;
    for (const auto &[obj, members] : s.fields) {
      objects.insert(obj);
      for (const auto &[_, v] : members) {
        if (!owner(v.kind) || v.control().empty())
          continue;
        objects.insert(v.control());
        edges[obj].push_back(v.control());
      }
    }
    return graph::supported(std::move(objects), edges, fixed);
  }
  void checkpoint(State &s) {
    auto objects = live(s, true);
    std::erase_if(s.fields, [&](const auto &item) {
      return !objects.contains(item.first);
    });
    for (const auto &[_, members] : s.fields) {
      cells += members.size();
      if (!policy.rawFields.empty())
        for (const auto &[field, v] : members)
          if (policy.rawFields.contains(field) && !v.object.empty())
            require(objects.contains(v.object),
                    "borrowed field outlives target");
    }
    cells += objects.size() + 1;
    require(cells <= 100000, "snapshot budget exhausted");
    out.timeline.push_back({location, std::move(objects)});
  }
  void write(State &s, const Slot &dst, Value v) {
    if (dst.empty())
      return;
    if (!v.object.empty() && s.stack.size() == 1)
      out.finding.pointsTo[dst].insert(v.address());
    if (s.stack.size() == 1 && (owner(v.kind) || v.kind == Kind::Weak) &&
        !v.control().empty())
      out.finding.controls[dst].insert(v.control().label());
    s.frame().values[dst] = std::move(v);
  }
  void observe(State &s, const Object &object, const std::string &action,
               bool valid) {
    out.finding.observations.push_back(
        {location, action, object.label(), valid, s.path});
    if (!valid) {
      s.failed = true;
      if (out.finding.reason.empty())
        out.finding.reason = action + " at " + location;
    }
  }
  void apply(State &s, const Allocate &x) {
    auto k = s.frame().kind(x.dst);
    require(owner(k) || k == Kind::Raw || k == Kind::Pool,
            "allocation destination");
    const auto &f = s.frame();
    auto origin =
        location + "@" +
        site(*f.fn, std::to_string(f.block) + "." + std::to_string(f.next));
    Object id{origin, ++s.allocations};
    names[origin] = f.fn->slots.at(x.dst).name;
    if (k == Kind::Shared)
      coallocated.insert(origin);
    if (k == Kind::Raw) {
      if (s.stack.size() == 1 && x.size && x.alignment &&
          f.fn->result != Kind::Raw) {
        auto [it, first] = repeats.try_emplace(f.block);
        if (first)
          it->second = cyclic(*f.fn, f.block);
        if (!it->second) {
          id.generation = 0;
          out.finding.layouts[origin] = {x.size, x.alignment};
          for (const auto &prior : s.manual)
            if (!prior.generation && out.finding.layouts.contains(prior.site))
              out.finding.conflicts.insert(std::minmax(prior.site, origin));
        }
      }
      s.manual.insert(id);
    }
    write(s, x.dst, {id, k, {}});
  }
  void apply(State &s, const Acquire &x) {
    auto v = s.frame().read(x.src);
    require(v.kind == Kind::Shared && s.frame().kind(x.dst) == Kind::Shared,
            "non-shared acquisition");
    auto key = site(*s.frame().fn, x.dst);
    v.candidate.clear();
    if (candidates.contains(key)) {
      out.reached.insert(key);
      if (borrowed.contains(key))
        v.kind = Kind::Raw;
      else
        v.candidate = key;
    }
    write(s, x.dst, std::move(v));
  }
  void apply(State &s, const PoolOp &x) {
    auto pool = s.frame().read(x.pool);
    require(pool.kind == Kind::Pool && !pool.object.empty(), "invalid pool");
    auto &elements = s.fields[pool.object];
    s.touched = true;
    if (x.action == PoolAction::Push) {
      auto value = s.frame().read(x.value);
      require(value.kind == Kind::Shared, "invalid pool element");
      value.candidate.clear();
      elements.emplace(std::to_string(elements.size()), std::move(value));
    } else if (x.action == PoolAction::Clear)
      elements.clear();
    else {
      observe(s, pool.object, "pool element", !elements.empty());
      if (elements.empty())
        return;
      auto key = std::to_string(elements.size() - 1);
      if (x.action == PoolAction::Pop)
        elements.erase(key);
      else {
        require(s.frame().kind(x.value) == Kind::Shared,
                "invalid pool destination");
        write(s, x.value, elements.at(key));
      }
    }
  }
  void apply(State &s, const Alias &x) {
    auto ownerValue = s.frame().read(x.owner);
    auto target = s.frame().read(x.target);
    require(ownerValue.kind == Kind::Shared && target.kind == Kind::Raw &&
                s.frame().kind(x.dst) == Kind::Shared,
            "invalid alias constructor");
    write(
        s, x.dst,
        {target.object, Kind::Shared, {}, ownerValue.control(), target.member});
  }
  void apply(State &s, const Weaken &x) {
    auto v = s.frame().read(x.src);
    require((v.kind == Kind::Shared || v.kind == Kind::Weak) &&
                s.frame().kind(x.dst) == Kind::Weak,
            "invalid weak conversion");
    v.kind = Kind::Weak;
    v.candidate.clear();
    write(s, x.dst, v);
  }
  void apply(State &s, const Lock &x) {
    auto v = s.frame().read(x.src);
    require(v.kind == Kind::Weak && s.frame().kind(x.dst) == Kind::Shared,
            "invalid weak promotion");
    if (!live(s).contains(v.control()))
      v = {};
    v.kind = Kind::Shared;
    write(s, x.dst, v);
  }
  Object base(State &s, const Slot &slot) {
    auto v = s.frame().read(slot);
    require(owner(v.kind) || v.kind == Kind::Raw, "invalid field base");
    observe(s, v.object, "field access", live(s).contains(v.object));
    require(v.member.empty(), "subobject is not a record base");
    s.touched = true;
    return v.object;
  }
  bool incoming(const Object &obj) const {
    return obj.site.starts_with("argument:") || obj.site.starts_with("input:");
  }
  void apply(State &s, const FieldLoad &x) {
    out.finding.fieldsUsed.insert(x.field);
    auto obj = base(s, x.base);
    if (s.failed)
      return;
    auto k = s.frame().kind(x.dst);
    require(owner(k) || k == Kind::Weak || k == Kind::Raw,
            "unsupported field load");
    if (policy.rawFields.contains(x.field))
      require(k == Kind::Raw && !incoming(obj),
              "owner API required by field read");
    auto &fields = s.fields[obj];
    if (!fields.contains(x.field)) {
      if (incoming(obj)) {
        auto stored = x.stored == Kind::Void ? k : x.stored;
        require(k != Kind::Weak && k != Kind::Unique,
                "unknown incoming handle state");
        require(obj.site.size() + x.field.size() < 2048, "input field depth");
        require(!policy.weakFields.contains(x.field),
                "unmodeled incoming weak field");
        // Split once per (object,field). Repeated reads observe the same
        // alternative until a modeled update. No inferred aliases between
        // distinct input fields or arguments.
        Object target{"input:" + std::to_string(obj.site.size()) + ":" +
                      obj.site + "/" + x.field};
        out.finding.inputFields.insert(target.site);
        if (!policy.nonnull.contains(target.site)) {
          require(++splits <= 2048, "input field budget");
          State empty = s;
          empty.fields[obj][x.field] = {{}, stored, {}};
          empty.path.push_back(target.site + " empty");
          write(empty, x.dst, {{}, k, {}});
          checkpoint(empty);
          out.observable.push_back(out.timeline.back());
          pending.push_back(std::move(empty));
        }
        s.path.push_back(target.site + " live");
        fields[x.field] = {target, stored, {}};
        if (stored == Kind::Raw)
          s.external.insert(target);
        write(s, x.dst, {target, k, {}});
        return;
      }
      require(!s.manual.contains(obj), "unknown initial field");
      write(s, x.dst, {{}, k, {}});
      return;
    }
    auto v = fields.at(x.field);
    if (policy.weakFields.contains(x.field) && v.kind == Kind::Weak &&
        (k == Kind::Shared || k == Kind::Raw)) {
      if (!live(s).contains(v.control()))
        v = {};
      v.kind = Kind::Shared;
    }
    if (v.kind == Kind::Unique) {
      if (k == Kind::Raw)
        v.kind = Kind::Raw;
      else if (k == Kind::Unique)
        fields.at(x.field) = {{}, Kind::Unique, {}};
    }
    if (v.kind == Kind::Shared && k == Kind::Raw)
      v = {v.object, Kind::Raw, {}, std::nullopt, v.member};
    require(v.kind == k, "field load kind mismatch");
    write(s, x.dst, v);
  }
  void apply(State &s, const FieldStore &x) {
    out.finding.fieldsUsed.insert(x.field);
    auto obj = base(s, x.base);
    if (s.failed)
      return;
    require(!incoming(obj), "unknown prior field release");
    require(owner(x.kind) || x.kind == Kind::Weak || x.kind == Kind::Raw,
            "unsupported field store");
    Value v{{}, x.kind, {}};
    if (!x.src.empty())
      v = s.frame().read(x.src);
    require(v.kind == x.kind, "field store kind mismatch");
    if (x.kind == Kind::Unique && !x.src.empty())
      write(s, x.src, {{}, Kind::Unique, {}});
    v.candidate.clear();
    if (v.kind == Kind::Shared && !v.control().empty())
      out.finding.sharedStores.insert(x.field);
    if (policy.rawFields.contains(x.field) && v.kind == Kind::Shared) {
      require(!v.managed, "indirect owner identity");
      v.kind = Kind::Raw;
    }
    if (policy.weakFields.contains(x.field) && v.kind == Kind::Shared)
      v.kind = Kind::Weak;
    s.fields[obj][x.field] = std::move(v);
  }
  void apply(State &s, const Borrow &x) {
    auto v = s.frame().read(x.src);
    require(s.frame().kind(x.dst) == Kind::Raw &&
                (owner(v.kind) || v.kind == Kind::Raw),
            "invalid borrow");
    write(s, x.dst,
          {v.object,
           Kind::Raw,
           {},
           std::nullopt,
           x.member.empty() ? v.member : x.member});
  }
  void apply(State &s, const Transfer &x) {
    auto v = s.frame().read(x.src);
    require(owner(v.kind) && v.kind == s.frame().kind(x.dst) && x.dst != x.src,
            "unsupported transfer");
    write(s, x.src, {{}, v.kind, {}});
    write(s, x.dst, std::move(v));
  }
  void apply(State &s, const Release &x) {
    write(s, x.slot, {{}, s.frame().kind(x.slot), {}});
  }
  void apply(State &s, const Destroy &x) {
    auto v = s.frame().read(x.slot);
    if (v.object.empty())
      return;
    require(v.kind == Kind::Raw && v.member.empty() &&
                !s.external.contains(v.object),
            "delete of external storage");
    observe(s, v.object, "delete", s.manual.erase(v.object) != 0);
  }
  void apply(State &s, const Access &x) {
    auto v = s.frame().read(x.slot);
    require(owner(v.kind) || v.kind == Kind::Raw, "unsupported access");
    observe(s, v.object, "access", live(s).contains(v.object));
  }
  void apply(State &, const UnknownEffect &x) { throw Unsupported(x.reason); }
  void apply(State &s, const Return &x) {
    auto &f = s.frame();
    if (x.src.empty()) {
      require(f.fn->result == Kind::Scalar || f.fn->result == Kind::Void,
              "missing return value");
      return;
    }
    auto v = f.read(x.src);
    require(v.kind == f.fn->result, "return kind mismatch");
    if (v.kind == Kind::Unique)
      write(s, x.src, {{}, v.kind, {}});
    v.candidate.clear();
    f.result = v;
  }
  void apply(State &s, const Call &x) {
    require(s.stack.size() < 16, "call depth budget");
    auto it = program.functions.find(x.callee);
    require(it != program.functions.end(), "missing definition: " + x.callee);
    const auto &fn = it->second;

    require(x.args.size() == fn.params.size(), "argument count");
    Frame child(fn);
    child.destination = x.dst;
    for (std::size_t i = 0; i < x.args.size(); ++i) {
      const auto &param = fn.params[i];
      auto k = child.kind(param);
      if (k == Kind::Scalar) {
        child.values[param] = {{}, k, {}};
        continue;
      }
      require(!x.args[i].empty(), "missing handle argument");
      auto v = s.frame().read(x.args[i]);
      require(k == v.kind && k != Kind::Pool, "unsupported parameter transfer");
      if (k == Kind::Unique)
        write(s, x.args[i], {{}, k, {}});
      v.candidate.clear();
      child.values[param] = v;
    }
    child.pathBase = s.path.size();
    s.path.push_back(fn.name);
    s.stack.push_back(std::move(child));
  }
  void finish(State &s) {
    auto &frame = s.frame();
    auto v = frame.result;
    auto *fn = frame.fn;
    out.returns.push_back(v);
    if (owner(frame.fn->result) || frame.fn->result == Kind::Raw ||
        frame.fn->result == Kind::Weak)
      require(v.kind == frame.fn->result, "missing return");
    auto dst = frame.destination;
    auto pathBase = frame.pathBase;
    s.stack.pop_back();
    if (!s.stack.empty()) {
      if (!dst.empty()) {
        auto k = s.frame().kind(dst);
        require(k == v.kind || k == Kind::Scalar, "call result kind mismatch");
        write(s, dst, std::move(v));
      }
      s.path.resize(pathBase);
      checkpoint(s);
      return;
    }
    // A returned owner escapes the entry and protects its entire strong
    // closure.
    if (owner(v.kind) && !v.control().empty())
      s.external.insert(v.control());
    if (s.beforeCleanup)
      out.finding.snapshots.push_back(std::move(*s.beforeCleanup));
    if (s.touched) {
      checkpoint(s);
      for (const auto &[_, members] : s.fields)
        for (const auto &[key, val] : members)
          require(!policy.rawFields.contains(key) || val.object.empty(),
                  "borrowed field escapes entry");
      out.finding.outcomes.push_back(snapshot(*fn, {}, v, s.fields, s.manual,
                                              s.external, names, coallocated));
    }
    if (v.kind == Kind::Raw && !v.object.empty()) {
      observe(s, v.object, "return raw", live(s).contains(v.object));
      s.manual.erase(v.object);
    }
    for (const auto &obj : s.manual)
      observe(s, obj, "unreleased allocation", false);
    checkpoint(s);
  }
  void jump(State &s, BlockId dst) {
    auto &f = s.frame();

    f.block = dst;
    f.next = 0;
    s.path.push_back(f.fn->id + "#" + std::to_string(dst));
  }
  void explore(State s) {
    while (!s.stack.empty() && !s.failed) {
      require(++steps <= 8192, "instruction budget");
      auto &f = s.frame();
      if (f.next == 0 && !discover(s))
        return;
      const auto &b = f.fn->blocks.at(f.block);
      if (f.next < b.instructions.size()) {
        const auto &ins = b.instructions[f.next++];
        location = ins.location;
        if (s.stack.size() == 1) {
          const auto *r = std::get_if<Release>(&ins.op);
          if (!r || !r->automatic)
            s.beforeCleanup.reset();
          else if (!s.beforeCleanup && s.allocations) {
            auto view = snapshot(*f.fn, f.values, f.result, s.fields, s.manual,
                                 s.external, names, coallocated);
            cells += 1 + view.objects.size() + view.edges.size();
            s.beforeCleanup = std::move(view);
          }
        }
        std::visit([&](const auto &op) { apply(s, op); }, ins.op);
        checkpoint(s);
        if (!s.beforeCleanup)
          out.observable.push_back(out.timeline.back());
        continue;
      }
      location = f.fn->location;
      if (b.successors.empty()) {
        finish(s);
        continue;
      }
      require(b.successors.size() <= 2, "multiway branch");
      if (b.successors.size() == 2) {
        if (!b.condition.empty() && f.kind(b.condition) != Kind::Scalar) {
          jump(s, b.successors[f.read(b.condition).object.empty() ? 1 : 0]);
          continue;
        }
        require(++splits <= 2048, "branch budget");
        pending.push_back(s);
        jump(pending.back(), b.successors[1]);
      }
      jump(s, b.successors.front());
    }
    ++out.finding.paths;
    failures += s.failed;
  }

public:
  Engine(const Program &p, const Sites &opts, const Sites &removed,
         const Policy &changes)
      : program(p), candidates(opts), borrowed(removed), policy(changes) {}
  Run run(const Function &entry) {
    State initial;
    initial.stack.emplace_back(entry);
    initial.path.push_back(entry.name);
    bool conditional = false;
    for (const auto &param : entry.params) {
      if (initial.frame().kind(param) == Kind::Weak) {
        out.finding.reason = "unknown weak argument lifetime";
        return std::move(out);
      }
      auto k = initial.frame().kind(param);
      Object obj;
      if (k != Kind::Scalar) {
        conditional = true;
        obj.site = "argument:" + param;
        if (k == Kind::Raw)
          initial.external.insert(obj);
      }
      write(initial, param, {obj, k, {}});
    }
    pending.push_back(std::move(initial));
    try {
      while (!pending.empty()) {
        auto state = std::move(pending.back());
        pending.pop_back();
        explore(std::move(state));
      }
      require(out.finding.paths > 0, "no reachable terminal state");
      auto &r = out.finding;
      if (failures)
        r.status = failures == r.paths ? Status::Invalid : Status::Maybe;
      else if (conditional) {
        r.status = Status::Conditional;
        r.reason = "assumes distinct non-null arguments and externally live "
                   "raw pointees";
      } else
        r.status = Status::Live;
    } catch (const Unsupported &e) {
      out.finding.status = Status::Unknown;
      out.finding.reason = location + ": " + e.what();
    }
    if (!out.finding.inputFields.empty())
      out.finding.reason += ". Input fields are null or distinct live targets. "
                            "Raw inputs stay externally live.";
    return std::move(out);
  }
};
} // namespace
Run execute(const Program &p, const Function &entry, const Sites &opts,
            const Sites &removed, const Policy &changes) {
  return Engine(p, opts, removed, changes).run(entry);
}
} // namespace lifegraph::core::detail
