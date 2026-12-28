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
enum class Kind { Shared, Unique, Raw, Scalar, Void };
struct Allocate {
  Slot dst;
  std::uint64_t size = 0, alignment = 0; // zero for non-placeable storage
}; // fresh object, ownership follows destination kind
struct Acquire {
  Slot dst, src;
}; // shared copy
struct Borrow {
  Slot dst, src;
};
struct Transfer {
  Slot dst, src;
};
struct Release {
  Slot slot;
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
using Operation = std::variant<Allocate, Acquire, Borrow, Transfer, Release,
                               Destroy, Access, Call, Return, UnknownEffect>;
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
