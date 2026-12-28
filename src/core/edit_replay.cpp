#include "edit_replay.hpp"
#include "execution.hpp"
#include "lifegraph/core/link.hpp"
#include <algorithm>

namespace lifegraph::core {
namespace {
using Json = nlohmann::json;
using Locals = std::map<std::string, std::map<Slot, std::string>>;

Json unknown(std::string why) {
  return {{"status", "UNKNOWN"}, {"reason", std::move(why)}};
}
std::string line(const std::string &loc) {
  return loc.substr(0, loc.rfind(':'));
}

// A syntactically valid edit can change the overload selected by Clang.
// Match the real lowered program to the exact IR substitution supported
// by the ownership solver. Allow only new initializer columns and the
// disappearance of automatic destruction for the converted raw slots.
bool matches(Function expected, Function &actual,
             const std::map<Slot, std::string> &changes) {
  std::set<Slot> found;
  Sites changedLines;
  for (const auto &[_, loc] : changes)
    changedLines.insert(line(loc));
  for (const auto &[slot, _] : changes)
    expected.slots.at(slot).kind = Kind::Raw;
  using Boundary = std::pair<std::size_t, Instruction>;
  std::map<BlockId, std::vector<Boundary>> ends;
  for (auto &[id, block] : expected.blocks) {
    for (std::size_t index = 0; index < block.instructions.size(); ++index) {
      const auto &ins = block.instructions[index];
      auto *op = std::get_if<Release>(&ins.op);
      if (op && op->automatic && changes.contains(op->slot))
        ends[id].emplace_back(index, ins);
    }
    std::erase_if(block.instructions, [&](const Instruction &i) {
      auto *op = std::get_if<Release>(&i.op);
      return op && op->automatic && changes.contains(op->slot);
    });
    for (auto &ins : block.instructions) {
      auto dst = copyDestination(ins.op);
      if (dst.empty() || !changes.contains(dst))
        continue;
      if (line(ins.location) != line(changes.at(dst)) ||
          !found.insert(dst).second)
        return false;
      if (auto *op = std::get_if<Acquire>(&ins.op))
        ins.op = Borrow{dst, op->src};
    }
  }
  // .get() shifts subexpressions of the initializer as well. Match the
  // instruction at the same position in the same block, on the same edited
  // source line. All other coordinates and all operations must still agree.
  for (auto &[id, block] : actual.blocks) {
    if (!expected.blocks.contains(id))
      return false;
    const auto &prior = expected.blocks.at(id).instructions;
    if (prior.size() != block.instructions.size())
      return false;
    for (std::size_t i = 0; i < prior.size(); ++i) {
      auto &current = block.instructions[i];
      auto loc = line(current.location);
      if (changedLines.contains(loc) && loc == line(prior[i].location))
        current.location = prior[i].location;
    }
  }
  if (found.size() != changes.size() || encode(expected) != encode(actual))
    return false;

  // Match first, then align scope boundaries for replay. A raw slot no
  // longer has a destructor. Clearing the dead slot at its original scope
  // exit cannot release an owner, and keeps subsequent allocation site IDs
  // (block, instruction index) and lifetime checkpoints comparable.
  for (auto &[id, positions] : ends) {
    auto &code = actual.blocks.at(id).instructions;
    for (auto &[index, end] : positions)
      code.insert(code.begin() + index, std::move(end));
  }
  return true;
}

Sites callers(const Program &program, const Locals &locals) {
  std::map<std::string, Sites> parents;
  for (const auto &[id, f] : program.functions)
    for (const auto &[_, block] : f.blocks)
      for (const auto &ins : block.instructions) {
        if (auto *call = std::get_if<Call>(&ins.op))
          parents[call->callee].insert(id);
        if (auto *alloc = std::get_if<Allocate>(&ins.op);
            alloc && !alloc->finalizer.empty())
          parents[alloc->finalizer].insert(id);
      }
  Sites todo, affected;
  for (const auto &[id, _] : locals)
    todo.insert(id);
  while (!todo.empty()) {
    auto id = todo.extract(todo.begin()).value();
    if (!affected.insert(id).second)
      continue;
    todo.insert(parents[id].begin(), parents[id].end());
  }
  return affected;
}

bool complete(Status s) {
  return s == Status::Live || s == Status::Conditional;
}

bool equivalent(const detail::Run &a, const detail::Run &b) {
  return complete(b.finding.status) && a.finding.status == b.finding.status &&
         a.finding.paths == b.finding.paths && a.paths == b.paths &&
         a.finding.observations == b.finding.observations &&
         a.finding.pointsTo == b.finding.pointsTo &&
         a.finding.fieldsUsed == b.finding.fieldsUsed &&
         a.finding.inputFields == b.finding.inputFields &&
         a.finding.outcomes == b.finding.outcomes && a.returns == b.returns &&
         a.consumed == b.consumed;
}
} // namespace

Json replayReview(const Program &program, const Result &result,
                  const Program &rebuilt,
                  const std::vector<ReviewTarget> &targets) {
  Locals locals;
  Sites sites;
  for (const auto &t : targets) {
    if (t.strategy != "pointee_borrow")
      return unknown("Handle reference requires independent slot stability");
    if (!program.functions.contains(t.function) ||
        !rebuilt.functions.contains(t.function))
      return unknown("No complete CFG for " + t.location);
    const auto &f = program.functions.at(t.function);
    Slot slot;
    for (const auto &[s, var] : f.slots) {
      if (var.name != t.variable)
        continue;
      if (!slot.empty())
        return unknown("Ambiguous declaration in " + f.name);
      slot = s;
    }
    const auto key = detail::site(f, slot);
    if (slot.empty() || !result.replayed ||
        !result.selection.borrowed.contains(key))
      return unknown("No checked local borrow at " + t.location);
    if (!sites.insert(key).second)
      return unknown("Duplicate local identifier");
    locals[f.id].emplace(slot, t.location);
  }
  if (sites.empty())
    return unknown("No selected copies");
  if (!program.conflicts.empty() || !rebuilt.conflicts.empty())
    return unknown("Conflicting translation-unit definitions");
  Program edited = program;
  for (const auto &[id, f] : rebuilt.functions) {
    auto it = edited.functions.find(id);
    if (it == edited.functions.end())
      return unknown("Changed definition inventory");
    if (locals.contains(id)) {
      auto actual = f;
      if (!matches(it->second, actual, locals.at(id)))
        return unknown("Edited CFG differs from the accepted substitution in " +
                       f.name);
      it->second = std::move(actual);
    } else if (encode(it->second) != encode(f))
      return unknown("Unrelated CFG changed in " + f.name);
  }
  Sites reached, entries, conditional, outside;
  for (const auto &id : callers(program, locals)) {
    if (!result.findings.contains(id)) {
      outside.insert(id);
      continue; // --root selects the entry scope
    }
    auto &fn = program.functions.at(id);
    if (!complete(result.findings.at(id).status))
      return unknown("Incomplete caller " + fn.name);
    if (entries.size() >= 256)
      return unknown("Source replay entry budget");
    auto baseline = detail::execute(program, fn, sites, {});
    auto projection = detail::execute(program, fn, sites, sites);
    auto actual = detail::execute(edited, edited.functions.at(id), {}, {});
    if (!equivalent(baseline, projection) ||
        baseline.timeline != projection.timeline ||
        baseline.reached != projection.reached ||
        !equivalent(projection, actual) ||
        projection.timeline != actual.timeline ||
        projection.finding.controls != actual.finding.controls)
      return unknown("Edited lifetime replay changed in " + fn.name);
    entries.insert(id);
    reached.insert(baseline.reached.begin(), baseline.reached.end());
    if (actual.finding.status == Status::Conditional)
      conditional.insert(id);
  }
  if (sites != reached)
    return unknown("Unreached edit in selected entry scope");
  return {{"status", "CHECKED"},
          {"entries", entries},
          {"conditional", conditional},
          {"outside_scope", outside},
          {"sites", sites},
          {"reason", "Rebuilt CFG matches selected borrows. Lifetime replay "
                     "passed under the selected entry assumptions."}};
}
} // namespace lifegraph::core
