#pragma once
#include "lifegraph/core/ir.hpp"
#include "lifegraph/graph/copy_audit.hpp"
#include "lifegraph/graph/parameters.hpp"

namespace clang {
class ASTContext;
}
namespace lifegraph::core {
void parameterFacts(clang::ASTContext &ctx, const Options &options,
                    const std::string &source, graph::ParameterFacts &facts,
                    graph::CopyAudit &copies);
} // namespace lifegraph::core
