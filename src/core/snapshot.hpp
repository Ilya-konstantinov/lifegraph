#pragma once
#include "lifegraph/graph/model.hpp"
#include <optional>
namespace clang {
class FunctionDecl;
}
namespace lifegraph::core {
std::optional<graph::Snapshot>
snapshot(const clang::FunctionDecl *, const std::string &, const std::string &);
}
