#pragma once

#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <utility>

namespace lifegraph::core {

struct Layout {
  std::uint64_t size, alignment;
};

struct Placement {
  bool checked = false;
  std::uint64_t bytes = 0, baseline = 0;
  std::map<std::string, std::uint64_t> offsets;
};

using Layouts = std::map<std::string, Layout>;
// Each pair (a,b), a < b, denotes two objects that may be live together.
using Conflicts = std::set<std::pair<std::string, std::string>>;

// First fit and append-only baseline both follow ascending object ID.
// The arena base must satisfy the maximum alignment in layouts.
Placement place(const Layouts &layouts, const Conflicts &conflicts);
bool verifyPlacement(const Layouts &layouts, const Conflicts &conflicts,
                     const Placement &placement);

} // namespace lifegraph::core
