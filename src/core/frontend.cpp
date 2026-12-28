#include "lifegraph/core/frontend.hpp"
#include "constructors.hpp"
#include "copy_scope.hpp"
#include "count_cfg.hpp"
#include "field_audit.hpp"
#include "fields.hpp"
#include "manual.hpp"
#include "parameters.hpp"
#include "shutdown.hpp"

#include "lowering.hpp"
#include <clang/Frontend/ASTUnit.h>
#include <clang/Tooling/Tooling.h>
#include <llvm/ADT/StringExtras.h>
#include <llvm/Support/MemoryBuffer.h>
#include <llvm/Support/SHA256.h>
#include <stdexcept>

namespace lifegraph::core {
using namespace clang;
using lowering::Lowering;
using lowering::Unsupported;
std::string sourceDigest(const std::string &contents) {
  llvm::SHA256 hash;
  hash.update(llvm::StringRef(contents));
  return llvm::toHex(hash.final(), true);
}
static std::vector<Function> lower(clang::ASTUnit &parsed,
                                   const std::string &absoluteSource,
                                   const Options &options, Extraction *facts) {
  auto &ctx = parsed.getASTContext();
  if (facts) {
    manualFacts(ctx, absoluteSource, facts->manual);
    auditFields(ctx, options, absoluteSource, facts->fieldAudit);
    parameterFacts(ctx, options, absoluteSource, facts->parameters,
                   facts->copies);
  }
  std::vector<Function> output;
  auto visit = [&](auto &self, const DeclContext *dc) -> void {
    for (auto *decl : dc->decls()) {
      if (decl->isImplicit() ||
          ctx.getSourceManager().isInSystemHeader(decl->getLocation()))
        continue;
      if (isa<NamespaceDecl, LinkageSpecDecl>(decl))
        self(self, cast<DeclContext>(decl));
      // Out-of-line definitions occur in their lexical namespace. Only
      // visit concrete records for the bodies defined inside the class.
      if (auto *record = dyn_cast<CXXRecordDecl>(decl);
          record && record->isThisDeclarationADefinition() &&
          !record->isDependentContext() && !record->isLambda() &&
          !isa<ClassTemplateSpecializationDecl>(record)) {
        if (facts)
          facts->graphFacts.types.push_back(
              fields(record, options, absoluteSource));
        self(self, record);
      }
      auto *fn = dyn_cast<FunctionDecl>(decl);
      if (!fn || !fn->doesThisDeclarationHaveABody() ||
          fn->isDependentContext() ||
          fn->getTemplatedKind() != FunctionDecl::TK_NonTemplate)
        continue;
      try {
        output.push_back(Lowering(ctx, options, absoluteSource).run(fn));
        if (facts) {
          if (auto review = facts->stableCopies.find(absoluteSource);
              review != facts->stableCopies.end() &&
              ctx.getSourceManager().isWrittenInMainFile(fn->getLocation()))
            for (auto line : review->second)
              if (auto scope =
                      copyScope(fn, output.back().id, absoluteSource, line))
                facts->copyScopes.push_back(std::move(*scope));
          if (!facts->contracts.is_null())
            countFacts(fn, output.back().id, absoluteSource, facts->contracts,
                       facts->counts);
          if (auto *ctor = dyn_cast<CXXConstructorDecl>(fn)) {
            auto entries = constructorFacts(ctor, absoluteSource);
            facts->constructors.insert(facts->constructors.end(),
                                       entries.begin(), entries.end());
          } else if (fn->getReturnType()->isVoidType()) {
            if (auto protocol = shutdown(fn))
              facts->protocols.emplace(output.back().id, std::move(*protocol));
          }
        }
      } catch (const Unsupported &e) {
        throw std::runtime_error(e.why + " in " + absoluteSource);
      }
    }
  };
  visit(visit, ctx.getTranslationUnitDecl());
  return output;
}
std::vector<Function> checkSource(const std::string &source,
                                  const std::string &contents,
                                  const std::vector<std::string> &flags,
                                  const Options &options) {
  auto unit =
      tooling::buildASTFromCodeWithArgs(contents, flags, source, "clang++");
  if (!unit || unit->getDiagnostics().hasErrorOccurred())
    throw std::runtime_error("Edited C++ did not parse: " + source);
  return lower(*unit, source, options, nullptr);
}
std::vector<Function> extract(const std::string &absoluteSource,
                              const std::vector<std::string> &flags,
                              const Options &options, Extraction *facts) {
  auto contents = llvm::MemoryBuffer::getFile(absoluteSource);
  if (!contents)
    throw std::runtime_error("Cannot read " + absoluteSource);
  auto unit = tooling::buildASTFromCodeWithArgs((*contents)->getBuffer(), flags,
                                                absoluteSource, "clang++");
  if (!unit || unit->getDiagnostics().hasErrorOccurred())
    throw std::runtime_error("Cannot parse " + absoluteSource);
  if (facts && facts->reviewSources.contains(absoluteSource))
    facts->reviewSources[absoluteSource] = (*contents)->getBuffer().str();
  return lower(*unit, absoluteSource, options, facts);
}
} // namespace lifegraph::core
