#pragma once
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <variant>
#include <vector>

namespace lifegraph::core {
using Slot = std::string; // declaration identity within a function
using BlockId = unsigned;
enum class Kind { Shared, Weak, Unique, Raw, Pool, Local, Scalar, Void };
using MemberOrder = std::vector<std::pair<std::string, Kind>>;
struct Allocate {
  Slot dst;
  std::uint64_t size = 0, alignment = 0; // zero for non-placeable storage
  bool array = false;
  bool separate = false;    // raw new supplied to an owning constructor
  bool initialized = false; // initialized raw allocation
  MemberOrder memberOrder = {};
  std::string finalizer = {}; // optional C++ destructor at last release
}; // fresh object, ownership follows destination kind
struct Acquire {
  Slot dst, src;
}; // shared copy
struct Weaken {
  Slot dst, src;
}; // create or copy a weak handle
struct Lock {
  Slot dst, src;
}; // promote a live weak handle, otherwise yield an empty shared handle
struct Alias {
  Slot dst, owner, target;
}; // share owner's control block while pointing at the raw target
struct FieldLoad {
  Slot dst, base;
  std::string field;
  Kind stored = Kind::Void; // explicit when projecting an owner as a borrow
  bool move = false;
}; // absent fields of zero-initialized objects read as null
struct FieldStore {
  Slot base;
  std::string field;
  Slot src; // empty for reset
  Kind kind;
  bool move = false;
  bool cleanup = false; // implicit member destruction, never an explicit reset
};
enum class PoolAction { Push, Clear, Pop, Back, At, Replace, ReplaceBack };
struct PoolOp {
  Slot pool;
  PoolAction action;
  Slot value; // source for writes, destination for reads, empty to reset
  std::uint64_t index = 0;
  bool move = false;
  bool reads() const {
    return action == PoolAction::Back || action == PoolAction::At;
  }
  bool replaces() const {
    return action == PoolAction::Replace || action == PoolAction::ReplaceBack;
  }
};
struct Borrow {
  Slot dst, src;
  std::string member = {};
};
struct Transfer {
  Slot dst, src;
};
struct Release {
  Slot slot;
  bool automatic = false;
  bool uninitialized = false;
}; // reset a handle, including empty
struct Destroy {
  Slot slot;
  bool array = false;
}; // explicit delete
struct Access {
  Slot slot;
};
struct Call {
  Slot dst;
  std::string callee;
  // Owning by-value arguments are distinct materialized parameters.
  // Entry into the callee consumes them, including shared handles.
  std::vector<Slot> args;
  bool skipNull = false; // implicit destructor of a delete expression
  std::map<unsigned, bool> boolArgs = {};
};
struct Return {
  Slot src;
}; // save return value, continue through CFG cleanup
struct UnknownEffect {
  std::string reason;
  bool definition = false; // complete definition could not be lowered
};
using Operation =
    std::variant<Allocate, Acquire, Borrow, Transfer, Release, Destroy, Access,
                 Call, Return, UnknownEffect, Weaken, Lock, Alias, FieldLoad,
                 FieldStore, PoolOp>;
// Shared destinations of these operations can be analyzed uniformly.
// Callers still check the actual destination kind, including raw loads.
inline Slot copyDestination(const Operation &op) {
  if (auto *a = std::get_if<Acquire>(&op))
    return a->dst;
  if (auto *f = std::get_if<FieldLoad>(&op);
      f && !f->move && f->stored == Kind::Shared)
    return f->dst;
  if (auto *p = std::get_if<PoolOp>(&op); p && p->reads())
    return p->value;
  return {};
}
struct Instruction {
  std::string location;
  Operation op;
};
struct Block {
  std::vector<Instruction> instructions;
  std::vector<BlockId> successors;
  Slot condition; // optional pointer or invariant Boolean test, successors true
                  // then false
};
struct Variable {
  std::string name;
  Kind kind;
  bool root = false;
  bool reference = false;
  bool observesType = false;  // handle type inspected in an unevaluated operand
  bool invariantBool = false; // immutable by-value Boolean parameter
};
struct Function {
  std::string id, name, location;
  Kind result = Kind::Void;
  std::map<Slot, Variable> slots;
  std::vector<Slot> params;
  BlockId entry = 0;
  std::map<BlockId, Block> blocks;
  bool constructing = false, destroying = false;
  std::string record = {}; // declaring type for an instance method
};
struct Program {
  std::map<std::string, Function> functions;
  std::set<std::string> conflicts = {};
};
struct Options {
  std::set<std::string> sharedTypes;
};
} // namespace lifegraph::core
