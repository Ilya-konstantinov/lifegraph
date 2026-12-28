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
enum class Kind { Shared, Weak, Unique, Raw, Pool, Scalar, Void };
struct Allocate {
  Slot dst;
  std::uint64_t size = 0, alignment = 0; // zero for non-placeable storage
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
}; // absent fields of zero-initialized objects read as null
struct FieldStore {
  Slot base;
  std::string field;
  Slot src; // empty for reset
  Kind kind;
};
enum class PoolAction { Push, Clear, Pop, Back };
struct PoolOp {
  Slot pool;
  PoolAction action;
  Slot value; // shared source for Push, shared destination for Back, else empty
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
}; // reset a handle, including empty
struct Destroy {
  Slot slot;
}; // explicit delete
struct Access {
  Slot slot;
};
struct Call {
  Slot dst;
  std::string callee;
  std::vector<Slot> args;
};
struct Return {
  Slot src;
}; // save return value, continue through CFG cleanup
struct UnknownEffect {
  std::string reason;
};
using Operation =
    std::variant<Allocate, Acquire, Borrow, Transfer, Release, Destroy, Access,
                 Call, Return, UnknownEffect, Weaken, Lock, Alias, FieldLoad,
                 FieldStore, PoolOp>;
struct Instruction {
  std::string location;
  Operation op;
};
struct Block {
  std::vector<Instruction> instructions;
  std::vector<BlockId> successors;
  Slot condition; // optional pointer truth test, successors true then false
};
struct Variable {
  std::string name;
  Kind kind;
  bool root = false;
};
struct Function {
  std::string id, name, location;
  Kind result = Kind::Void;
  std::map<Slot, Variable> slots;
  std::vector<Slot> params;
  BlockId entry = 0;
  std::map<BlockId, Block> blocks;
};
struct Program {
  std::map<std::string, Function> functions;
};
struct Options {
  std::set<std::string> sharedTypes;
};
} // namespace lifegraph::core
