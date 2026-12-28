#pragma once
#include <set>

namespace clang {
class FunctionDecl;
class VarDecl;
} // namespace clang
namespace lifegraph::core {
// A change in the handle's type can affect a program even when its value
// is never evaluated. Include references in type locations and declarations.
std::set<const clang::VarDecl *> typeObservations(const clang::FunctionDecl *);
} // namespace lifegraph::core
