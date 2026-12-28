#pragma once
#include "lifegraph/graph/copy_audit.hpp"
#include <vector>

namespace clang {
class CXXForRangeStmt;
class Expr;
class Stmt;
class VarDecl;
} // namespace clang
namespace lifegraph::core {
graph::DeclarationRange rangeDeclaration(const clang::VarDecl *,
                                         const clang::CXXForRangeStmt *,
                                         const clang::Expr *anchor,
                                         const clang::Expr *element);
bool vectorSizeRead(const std::vector<const clang::Stmt *> &path,
                    const clang::Stmt *scope);
} // namespace lifegraph::core
