#pragma once
#include "lifegraph/graph/copy_audit.hpp"

namespace clang {
class ASTContext;
class CXXForRangeStmt;
class CXXMemberCallExpr;
class DeclStmt;
class Expr;
class VarDecl;
} // namespace clang

namespace lifegraph::core::copy_ranges {
// Inventory text can include expansions. Only the range functions below
// authorize a byte interval in the original file for a prospective edit.
std::string text(const clang::ASTContext &ctx, const clang::Expr *expr);
graph::DeclarationRange declaration(const clang::VarDecl *var,
                                    const clang::DeclStmt *stmt,
                                    const clang::Expr *rhs);
graph::DeclarationRange loopVariable(const clang::VarDecl *var,
                                     const clang::CXXForRangeStmt *loop);
graph::DeclarationRange getArgument(const clang::VarDecl *var,
                                    const clang::CXXMemberCallExpr *get,
                                    const graph::CopySite &site);
} // namespace lifegraph::core::copy_ranges
