#include "engine.hpp"
#include "finalization.hpp"
#include <algorithm>

namespace lifegraph::core::detail::interpreter {
namespace {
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

} // namespace

void Engine::apply(State &s, const Allocate &x) {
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

void Engine::load(State &s, const Slot &dst, Value v) {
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

void Engine::apply(State &s, const Acquire &x) {
  auto v = s.frame().read(x.src);
  require(v.kind == Kind::Shared && s.frame().kind(x.dst) == Kind::Shared,
          "non-shared acquisition");
  load(s, x.dst, std::move(v));
}

void Engine::apply(State &s, const PoolOp &x) {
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

void Engine::apply(State &s, const Alias &x) {
  auto ownerValue = s.frame().read(x.owner);
  auto target = s.frame().read(x.target);
  require(ownerValue.kind == Kind::Shared && target.kind == Kind::Raw &&
              s.frame().kind(x.dst) == Kind::Shared,
          "invalid alias constructor");
  write(s, x.dst,
        {target.object, Kind::Shared, {}, ownerValue.control(), target.member});
}

void Engine::apply(State &s, const Weaken &x) {
  auto v = s.frame().read(x.src);
  require((v.kind == Kind::Shared || v.kind == Kind::Weak) &&
              s.frame().kind(x.dst) == Kind::Weak,
          "invalid weak conversion");
  v.kind = Kind::Weak;
  v.candidate.clear();
  write(s, x.dst, v);
}

void Engine::apply(State &s, const Lock &x) {
  auto v = s.frame().read(x.src);
  require(v.kind == Kind::Weak && s.frame().kind(x.dst) == Kind::Shared,
          "invalid weak promotion");
  if (!promotable(s, v.control()))
    v = {};
  v.kind = Kind::Shared;
  write(s, x.dst, v);
}

void Engine::apply(State &s, const Borrow &x) {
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

void Engine::apply(State &s, const Transfer &x) {
  auto v = s.frame().read(x.src);
  require(owner(v.kind) && v.kind == s.frame().kind(x.dst) && x.dst != x.src,
          "unsupported transfer");
  out.consumed.push_back(v);
  write(s, x.src, {{}, v.kind, {}});
  write(s, x.dst, std::move(v));
}

void Engine::apply(State &s, const Release &x) {
  if (x.uninitialized)
    s.frame().values.erase(x.slot);
  else
    write(s, x.slot, {{}, s.frame().kind(x.slot), {}});
}

void Engine::apply(State &s, const Destroy &x) {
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

void Engine::apply(State &s, const Access &x) {
  auto v = s.frame().read(x.slot);
  require(owner(v.kind) || v.kind == Kind::Raw || v.kind == Kind::Local,
          "unsupported access");
  observe(s, v.object, "access", live(s).contains(v.object));
}
} // namespace lifegraph::core::detail::interpreter
