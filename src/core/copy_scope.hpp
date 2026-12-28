#pragma once
#include "lifegraph/core/count.hpp"
#include <optional>

namespace clang {
class FunctionDecl;
}

namespace lifegraph::core {
// Project the selected automatic handle on normal Clang CFG paths. The
// independent owner is a precondition, not established by this projection.
std::optional<CountModel> copyScope(const clang::FunctionDecl *fn,
                                    const std::string &id,
                                    const std::string &absoluteSource,
                                    unsigned line);
} // namespace lifegraph::core
