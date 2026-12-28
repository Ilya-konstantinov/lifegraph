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
