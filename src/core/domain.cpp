#include "lifegraph/core/domain.hpp"
#include <utility>

namespace lifegraph::core::domain {
std::string Object::label() const {
  return generation ? site + "#" + std::to_string(generation) : site;
}

Memory canonical(Memory memory) {
  std::map<Object, unsigned> names;
  std::map<std::string, unsigned> next;
  auto rename = [&](Object &obj) {
    // Generation zero is reserved for fixed addresses (arguments and
    // allocations proved to occur at most once in the entry).
    if (!obj.generation)
      return;
    auto [it, fresh] = names.try_emplace(obj, 0);
    if (fresh)
      it->second = ++next[obj.site];
    obj.generation = it->second;
  };
  for (auto &frame : memory.frames) {
    for (auto &[_, value] : frame.slots)
      rename(value.object);
    rename(frame.result.object);
  }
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
