#pragma once
#include "lifegraph/core/ir.hpp"
#include "lifegraph/graph/model.hpp"

namespace lifegraph::core {
// Each function is self-contained. No AST pointers survive the translation
// unit.
std::vector<Function> extract(const std::string &absoluteSource,
                              const std::vector<std::string> &flags,
                              const Options &options,
                              graph::Facts *facts = nullptr);
} // namespace lifegraph::core
