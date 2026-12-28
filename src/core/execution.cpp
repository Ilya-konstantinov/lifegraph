#include "engine.hpp"
#include "snapshot.hpp"
#include <algorithm>

namespace lifegraph::core::detail::interpreter {
namespace {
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
} // namespace

bool Engine::discover(State &s) {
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
    require(stateCells <= 100000, "state budget", StopStage::Budget);
    control.push_back(
        {f.fn->id, classes.at(f.fn).at(f.block), f.next, f.destination});
    heap.frames.push_back({f.values, f.result, f.finalizing, f.predicates});
  }
  auto &domain = reached[control];
  auto change = domain.join(std::move(heap));
  require(change != Change::Overflow, "abstract heap widened to top",
          StopStage::Budget);
  if (change == Change::Covered) {
    ++out.finding.merged;
    return false;
  }
  out.finding.maxAlternatives =
      std::max(out.finding.maxAlternatives, domain.size());
  ++out.finding.states;
  return true;
}

void Engine::jump(State &s, BlockId dst) {
  auto &f = s.frame();

  f.block = dst;
  f.next = 0;
  s.path.push_back(f.fn->id + "#" + std::to_string(dst));
  out.paths.push_back(s.path.back());
}

void Engine::assume(State &s, const std::string &symbol, bool truth) {
  for (auto &frame : s.stack)
    for (auto &[_, predicate] : frame.predicates)
      if (predicate.symbol == symbol)
        predicate.truth = truth;
}

void Engine::explore(State &s) {
  while (!s.stack.empty() && !s.failed) {
    require(++steps <= 8192, "instruction budget", StopStage::Budget);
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
        require(++splits <= 2048, "branch budget", StopStage::Budget);
        pending.push_back(s);
        assume(pending.back(), pred.symbol, false);
        jump(pending.back(), b.successors[1]);
        assume(s, pred.symbol, true);
        jump(s, b.successors[0]);
        continue;
      }
      require(b.successors.size() - 1 <= 2048 - splits, "branch budget",
              StopStage::Budget);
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

Run Engine::run(const Function &entry) {
  finalReleases = cleanupSuffix(entry);
  State initial;
  initial.stack.emplace_back(entry);
  initial.path.push_back(entry.name);
  bool conditional = false;
  for (const auto &param : entry.params) {
    if (initial.frame().kind(param) == Kind::Weak) {
      out.finding.reason = "unknown weak argument lifetime";
      out.finding.stop = Stop{
          StopStage::Input, entry.location, out.finding.reason, {entry.id}};
      return std::move(out);
    }
    auto k = initial.frame().kind(param);
    Object obj;
    if (k != Kind::Scalar) {
      conditional = true;
      obj.site =
          (entry.constructing && param == entry.params.front() ? "construct:"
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
  State state;
  try {
    while (!pending.empty()) {
      state = std::move(pending.back());
      pending.pop_back();
      explore(state);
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
    Stop stop{
        e.stage, location.empty() ? entry.location : location, e.what(), {}};
    for (const auto &frame : state.stack)
      stop.frames.push_back(frame.fn->id);
    if (stop.frames.empty())
      stop.frames.push_back(entry.id);
    out.finding.stop = std::move(stop);
  }
  if (!out.finding.inputFields.empty())
    out.finding.reason += ". Input fields are null or distinct live targets. "
                          "Raw inputs stay externally live.";
  return std::move(out);
}
} // namespace lifegraph::core::detail::interpreter

namespace lifegraph::core::detail {
std::string site(const Function &f, const Slot &s) {
  return std::to_string(f.id.size()) + ":" + f.id + "/" + s;
}
Run execute(const Program &p, const Function &entry, const Sites &opts,
            const Sites &removed, const Policy &changes) {
  return interpreter::Engine(p, opts, removed, changes).run(entry);
}
} // namespace lifegraph::core::detail
