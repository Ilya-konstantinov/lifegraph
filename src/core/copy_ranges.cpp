#include "copy_ranges.hpp"
#include <clang/AST/ASTContext.h>
#include <clang/AST/ExprCXX.h>
#include <clang/AST/StmtCXX.h>
#include <clang/Basic/SourceManager.h>
#include <clang/Lex/Lexer.h>
#include <llvm/Support/Path.h>
#include <optional>

namespace lifegraph::core::copy_ranges {
namespace {
using namespace clang;
using graph::DeclarationRange;

struct Spelling {
  DeclarationRange range;
  llvm::StringRef buffer;
  llvm::StringRef body() const { return buffer.slice(range.start, range.end); }
};

// Clang's source range ends at the beginning of the last token. Convert
// once to a half-open byte range. Never map a macro back to its expansion.
std::optional<Spelling> spelling(const VarDecl *var, SourceRange tokens) {
  auto &ctx = var->getASTContext();
  auto &sm = ctx.getSourceManager();
  auto first = tokens.getBegin(), last = tokens.getEnd();
  auto name = var->getLocation();
  if (tokens.isInvalid() || name.isInvalid() || first.isMacroID() ||
      last.isMacroID() || name.isMacroID() ||
      !sm.isWrittenInSameFile(first, last) ||
      !sm.isWrittenInSameFile(first, name) ||
      sm.getSpellingLineNumber(first) != sm.getSpellingLineNumber(last))
    return std::nullopt;
  auto after = Lexer::getLocForEndOfToken(last, 0, sm, ctx.getLangOpts());
  if (after.isInvalid() || !sm.isWrittenInSameFile(first, after))
    return std::nullopt;

  auto id = sm.getFileID(first);
  auto file = sm.getFileEntryRefForID(id);
  if (!file)
    return std::nullopt;
  auto path = file->getFileEntry().tryGetRealPathName();
  if (path.empty())
    path = sm.getFilename(first);
  auto begin = sm.getFileOffset(first), end = sm.getFileOffset(after);
  auto buffer = sm.getBufferData(id);
  if (!llvm::sys::path::is_absolute(path) || begin >= end ||
      end > buffer.size())
    return std::nullopt;
  return Spelling{{path.str(), begin, end}, buffer};
}

std::optional<Spelling> declarationTokens(const VarDecl *var,
                                          SourceRange tokens) {
  if (var->hasAttrs() || var->isConstexpr() ||
      var->getStorageClass() != SC_None)
    return std::nullopt;
  auto source = spelling(var, tokens);
  if (!source)
    return std::nullopt;
  auto body = source->body();
  if (body.contains("/*") || body.contains("//") || body.contains('\\'))
    return std::nullopt;
  return source;
}
} // namespace

std::string text(const ASTContext &ctx, const Expr *expr) {
  return Lexer::getSourceText(
             CharSourceRange::getTokenRange(expr->getSourceRange()),
             ctx.getSourceManager(), ctx.getLangOpts())
      .str();
}

DeclarationRange declaration(const VarDecl *var, const DeclStmt *stmt,
                             const Expr *rhs) {
  if (!stmt->isSingleDecl() || var->getInitStyle() != VarDecl::CInit ||
      rhs->getBeginLoc().isMacroID() || rhs->getEndLoc().isMacroID())
    return {};
  auto source = declarationTokens(var, stmt->getSourceRange());
  if (!source || !source->body().ends_with(";"))
    return {};
  auto prefix = source->buffer.take_front(source->range.start);
  auto newline = prefix.rfind('\n');
  if (!prefix.substr(newline == llvm::StringRef::npos ? 0 : newline + 1)
           .trim()
           .empty())
    return {};
  auto body = source->body().drop_back();
  if (!body.contains('=') ||
      body.split('=').second.trim() != text(var->getASTContext(), rhs))
    return {};
  return source->range;
}

DeclarationRange loopVariable(const VarDecl *var, const CXXForRangeStmt *loop) {
  if (loop->getForLoc().isMacroID() || !var->getIdentifier())
    return {};
  auto source =
      declarationTokens(var, {var->getBeginLoc(), loop->getColonLoc()});
  if (!source || !source->body().ends_with(":"))
    return {};
  // Keep the whitespace and colon, and reject any intervening tokens.
  auto body = source->body().drop_back().rtrim();
  if (body.contains('#') || !body.ends_with(var->getName()))
    return {};
  auto &sm = var->getASTContext().getSourceManager();
  auto end = source->range.start + body.size();
  if (sm.getFileOffset(var->getLocation()) != end - var->getName().size())
    return {};
  source->range.end = end;
  return source->range;
}

DeclarationRange getArgument(const VarDecl *var, const CXXMemberCallExpr *get,
                             const graph::CopySite &site) {
  auto source = spelling(var, get->getSourceRange());
  if (!source || source->range.file != site.edit.file ||
      source->body() != site.variable + ".get()")
    return {};
  return source->range;
}
} // namespace lifegraph::core::copy_ranges
