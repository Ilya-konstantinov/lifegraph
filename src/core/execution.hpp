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
  std::vector<Checkpoint> observable;
  std::vector<domain::Value> returns, consumed;
  std::vector<std::string> paths;
};
std::string site(const Function &, const Slot &);
struct Policy {
  Sites weakFields = {}, nonnull = {}, rawFields = {};
  std::map<MemberOrder, MemberOrder> releaseOrders = {};
};
Run execute(const Program &, const Function &, const Sites &candidates,
            const Sites &borrowed, const Policy &policy = {});
FieldPlan planFields(const Program &, const std::map<std::string, Finding> &,
                     bool raw = false);
} // namespace lifegraph::core::detail
