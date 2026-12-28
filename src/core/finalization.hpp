#pragma once
#include "lifegraph/core/domain.hpp"

namespace lifegraph::core::detail {
// Find the outermost lost owners above a pending user destructor.
domain::Objects
pendingFinalizers(const domain::Fields &, const domain::Objects &live,
                  const std::map<std::string, std::string> &finalizers);
Function memberCleanup(const std::string &site, const MemberOrder &order);
} // namespace lifegraph::core::detail
