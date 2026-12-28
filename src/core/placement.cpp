#include "lifegraph/core/placement.hpp"

#include <algorithm>
#include <bit>
#include <limits>
#include <vector>

namespace lifegraph::core {
namespace {
using Bytes = std::uint64_t;
constexpr Bytes limit = std::numeric_limits<Bytes>::max();

bool alignUp(Bytes &offset, Bytes alignment) {
  const Bytes mask = alignment - 1;
  if (offset > limit - mask)
    return false;
  offset = (offset + mask) & ~mask;
  return true;
}
} // namespace

bool verifyPlacement(const Layouts &layouts, const Conflicts &conflicts,
                     const Placement &p) {
  if (!p.checked || layouts.size() != p.offsets.size())
    return false;
  Bytes span = 0, baseline = 0;
  for (const auto &[id, layout] : layouts) {
    auto it = p.offsets.find(id);
    if (it == p.offsets.end() || id.empty() || !layout.size ||
        !std::has_single_bit(layout.alignment))
      return false;
    const auto offset = it->second;
    if (offset % layout.alignment || offset > p.bytes ||
        layout.size > p.bytes - offset)
      return false;
    span = std::max(span, offset + layout.size);

    // Recompute padding by division, independent of the allocator's mask.
    const auto remainder = baseline % layout.alignment;
    const auto padding = remainder ? layout.alignment - remainder : 0;
    if (padding > limit - baseline || layout.size > limit - baseline - padding)
      return false;
    baseline += padding + layout.size;
  }
  if (span != p.bytes || baseline != p.baseline || span > baseline)
    return false;
  for (const auto &[a, b] : conflicts) {
    if (a >= b || !layouts.contains(a) || !layouts.contains(b))
      return false;
    const auto x = p.offsets.at(a), y = p.offsets.at(b);
    if (x + layouts.at(a).size > y && y + layouts.at(b).size > x)
      return false;
  }
  return true;
}

Placement place(const Layouts &layouts, const Conflicts &conflicts) {
  Placement p;
  std::map<std::string, std::vector<std::string>> previous;
  for (const auto &[a, b] : conflicts) {
    if (a >= b || !layouts.contains(a) || !layouts.contains(b))
      return {};
    previous[b].push_back(a);
  }
  for (const auto &[id, layout] : layouts) {
    if (id.empty() || !layout.size || !std::has_single_bit(layout.alignment) ||
        !alignUp(p.baseline, layout.alignment) ||
        layout.size > limit - p.baseline)
      return {};
    p.baseline += layout.size;
    std::vector<std::pair<Bytes, Bytes>> occupied;
    for (const auto &other : previous[id]) {
      const auto begin = p.offsets.at(other);
      occupied.emplace_back(begin, begin + layouts.at(other).size);
    }
    std::sort(occupied.begin(), occupied.end());
    Bytes offset = 0;
    // Occupied intervals can overlap if their objects were never live together.
    for (const auto &[begin, end] : occupied) {
      if (end <= offset)
        continue;
      if (begin >= offset && layout.size <= begin - offset)
        break;
      offset = end;
      if (!alignUp(offset, layout.alignment))
        return {};
    }
    if (layout.size > limit - offset)
      return {};
    p.offsets.emplace(id, offset);
    p.bytes = std::max(p.bytes, offset + layout.size);
  }
  p.checked = true;
  if (!verifyPlacement(layouts, conflicts, p))
    return {};
  return p;
}
} // namespace lifegraph::core
