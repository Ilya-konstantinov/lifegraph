#pragma once

#include "lifegraph/graph/protocol.hpp"

#include <optional>

namespace clang {
class FunctionDecl;
}

namespace lifegraph::core {
// Recognize only complete, straight-line sequences of contracted calls.
// No result means the function is outside this extraction model.
std::optional<graph::Protocol> shutdown(const clang::FunctionDecl *fn);
} // namespace lifegraph::core
