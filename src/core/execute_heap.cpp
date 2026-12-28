#include "engine.hpp"
#include "finalization.hpp"
#include "lifegraph/graph/prune.hpp"
#include <algorithm>

namespace lifegraph::core::detail::interpreter {
// A fixed owner needs no constraint. Otherwise at least one of the
// currently owning copy sites must survive the simultaneous rewrite.

Objects Engine::live(const State &s, bool record) {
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

bool Engine::promotable(const State &s, const Object &object) {
  for (const auto &frame : s.stack)
    if (!object.empty() && frame.finalizing == object)
      return false;
  return live(s).contains(object);
}

void Engine::finalize(State &s, const Object &object) {
  require(!s.stack.empty() && s.stack.size() < 16,
          "destructor call depth budget", StopStage::Budget);
  const Function *target = nullptr;
  if (auto d = finalizers.find(object.site); d != finalizers.end()) {
    auto it = program.functions.find(d->second);
    require(it != program.functions.end() &&
                !program.conflicts.contains(d->second),
            "missing or conflicting destructor: " + d->second, StopStage::Link);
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

void Engine::checkpoint(State &s) {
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
          require(objects.contains(v.object), "borrowed field outlives target");
  }
  cells += objects.size() + 1;
  require(cells <= 100000, "snapshot budget exhausted", StopStage::Budget);
  out.timeline.push_back({location, std::move(objects)});
}

void Engine::write(State &s, const Slot &dst, Value v) {
  if (dst.empty())
    return;
  if (!v.object.empty() && s.stack.size() == 1)
    out.finding.pointsTo[dst].insert(v.address());
  if (s.stack.size() == 1 && (owner(v.kind) || v.kind == Kind::Weak) &&
      !v.control().empty())
    out.finding.controls[dst].insert(v.control().label());
  s.frame().values[dst] = std::move(v);
}

void Engine::observe(State &s, const Object &object, const std::string &action,
                     bool valid) {
  out.finding.observations.push_back(
      {location, action, object.label(), valid, s.path});
  if (!valid) {
    s.failed = true;
    if (out.finding.reason.empty())
      out.finding.reason = action + " at " + location;
  }
}
} // namespace lifegraph::core::detail::interpreter
