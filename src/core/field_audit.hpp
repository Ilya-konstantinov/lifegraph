#pragma once
#include "lifegraph/core/ir.hpp"
#include "lifegraph/graph/field_audit.hpp"

namespace clang {
class ASTContext;
}
namespace lifegraph::core {
void auditFields(clang::ASTContext &, const Options &, const std::string &,
                 graph::FieldAudit &);
} // namespace lifegraph::core
