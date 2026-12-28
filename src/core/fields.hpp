#pragma once
#include "lifegraph/core/frontend.hpp"
#include <clang/AST/DeclCXX.h>
namespace lifegraph::core {
graph::Type fields(const clang::CXXRecordDecl *, const Options &,
                   const std::string &);
std::string site(const clang::Decl *);
} // namespace lifegraph::core
