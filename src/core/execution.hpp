#pragma once
#include "lifegraph/core/analysis.hpp"
#include "lifegraph/core/domain.hpp"

namespace lifegraph::core::detail {
struct Checkpoint {
  std::string at;
  domain::Objects live;
  bool operator==(const Checkpoint &) const = default;
};
struct Run {
  Finding finding;
  Constraints requirements;
  std::vector<Checkpoint> timeline;
  Sites reached;
};
std::string site(const Function &, const Slot &);
Run execute(const Program &, const Function &, const Sites &candidates,
            const Sites &borrowed);
} // namespace lifegraph::core::detail
