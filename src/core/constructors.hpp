#pragma once

#include "lifegraph/graph/constructors.hpp"

namespace clang {
class CXXConstructorDecl;
}

namespace lifegraph::core {
std::vector<graph::ConstructorFact>
constructorFacts(const clang::CXXConstructorDecl *fn,
                 const std::string &source);
} // namespace lifegraph::core
