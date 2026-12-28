#include "fields.hpp"
#include <clang/AST/ASTContext.h>
#include <clang/AST/DeclTemplate.h>
#include <clang/Basic/SourceManager.h>
#include <clang/Index/USRGeneration.h>
namespace lifegraph::core {
using namespace clang;
using graph::Relation;
std::string site(const Decl *d) {
  return d->getLocation().printToString(d->getASTContext().getSourceManager());
}
namespace {
std::string identity(const CXXRecordDecl *decl, const std::string &source) {
  llvm::SmallString<128> usr;
  if (index::generateUSRForDecl(decl, usr))
    return {};
  return usr.str().str() + (decl->isExternallyVisible() ? "" : "@tu:" + source);
}
} // namespace
graph::Type fields(const CXXRecordDecl *decl, const Options &options,
                   const std::string &source) {
  graph::Type result{
      identity(decl, source), decl->getQualifiedNameAsString(), site(decl), {}};
  for (auto *field : decl->fields()) {
    auto t = field->getType().getCanonicalType();
    bool container = false;
    Relation relation = Relation::Unique;
    for (;;) {
      auto *spec = dyn_cast_or_null<ClassTemplateSpecializationDecl>(
          t->getAsCXXRecordDecl());
      if (!spec)
        break;
      auto *tpl = spec->getSpecializedTemplate();
      const auto &args = spec->getTemplateArgs();
      if (!args.size() || args[0].getKind() != TemplateArgument::Type)
        break;
      auto name = tpl->getNameAsString();
      if (tpl->isInStdNamespace() && (name == "vector" || name == "array" ||
                                      name == "list" || name == "deque")) {
        container = true;
        t = args[0].getAsType().getCanonicalType();
        continue;
      }
      if (options.sharedTypes.contains(tpl->getQualifiedNameAsString()) ||
          (tpl->isInStdNamespace() && name == "shared_ptr"))
        relation = Relation::Shared;
      else if (tpl->isInStdNamespace() && name == "weak_ptr")
        relation = Relation::Weak;
      else if (!tpl->isInStdNamespace() || name != "unique_ptr")
        break;
      t = args[0].getAsType().getCanonicalType();
      break;
    }
    if (t->isPointerType() || t->isReferenceType()) {
      t = t->getPointeeType();
      relation = Relation::Borrow;
    }
    auto *target = t->getAsCXXRecordDecl();
    if (!target || target->isInStdNamespace() ||
        isa<ClassTemplateSpecializationDecl>(target))
      continue;
    auto id = identity(target, source);
    if (!id.empty())
      result.edges.push_back({result.id, id, field->getNameAsString(),
                              site(field), relation, container});
  }
  return result;
}
} // namespace lifegraph::core
