#include "lifegraph/core/link.hpp"

#include <stdexcept>
#include <utility>

namespace lifegraph::core {
namespace {

using Json = nlohmann::json;

const char *kindName(Kind kind) {
  switch (kind) {
  case Kind::Shared:
    return "shared";
  case Kind::Unique:
    return "unique";
  case Kind::Raw:
    return "raw";
  case Kind::Scalar:
    return "scalar";
  case Kind::Void:
    return "void";
  }
  throw std::invalid_argument("Invalid IR variable kind");
}

struct EncodeOperation {
  Json operator()(const Allocate &op) const {
    return {{"op", "allocate"},
            {"dst", op.dst},
            {"size", op.size},
            {"alignment", op.alignment}};
  }
  Json operator()(const Acquire &op) const {
    return {{"op", "acquire"}, {"dst", op.dst}, {"src", op.src}};
  }
  Json operator()(const Borrow &op) const {
    return {{"op", "borrow"}, {"dst", op.dst}, {"src", op.src}};
  }
  Json operator()(const Transfer &op) const {
    return {{"op", "transfer"}, {"dst", op.dst}, {"src", op.src}};
  }
  Json operator()(const Release &op) const {
    return {{"op", "release"}, {"slot", op.slot}};
  }
  Json operator()(const Destroy &op) const {
    return {{"op", "destroy"}, {"slot", op.slot}};
  }
  Json operator()(const Access &op) const {
    return {{"op", "access"}, {"slot", op.slot}};
  }
  Json operator()(const Call &op) const {
    return {{"op", "call"},
            {"callee", op.callee},
            {"dst", op.dst},
            {"args", op.args}};
  }
  Json operator()(const Return &op) const {
    return {{"op", "return"}, {"src", op.src}};
  }
  Json operator()(const UnknownEffect &op) const {
    return {{"op", "unknown_effect"}, {"reason", op.reason}};
  }
};

struct Validator {
  const Function &fn;

  [[noreturn]] void reject(const std::string &reason) const {
    throw std::invalid_argument("Invalid IR in " + fn.id + ": " + reason);
  }

  void slot(const Slot &id) const {
    if (!fn.slots.contains(id))
      reject("undeclared slot '" + id + "'");
  }

  void operator()(const Allocate &op) const { slot(op.dst); }
  void operator()(const Acquire &op) const {
    slot(op.dst);
    slot(op.src);
  }
  void operator()(const Borrow &op) const {
    slot(op.dst);
    slot(op.src);
  }
  void operator()(const Transfer &op) const {
    slot(op.dst);
    slot(op.src);
  }
  void operator()(const Release &op) const { slot(op.slot); }
  void operator()(const Destroy &op) const { slot(op.slot); }
  void operator()(const Access &op) const { slot(op.slot); }
  void operator()(const Call &op) const {
    if (op.callee.empty())
      reject("empty callee ID");
    if (!op.dst.empty())
      slot(op.dst);
    // Empty arguments preserve the position of untracked scalar values.
    for (const auto &arg : op.args)
      if (!arg.empty())
        slot(arg);
  }
  void operator()(const Return &op) const {
    if (!op.src.empty())
      slot(op.src);
  }
  void operator()(const UnknownEffect &op) const {
    if (op.reason.empty())
      reject("missing reason for unknown effect");
  }

  void validate() const {
    if (fn.id.empty())
      reject("empty function ID");
    kindName(fn.result);
    for (const auto &[id, var] : fn.slots) {
      if (id.empty() || var.kind == Kind::Void)
        reject("invalid slot '" + id + "'");
      kindName(var.kind);
    }
    std::set<Slot> seen;
    for (const auto &param : fn.params) {
      slot(param);
      if (!seen.insert(param).second)
        reject("duplicate parameter slot '" + param + "'");
    }
    if (!fn.blocks.contains(fn.entry))
      reject("missing entry block " + std::to_string(fn.entry));
    // Check unreachable blocks too. Cycles are valid graphs even when the
    // analysis cannot finish interpreting them within its budget.
    for (const auto &[id, block] : fn.blocks) {
      if (block.successors.size() > 2 ||
          (!block.condition.empty() && block.successors.size() != 2))
        reject("invalid branch in block " + std::to_string(id));
      if (!block.condition.empty())
        slot(block.condition);
      for (auto target : block.successors)
        if (!fn.blocks.contains(target))
          reject("missing successor block " + std::to_string(target));
      for (const auto &instruction : block.instructions)
        std::visit(*this, instruction.op);
    }
  }
};

} // namespace

nlohmann::json encode(const Function &function) {
  Json slots = Json::object();
  for (const auto &[id, variable] : function.slots)
    slots[id] = {{"name", variable.name}, {"kind", kindName(variable.kind)}};

  Json blocks = Json::array();
  for (const auto &[id, block] : function.blocks) {
    Json instructions = Json::array();
    for (const auto &instruction : block.instructions) {
      auto row = std::visit(EncodeOperation{}, instruction.op);
      row["location"] = instruction.location;
      instructions.push_back(std::move(row));
    }
    blocks.push_back({{"id", id},
                      {"condition", block.condition},
                      {"successors", block.successors},
                      {"instructions", std::move(instructions)}});
  }
  return {{"id", function.id},
          {"name", function.name},
          {"location", function.location},
          {"result", kindName(function.result)},
          {"params", function.params},
          {"entry", function.entry},
          {"slots", std::move(slots)},
          {"blocks", std::move(blocks)}};
}

void linkInto(Program &program, std::vector<Function> definitions) {
  for (auto &fn : definitions) {
    Validator{fn}.validate();
    const auto id = fn.id;
    auto [existing, inserted] =
        program.functions.try_emplace(id, std::move(fn));
    // try_emplace leaves fn intact on a duplicate. Compare the entire exported
    // definition, including source sites used to identify proposed rewrites.
    if (!inserted && encode(existing->second) != encode(fn))
      throw std::invalid_argument("Conflicting IR definitions for " + id);
  }
}

Program link(std::vector<Function> definitions) {
  Program program;
  linkInto(program, std::move(definitions));
  return program;
}

} // namespace lifegraph::core
