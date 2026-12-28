#pragma once
#include "lifegraph/graph/manual.hpp"

namespace clang {
class ASTContext;
}
namespace lifegraph::core {
void manualFacts(clang::ASTContext &, const std::string &,
                 graph::ManualFacts &);
} // namespace lifegraph::core
