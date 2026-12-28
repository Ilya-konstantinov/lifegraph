#include "execution.hpp"
#include "finalization.hpp"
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
  Object finalizing;
  Predicates predicates;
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
  bool finalCleanup = false;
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

// Identify the suffix whose only remaining effects are automatic releases.
// An inner scope followed by user code is still observable. Follow only
// unbranched paths to an exit, never cross a control-flow cycle.
std::map<BlockId, std::size_t> cleanupSuffix(const Function &f) {
  std::map<BlockId, std::vector<BlockId>> predecessors;
  std::vector<BlockId> todo;
  for (const auto &[id, block] : f.blocks) {
    if (block.successors.empty())
      todo.push_back(id);
    else if (block.successors.size() == 1)
      predecessors[block.successors.front()].push_back(id);
  }
  std::map<BlockId, std::size_t> suffix;
  while (!todo.empty()) {
    auto id = todo.back();
    todo.pop_back();
    auto &code = f.blocks.at(id).instructions;
    auto first = code.size();
    while (first) {
      auto *release = std::get_if<Release>(&code[first - 1].op);
      if (!release || !release->automatic)
        break;
      --first;
    }
    suffix.emplace(id, first);
    if (!first)
      for (auto pred : predecessors[id])
        todo.push_back(pred);
  }
  return suffix;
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
  std::map<BlockId, std::size_t> finalReleases;
  std::size_t stateCells = 0;
  std::map<std::string, std::string> names;
  std::set<std::string> coallocated, arrays, initialized;
  std::map<std::string, std::string> finalizers;
  std::map<std::string, Function> memberCleanups;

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

    std::erase_if(active.predicates, [&](const auto &binding) {
      return !needed.contains(binding.first);
    });

    Control control;
    Memory heap{{}, s.manual, s.external, s.fields};
    for (const auto &[_, members] : s.fields)
      stateCells += 1 + members.size();
    stateCells += s.manual.size() + s.external.size();
    for (const auto &f : s.stack) {
      stateCells += 1 + f.values.size() + f.predicates.size();
      require(stateCells <= 100000, "state budget");
      control.push_back(
          {f.fn->id, classes.at(f.fn).at(f.block), f.next, f.destination});
      heap.frames.push_back({f.values, f.result, f.finalizing, f.predicates});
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
      if (v.control().empty() ||
          (!owner(v.kind) && v.kind != Kind::Pool && v.kind != Kind::Local))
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
      if (!f.finalizing.empty())
        fixed.insert(f.finalizing);
    }
    Objects owners = fixed;
    for (const auto &[obj, _] : optional)
      owners.insert(obj);
    Objects objects = owners;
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
    auto alive = edges.empty()
                     ? std::move(owners)
                     : graph::supported(std::move(objects), edges, owners);
    if (record && !optional.empty()) {
      // A live predecessor supplies a fixed reference for this checkpoint.
      // Requiring coverage of the remaining vertices makes the original
      // live set a post-fixed point after the simultaneous replacements.
      for (const auto &[source, targets] : edges)
        if (alive.contains(source))
          fixed.insert(targets.begin(), targets.end());
      for (const auto &[obj, sites] : optional)
        if (!fixed.contains(obj))
          out.requirements.insert(sites);
    }
    return alive;
  }
  bool promotable(const State &s, const Object &object) {
    for (const auto &frame : s.stack)
      if (!object.empty() && frame.finalizing == object)
        return false;
    return live(s).contains(object);
  }

  void finalize(State &s, const Object &object) {
    require(!s.stack.empty() && s.stack.size() < 16,
            "destructor call depth budget");
    const Function *target = nullptr;
    if (auto d = finalizers.find(object.site); d != finalizers.end()) {
      auto it = program.functions.find(d->second);
      require(it != program.functions.end() &&
                  !program.conflicts.contains(d->second),
              "missing or conflicting destructor: " + d->second);
      target = &it->second;
    } else {
      auto it = memberCleanups.find(object.site);
      require(it != memberCleanups.end(), "missing member release order");
      target = &it->second;
    }
    const auto &fn = *target;
    const auto &id = fn.id;
    require(fn.destroying && fn.params.size() == 1 &&
                fn.slots.at(fn.params.front()).kind == Kind::Raw,
            "unsupported destructor signature");
    Frame child(fn);
    child.finalizing = object;
    child.values[fn.params.front()] = {object, Kind::Raw, {}};
    child.pathBase = s.path.size();
    out.paths.push_back("finalize " + id + " " + object.label());
    s.path.push_back(fn.name);
    s.stack.push_back(std::move(child));
  }

  void checkpoint(State &s) {
    auto objects = live(s, true);
    if (!finalizers.empty()) {
      auto todo = pendingFinalizers(s.fields, objects, finalizers);
      // A bulk operation without a known order cannot select between
      // independent destructors that could observe one another.
      require(todo.size() <= 1, "ambiguous destructor order");
      if (!todo.empty()) {
        finalize(s, *todo.begin());
        objects = live(s, true);
      }
    }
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
    require(owner(k) || k == Kind::Raw || k == Kind::Pool || k == Kind::Local,
            "allocation destination");
    const auto &f = s.frame();
    auto origin =
        location + "@" +
        site(*f.fn, std::to_string(f.block) + "." + std::to_string(f.next));
    Object id{origin, ++s.allocations};
    names[origin] = f.fn->slots.at(x.dst).name;
    if (k == Kind::Shared && !x.separate)
      coallocated.insert(origin);
    if (x.array)
      arrays.insert(origin);
    if (x.initialized)
      initialized.insert(origin);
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
    if (!x.memberOrder.empty() && !memberCleanups.contains(origin))
      memberCleanups.emplace(origin, memberCleanup(origin, x.memberOrder));
    if (!x.finalizer.empty()) {
      require(owner(k) && !x.array, "unsupported allocation finalizer");
      finalizers[origin] = x.finalizer;
      s.fields.try_emplace(id);
    }
    write(s, x.dst, {id, k, {}});
  }
  void load(State &s, const Slot &dst, Value v) {
    if (v.kind == Kind::Shared) {
      auto key = site(*s.frame().fn, dst);
      v.candidate.clear();
      if (candidates.contains(key)) {
        out.reached.insert(key);
        if (borrowed.contains(key))
          v = {v.object, Kind::Raw, {}, std::nullopt, v.member};
        else
          v.candidate = key;
      }
    }
    write(s, dst, std::move(v));
  }

  void apply(State &s, const Acquire &x) {
    auto v = s.frame().read(x.src);
    require(v.kind == Kind::Shared && s.frame().kind(x.dst) == Kind::Shared,
            "non-shared acquisition");
    load(s, x.dst, std::move(v));
  }
  void apply(State &s, const PoolOp &x) {
    auto pool = s.frame().read(x.pool);
    require(pool.kind == Kind::Pool && !pool.object.empty(), "invalid pool");
    auto &elements = s.fields[pool.object];
    s.touched = true;
    if (x.action == PoolAction::Clear) {
      elements.clear();
      return;
    }
    const bool push = x.action == PoolAction::Push;
    const bool indexed =
        x.action == PoolAction::At || x.action == PoolAction::Replace;
    if (!push) {
      bool ok = indexed ? x.index < elements.size() : !elements.empty();
      observe(s, pool.object, "pool element", ok);
      if (!ok)
        return;
    }
    auto index =
        push ? elements.size() : (indexed ? x.index : elements.size() - 1);
    auto key = std::to_string(index);
    if (push || x.replaces()) {
      Value value{{}, Kind::Shared, {}};
      if (!x.value.empty())
        value = s.frame().read(x.value);
      require(value.kind == Kind::Shared, "invalid pool element");
      value.candidate.clear();
      if (x.move) {
        out.consumed.push_back(value);
        write(s, x.value, {{}, Kind::Shared, {}});
      }
      elements[key] = std::move(value);
    } else if (x.action == PoolAction::Pop)
      elements.erase(key);
    else {
      auto k = s.frame().kind(x.value);
      require(k == Kind::Shared || k == Kind::Raw, "invalid pool destination");
      auto v = elements.at(key);
      if (k == Kind::Raw)
        v = {v.object, Kind::Raw, {}, std::nullopt, v.member};
      load(s, x.value, std::move(v));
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
    if (!promotable(s, v.control()))
      v = {};
    v.kind = Kind::Shared;
    write(s, x.dst, v);
  }
  Object base(State &s, const Slot &slot) {
    auto v = s.frame().read(slot);
    require(owner(v.kind) || v.kind == Kind::Raw || v.kind == Kind::Local,
            "invalid field base");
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
          load(empty, x.dst, {{}, k, {}});
          checkpoint(empty);
          out.observable.push_back(out.timeline.back());
          out.paths.push_back(empty.path.back());
          pending.push_back(std::move(empty));
        }
        s.path.push_back(target.site + " live");
        out.paths.push_back(s.path.back());
        fields[x.field] = {target, stored, {}};
        if (x.move)
          fields[x.field] = {{}, stored, {}};
        if (stored == Kind::Raw)
          s.external.insert(target);
        load(s, x.dst, {target, k, {}});
        return;
      }
      require(!s.manual.contains(obj) || initialized.contains(obj.site),
              "unknown initial field");
      if (x.stored == Kind::Raw)
        for (const auto &frame : s.stack)
          if (frame.fn->constructing)
            require(!frame.values.contains(frame.fn->params.front()) ||
                        frame.values.at(frame.fn->params.front()).object != obj,
                    "raw member before initialization");
      load(s, x.dst, {{}, k, {}});
      return;
    }
    auto v = fields.at(x.field);
    if (policy.weakFields.contains(x.field) && v.kind == Kind::Weak &&
        (k == Kind::Shared || k == Kind::Raw)) {
      if (!promotable(s, v.control()))
        v = {};
      v.kind = Kind::Shared;
    }
    if (x.move || k == Kind::Unique)
      out.consumed.push_back(v);
    if (x.move && k == Kind::Shared) {
      require(v.kind == Kind::Shared && !policy.weakFields.contains(x.field),
              "moving a shared field requires ownership");
      fields.at(x.field) = {{}, Kind::Shared, {}};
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
    load(s, x.dst, v);
  }
  FieldStore releaseStep(const Frame &f, const FieldStore &step) {
    const auto &code = f.fn->blocks.at(f.block).instructions;
    const auto pos = f.next - 1;
    auto first = pos;
    auto member = [&](std::size_t i) {
      auto *field = std::get_if<FieldStore>(&code[i].op);
      return field && field->cleanup && field->base == step.base;
    };
    while (first && member(first - 1))
      --first;
    MemberOrder sequence;
    for (auto i = first; i < code.size() && member(i); ++i) {
      const auto &op = std::get<FieldStore>(code[i].op);
      sequence.emplace_back(op.field, op.kind);
    }
    if (sequence.size() < 2)
      return step;
    out.finding.releaseOrders.insert(sequence);
    auto it = policy.releaseOrders.find(sequence);
    if (it == policy.releaseOrders.end())
      return step;
    require(std::is_permutation(sequence.begin(), sequence.end(),
                                it->second.begin(), it->second.end()),
            "invalid release permutation");
    auto [field, kind] = it->second[pos - first];
    return {step.base, field, {}, kind, false, true};
  }
  void apply(State &s, const FieldStore &input) {
    auto x = input.cleanup ? releaseStep(s.frame(), input) : input;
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
    if ((x.kind == Kind::Unique || x.move) && !x.src.empty())
      write(s, x.src, {{}, x.kind, {}});
    v.candidate.clear();
    if (x.move || x.kind == Kind::Unique)
      out.consumed.push_back(v);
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
                (owner(v.kind) || v.kind == Kind::Raw || v.kind == Kind::Local),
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
    out.consumed.push_back(v);
    write(s, x.src, {{}, v.kind, {}});
    write(s, x.dst, std::move(v));
  }
  void apply(State &s, const Release &x) {
    if (x.uninitialized)
      s.frame().values.erase(x.slot);
    else
      write(s, x.slot, {{}, s.frame().kind(x.slot), {}});
  }
  void apply(State &s, const Destroy &x) {
    auto v = s.frame().read(x.slot);
    if (v.object.empty())
      return;
    require(v.kind == Kind::Raw && v.member.empty() &&
                !s.external.contains(v.object),
            "delete of external storage");
    if (x.array != arrays.contains(v.object.site)) {
      observe(s, v.object, "mismatched allocation form", false);
      return;
    }
    observe(s, v.object, "delete", s.manual.erase(v.object) != 0);
  }
  void apply(State &s, const Access &x) {
    auto v = s.frame().read(x.slot);
    require(owner(v.kind) || v.kind == Kind::Raw || v.kind == Kind::Local,
            "unsupported access");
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
    if (x.skipNull) {
      require(x.args.size() == 1, "destructor argument count");
      auto v = s.frame().read(x.args.front());
      if (v.object.empty())
        return;
      require(v.kind == Kind::Raw && v.member.empty() &&
                  s.manual.contains(v.object),
              "unsupported manual destruction");
    }
    require(s.stack.size() < 16, "call depth budget");
    auto it = program.functions.find(x.callee);
    require(it != program.functions.end(), "missing definition: " + x.callee);
    require(!program.conflicts.contains(x.callee),
            "conflicting callee definitions: " + x.callee);
    const auto &fn = it->second;

    require(x.args.size() == fn.params.size(), "argument count");
    Frame child(fn);
    child.destination = x.dst;
    for (std::size_t i = 0; i < x.args.size(); ++i) {
      const auto &param = fn.params[i];
      auto k = child.kind(param);
      if (k == Kind::Scalar) {
        child.values[param] = {{}, k, {}};
        if (fn.slots.at(param).invariantBool) {
          Predicate pred{std::to_string(s.stack.size()) + "/" + param};
          if (!x.args[i].empty()) {
            require(s.frame().predicates.contains(x.args[i]),
                    "missing Boolean argument");
            pred = s.frame().predicates.at(x.args[i]);
          } else if (auto value = x.boolArgs.find(i); value != x.boolArgs.end())
            pred.truth = value->second;
          child.predicates.emplace(param, std::move(pred));
        }
        continue;
      }
      require(!x.args[i].empty(), "missing handle argument");
      auto v = s.frame().read(x.args[i]);
      require(k == v.kind && k != Kind::Pool, "unsupported parameter transfer");
      if ((owner(k) || k == Kind::Weak) && !fn.slots.at(param).reference)
        write(s, x.args[i], {{}, k, {}});
      v.candidate.clear();
      out.consumed.push_back(v);
      child.values[param] = v;
    }
    out.paths.push_back("call " + fn.id);
    child.pathBase = s.path.size();
    s.path.push_back(fn.name);
    s.stack.push_back(std::move(child));
  }
  void finish(State &s) {
    auto &frame = s.frame();
    auto v = frame.result;
    auto *fn = frame.fn;
    out.paths.push_back("exit " + fn->id);
    out.returns.push_back(v);
    if (owner(frame.fn->result) || frame.fn->result == Kind::Raw ||
        frame.fn->result == Kind::Weak)
      require(v.kind == frame.fn->result, "missing return");
    if (fn->destroying && s.stack.size() == 1)
      s.external.erase(Object{"argument:" + fn->params.front()});
    auto dst = frame.destination;
    auto pathBase = frame.pathBase;
    auto destroyed = frame.finalizing;
    s.stack.pop_back();
    if (!destroyed.empty()) {
      require(!live(s).contains(destroyed), "resurrection during destruction");
      s.fields.erase(destroyed);
    }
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
    // A caller may own manual storage via a still-live field. Without
    // a release contract this neither proves a leak nor discharges it.
    if (!s.manual.empty())
      for (const auto &[_, members] : s.fields)
        for (const auto &[__, val] : members)
          require(!s.manual.contains(val.object),
                  "manual ownership escapes through a field");
    for (const auto &obj : s.manual)
      observe(s, obj, "unreleased allocation", false);
    checkpoint(s);
  }
  void jump(State &s, BlockId dst) {
    auto &f = s.frame();

    f.block = dst;
    f.next = 0;
    s.path.push_back(f.fn->id + "#" + std::to_string(dst));
    out.paths.push_back(s.path.back());
  }
  void assume(State &s, const std::string &symbol, bool truth) {
    for (auto &frame : s.stack)
      for (auto &[_, predicate] : frame.predicates)
        if (predicate.symbol == symbol)
          predicate.truth = truth;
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
        if (s.stack.size() == 1 && !s.finalCleanup &&
            finalReleases.contains(f.block) &&
            f.next > finalReleases.at(f.block)) {
          s.finalCleanup = true;
          if (s.allocations) {
            // Save now. Branches with different input graphs can become
            // identical after cleanup and merge at the exit block.
            auto view = snapshot(*f.fn, f.values, f.result, s.fields, s.manual,
                                 s.external, names, coallocated);
            cells += 1 + view.objects.size() + view.edges.size();
            out.finding.snapshots.push_back(std::move(view));
          }
        }
        std::visit([&](const auto &op) { apply(s, op); }, ins.op);
        checkpoint(s);
        if (!s.finalCleanup)
          out.observable.push_back(out.timeline.back());
        continue;
      }
      location = f.fn->location;
      if (b.successors.empty()) {
        finish(s);
        continue;
      }
      if (b.successors.size() >= 2) {
        if (!b.condition.empty() && f.kind(b.condition) != Kind::Scalar) {
          jump(s, b.successors[f.read(b.condition).object.empty() ? 1 : 0]);
          continue;
        }
        if (!b.condition.empty() && f.predicates.contains(b.condition)) {
          auto pred = f.predicates.at(b.condition);
          if (pred.truth) {
            ++out.finding.refined;
            jump(s, b.successors[*pred.truth ? 0 : 1]);
            continue;
          }
          require(++splits <= 2048, "branch budget");
          pending.push_back(s);
          assume(pending.back(), pred.symbol, false);
          jump(pending.back(), b.successors[1]);
          assume(s, pred.symbol, true);
          jump(s, b.successors[0]);
          continue;
        }
        require(b.successors.size() - 1 <= 2048 - splits, "branch budget");
        splits += b.successors.size() - 1;
        for (auto i = b.successors.size(); i > 1; --i) {
          pending.push_back(s);
          jump(pending.back(), b.successors[i - 1]);
        }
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
    finalReleases = cleanupSuffix(entry);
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
        obj.site = (entry.constructing && param == entry.params.front()
                        ? "construct:"
                        : "argument:") +
                   param;
        if (k == Kind::Raw)
          initial.external.insert(obj);
      }
      if (entry.slots.at(param).invariantBool)
        initial.frame().predicates.emplace(param, Predicate{"0/" + param});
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
