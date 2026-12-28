#include "lowering.hpp"

namespace lifegraph::core::lowering {

void Lowering::call(const CallExpr *c, Slot dst) {
  auto *target = c->getDirectCallee();
  require(target && !target->isVariadic() &&
              target->getNumParams() == c->getNumArgs(),
          "indirect or unsupported call");
  auto k = kind(target->getReturnType());
  require(dst.empty() ? k == Kind::Void : mode(dst) == k,
          "unsupported call result");
  if (auto *m = dyn_cast<CXXMemberCallExpr>(c); m && libraryCall(m))
    return;
  Call op{dst, identity(target), {}};
  if (auto *method = dyn_cast<CXXMethodDecl>(target);
      method && !method->isStatic()) {
    auto *member = dyn_cast<CXXMemberCallExpr>(c);
    require(member && (!method->isVirtual() || method->hasAttr<FinalAttr>() ||
                       method->getParent()->hasAttr<FinalAttr>()),
            "unresolved virtual dispatch");
    auto *object = strip(member->getImplicitObjectArgument());
    Slot address;
    if (auto *arrow = dyn_cast<CXXOperatorCallExpr>(object);
        arrow && arrow->getOperator() == OO_Arrow && arrow->getNumArgs() == 1) {
      address = temporary(Kind::Raw);
      borrow(c, address, arrow->getArg(0));
    } else
      address = object->getType()->isPointerType() ? pointer(object)
                                                   : this->address(object);
    require(mode(address) == Kind::Raw, "expected pointer receiver");
    emit(c, Access{address});
    op.args.push_back(address);
  }
  llvm::SmallVector<const Expr *, 8> expressions(c->arg_begin(), c->arg_end());
  parameters(target, expressions, op);
  emit(c, std::move(op));
}

void Lowering::parameters(const FunctionDecl *target,
                          llvm::ArrayRef<const Expr *> args, Call &op) {
  require(!target->isVariadic() && target->getNumParams() == args.size(),
          "argument shape");
  const auto start = block->instructions.size();
  unsigned evaluated = 0;
  for (unsigned i = 0; i < args.size(); ++i) {
    auto *arg = strip(args[i]);
    auto type = target->getParamDecl(i)->getType();
    auto expected = parameterType(type);
    if (!isa<IntegerLiteral, FloatingLiteral, CharacterLiteral,
             CXXBoolLiteralExpr, CXXNullPtrLiteralExpr, DeclRefExpr>(arg))
      ++evaluated;
    if (libraryView(type)) {
      op.args.push_back(viewSource(arg));
    } else if (type->isLValueReferenceType()) {
      if (expected == Kind::Raw) {
        auto src = address(arg);
        require(mode(src) == Kind::Raw, "unsupported reference binding");
        emit(arg, Access{src});
        op.args.push_back(src);
      } else {
        require(isa<DeclRefExpr>(arg), "unstable owner reference");
        auto src = ref(arg);
        require(mode(src) == expected, "owner reference mismatch");
        op.args.push_back(src);
      }
    } else if (owner(expected) || expected == Kind::Weak) {
      // A by-value parameter is one object. Keep its evaluated value in a
      // separate slot until all arguments have been evaluated, then transfer
      // that slot to the callee. A field copy must not leave a caller pin.
      auto temp = temporary(expected);
      assign(temp, arg);
      op.args.push_back(temp);
    } else if (expected == Kind::Scalar) {
      scalar(arg);
      Slot copied;
      if (type->isBooleanType()) {
        if (auto *constant = dyn_cast<CXXBoolLiteralExpr>(arg))
          op.boolArgs.emplace(static_cast<unsigned>(op.args.size()),
                              constant->getValue());
        else if (auto *decl = dyn_cast<DeclRefExpr>(arg);
                 decl && isa<ParmVarDecl>(decl->getDecl())) {
          auto s = ref(arg);
          if (f.slots.at(s).invariantBool)
            copied = s;
        }
      }
      op.args.push_back(std::move(copied));
    } else if (expected == Kind::Raw) {
      // Snapshot every by-value pointer before entering the callee. A
      // direct pointer and the result of handle.get() then have the same
      // argument lifetime, including in the rebuilt source.
      auto temp = temporary(Kind::Raw);
      assign(temp, arg);
      op.args.push_back(temp);
    } else if (isa<DeclRefExpr>(arg)) {
      auto s = ref(arg);
      require(mode(s) == expected, "argument mode mismatch");
      op.args.push_back(s);
    } else
      throw Unsupported{"unmodeled argument"};
  }
  // Argument order is unspecified. A nested call or ownership transfer can
  // change what another evaluated argument sees (e.g. move(p), p.get()).
  if (evaluated && args.size() > 1) {
    for (auto i = start; i < block->instructions.size(); ++i) {
      const auto &effect = block->instructions[i].op;
      auto *load = std::get_if<FieldLoad>(&effect);
      if (std::holds_alternative<Call>(effect) ||
          std::holds_alternative<Transfer>(effect) ||
          (load && (mode(load->dst) == Kind::Unique || load->move))) {
        block->instructions.resize(start);
        throw Unsupported{"order-dependent arguments"};
      }
    }
  }
}

} // namespace lifegraph::core::lowering
