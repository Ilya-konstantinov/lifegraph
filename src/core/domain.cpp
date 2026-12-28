#include "lifegraph/core/domain.hpp"
#include <utility>

namespace lifegraph::core::domain {
std::string Object::label() const {
  return generation ? site + "#" + std::to_string(generation) : site;
}

Memory canonical(Memory memory) {
  std::map<Object, unsigned> names;
  std::map<std::string, unsigned> next;
  std::vector<Object> pending;
  for (const auto &[key, _] : memory.fields)
    if (!key.generation)
      pending.push_back(key);
  auto rename = [&](Object &obj) {
    // Generation zero is reserved for fixed addresses (arguments and
    // allocations proved to occur at most once in the entry).
    if (!obj.generation)
      return;
    auto [it, fresh] = names.try_emplace(obj, 0);
    if (fresh) {
      if (memory.fields.contains(obj))
        pending.push_back(obj);
      it->second = ++next[obj.site];
    }
    obj.generation = it->second;
  };
  auto visit = [&](Value &value) {
    rename(value.object);
    if (value.managed)
      rename(*value.managed);
  };
  for (auto &frame : memory.frames) {
    for (auto &[_, value] : frame.slots)
      visit(value);
    visit(frame.result);
    rename(frame.finalizing);
  }
  // Follow both address and owner edges, including cycles. Keep original
  // keys separate from normalized keys to avoid collisions during swaps.
  Fields normalized;
  while (!pending.empty() || !memory.fields.empty()) {
    if (pending.empty()) {
      auto disconnected = memory.fields.begin()->first;
      rename(disconnected);
    }
    auto node = memory.fields.extract(pending.back());
    pending.pop_back();
    rename(node.key());
    for (auto &[_, value] : node.mapped())
      visit(value);
    normalized.insert(std::move(node));
  }
  memory.fields = std::move(normalized);
  // An unreferenced manual allocation is still outstanding. Preserve its
  // multiplicity and membership, even when there is no way to recover it.
  auto roots = [&](Objects &objects) {
    Objects result;
    for (auto object : objects) {
      rename(object);
      result.insert(std::move(object));
    }
    objects = std::move(result);
  };
  roots(memory.manual);
  roots(memory.external);
  return memory;
}

bool Disjunction::contains(const Memory &m) const {
  return unknown || alternatives.contains(canonical(m));
}
Change Disjunction::join(Memory m) {
  if (unknown)
    return Change::Covered;
  if (!alternatives.insert(canonical(std::move(m))).second)
    return Change::Covered;
  if (size() <= limit)
    return Change::Added;
  alternatives.clear();
  unknown = true;
  return Change::Overflow;
}
Change Disjunction::join(const Disjunction &other) {
  if (unknown || this == &other)
    return Change::Covered;
  if (other.unknown) {
    alternatives.clear();
    unknown = true;
    return Change::Overflow;
  }
  auto before = size();
  for (const auto &m : other.alternatives)
    if (join(m) == Change::Overflow)
      return Change::Overflow;
  return before == size() ? Change::Covered : Change::Added;
}
} // namespace lifegraph::core::domain
