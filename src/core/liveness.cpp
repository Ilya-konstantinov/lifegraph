#include "lifegraph/core/liveness.hpp"

#include <deque>
#include <utility>

namespace lifegraph::core {
namespace {

// Collect reads of incoming values. A read after a local definition observes
// the new value instead. Evaluate all operands before writing the destination.
struct Effects {
  const Function &fn;
  std::set<Slot> &used;
  std::set<Slot> &defined;

  void read(const Slot &slot) const {
    if (!slot.empty() && !defined.contains(slot))
      used.insert(slot);
  }
  void write(const Slot &slot) const {
    if (!slot.empty())
      defined.insert(slot);
  }

  void operator()(const Allocate &x) const { write(x.dst); }
  void operator()(const Acquire &x) const {
    read(x.src);
    write(x.dst);
  }
  void operator()(const Weaken &x) const {
    read(x.src);
    write(x.dst);
  }
  void operator()(const Lock &x) const {
    read(x.src);
    write(x.dst);
  }
  void operator()(const Alias &x) const {
    read(x.owner);
    read(x.target);
    write(x.dst);
  }
  void operator()(const FieldLoad &x) const {
    read(x.base);
    write(x.dst);
  }
  void operator()(const FieldStore &x) const {
    read(x.base);
    read(x.src);
    if (x.kind == Kind::Unique || x.move)
      write(x.src);
  }
  void operator()(const PoolOp &x) const {
    read(x.pool);
    if (x.action == PoolAction::Push || x.replaces()) {
      read(x.value);
      if (x.move)
        write(x.value);
    } else if (x.reads())
      write(x.value);
  }
  void operator()(const Borrow &x) const {
    read(x.src);
    write(x.dst);
  }
  void operator()(const Transfer &x) const {
    read(x.src);
    write(x.src);
    write(x.dst);
  }
  void operator()(const Release &x) const { write(x.slot); }
  void operator()(const Destroy &x) const { read(x.slot); }
  void operator()(const Access &x) const { read(x.slot); }
  void operator()(const Call &x) const {
    for (const auto &arg : x.args)
      read(arg);
    write(x.dst);
  }
  void operator()(const Return &x) const { read(x.src); }
  void operator()(const UnknownEffect &) const {
    for (const auto &entry : fn.slots)
      read(entry.first);
  }
};

} // namespace

std::map<BlockId, BlockId> controlClasses(const Function &function) {
  std::map<BlockId, BlockId> partition;
  std::map<Slot, BlockId> tests;
  for (const auto &[id, block] : function.blocks) {
    // Preserve allocation sites, diagnostics and suspended call positions.
    if (!block.instructions.empty() || function.blocks.size() > 512)
      partition[id] = id;
    else
      partition[id] = tests.emplace(block.condition, id).first->second;
  }
  if (function.blocks.size() > 512)
    return partition;
  for (;;) {
    std::map<std::vector<BlockId>, BlockId> classes;
    auto refined = partition;
    for (const auto &[id, block] : function.blocks) {
      std::vector<BlockId> signature{partition.at(id)};
      for (auto next : block.successors)
        signature.push_back(partition.at(next));
      refined[id] = classes.emplace(std::move(signature), id).first->second;
    }
    if (refined == partition)
      return partition;
    partition.swap(refined);
  }
}

LiveSlots liveIn(const Function &function) {
  LiveSlots live, defined;
  std::map<BlockId, std::vector<BlockId>> predecessors;
  std::deque<std::pair<BlockId, Slot>> pending;
  for (const auto &[id, block] : function.blocks) {
    for (const auto next : block.successors)
      predecessors[next].push_back(id);
    Effects effects{function, live[id], defined[id]};
    for (const auto &instruction : block.instructions)
      std::visit(effects, instruction.op);
    effects.read(block.condition);
    for (const auto &slot : live.at(id))
      pending.emplace_back(id, slot);
  }

  // IN[b] = USE[b] union (union IN[successors] minus DEF[b]).
  // Each (block, slot) fact enters the worklist once, including on cycles.
  while (!pending.empty()) {
    auto [id, slot] = std::move(pending.front());
    pending.pop_front();
    for (auto pred : predecessors[id]) {
      if (!defined.at(pred).contains(slot) && live.at(pred).insert(slot).second)
        pending.emplace_back(pred, slot);
    }
  }
  return live;
}

} // namespace lifegraph::core
