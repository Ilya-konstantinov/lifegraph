#pragma once
#include "lifegraph/core/ir.hpp"
#include <clang/AST/Attr.h>
#include <clang/AST/ExprCXX.h>
#include <clang/Analysis/CFG.h>
#include <optional>
#include <unordered_map>

namespace lifegraph::core::lowering {
using namespace clang;
struct Unsupported {
  std::string why;
};
void require(bool ok, const char *message);
const Expr *strip(const Expr *e);
bool owner(Kind k);
bool standard(const FunctionDecl *fn, llvm::StringRef name);

class Lowering {
  ASTContext &ctx;
  const Options &options;
  const std::string &source;
  Function f;
  Slot receiver;
  const CXXRecordDecl *specialRecord{};
  Block *block{};
  std::unordered_map<const VarDecl *, Slot> variables;
  std::unordered_map<const VarDecl *, Slot> reserved;
  unsigned nextSlot = 0;
  std::vector<Slot> temporaries;
  std::string location(SourceLocation loc) const;
  std::string identity(const NamedDecl *decl) const;
  Kind kind(QualType t) const;
  Slot fresh(std::string name, Kind k);
  bool poolType(QualType t) const;
  Slot slot(const VarDecl *v);
  Slot ref(const Expr *expr);
  Kind mode(const Slot &s) const;
  Slot handle(const Expr *expr);
  void emit(const Stmt *s, Operation op);
  Slot temporary(Kind k);
  void cleanup(const Stmt *site);
  Slot pointer(const Expr *expr);
  Slot address(const Expr *expr);
  Kind parameterType(QualType t) const;
  void parameters(const FunctionDecl *fn, llvm::ArrayRef<const Expr *> args,
                  Call &op);
  void initializeMember(const CXXCtorInitializer *init);
  MemberOrder memberOrder(QualType type) const;
  void allocateNew(const CXXNewExpr *expr, const Slot &dst);
  void deletePointer(const CXXDeleteExpr *expr);
  void factory(const CallExpr *c, QualType type, const Slot &dst);
  void localObject(const VarDecl *v, const Slot &dst);
  void construct(const CXXConstructExpr *ctor, const Slot &object);
  void destruction(const VarDecl *v, const Stmt *site);
  bool libraryValue(QualType t) const;
  bool libraryGuard(QualType t) const;
  void initializeGuard(const VarDecl *v, const Slot &dst);
  bool libraryView(QualType t) const;
  Slot viewSource(const Expr *e);
  bool viewIndex(const CXXOperatorCallExpr *op);
  bool libraryCall(const CXXMemberCallExpr *m);
  void libraryInit(QualType type, const Expr *e) const;
  void destroyRecord(const CXXRecordDecl *, const Slot &, const Stmt *);
  void baseDestruction(const CFGBaseDtor &, const Stmt *);
  void validateSpecial(const CXXMethodDecl *method);
  void borrow(const Expr *site, const Slot &dst, const Expr *object);
  Slot pointee(const Expr *object);
  Slot base(const MemberExpr *m);
  Kind fieldKind(const MemberExpr *m) const;
  void store(const Expr *lhs, const Expr *rhs);
  bool condition(const Expr *cond);
  void scalar(const Expr *expr);
  void call(const CallExpr *c, Slot dst);
  void allocationInitializer(const Expr *expr);
  void factoryObject(QualType object, unsigned args,
                     bool valueInit = true) const;
  std::optional<PoolOp> poolElement(const Expr *e);
  void poolMutation(const CXXMemberCallExpr *m);
  void assign(Slot dst, const Expr *expr);
  void lifetime(const CFGElement &element, const Stmt *&site);
  void statement(const Stmt *s);
  void lowerBlock(const CFGBlock &b);

public:
  Lowering(ASTContext &ctx, const Options &opts, const std::string &source)
      : ctx(ctx), options(opts), source(source) {}
  Function run(const FunctionDecl *fn);
};
} // namespace lifegraph::core::lowering
