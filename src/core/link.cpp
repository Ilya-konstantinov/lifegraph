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
  case Kind::Weak:
    return "weak";
  case Kind::Unique:
    return "unique";
  case Kind::Raw:
    return "raw";
  case Kind::Pool:
    return "pool";
  case Kind::Scalar:
    return "scalar";
  case Kind::Void:
    return "void";
  }
  throw std::invalid_argument("Invalid IR variable kind");
}

const char *actionName(PoolAction action) {
  switch (action) {
  case PoolAction::Push:
    return "push";
  case PoolAction::Clear:
    return "clear";
  case PoolAction::Pop:
    return "pop";
  case PoolAction::Back:
    return "back";
  }
  throw std::invalid_argument("Invalid IR pool action");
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
  Json operator()(const Weaken &op) const {
    return {{"op", "weaken"}, {"dst", op.dst}, {"src", op.src}};
  }
  Json operator()(const Lock &op) const {
    return {{"op", "lock"}, {"dst", op.dst}, {"src", op.src}};
  }
  Json operator()(const Alias &op) const {
    return {{"op", "alias"},
            {"dst", op.dst},
            {"owner", op.owner},
            {"target", op.target}};
  }
  Json operator()(const FieldLoad &op) const {
    return {{"op", "field_load"},
            {"dst", op.dst},
            {"base", op.base},
            {"field", op.field},
            {"stored", kindName(op.stored)}};
  }
  Json operator()(const FieldStore &op) const {
    return {{"op", "field_store"},
            {"base", op.base},
            {"field", op.field},
            {"src", op.src},
            {"kind", kindName(op.kind)}};
  }
  Json operator()(const PoolOp &op) const {
    return {{"op", "pool"},
            {"pool", op.pool},
            {"action", actionName(op.action)},
            {"value", op.value}};
  }
  Json operator()(const Borrow &op) const {
    return {{"op", "borrow"},
            {"dst", op.dst},
            {"src", op.src},
            {"member", op.member}};
  }
  Json operator()(const Transfer &op) const {
    return {{"op", "transfer"}, {"dst", op.dst}, {"src", op.src}};
  }
  Json operator()(const Release &op) const {
    return {{"op", "release"}, {"slot", op.slot}, {"automatic", op.automatic}};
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
  void operator()(const Weaken &op) const {
    slot(op.dst);
    slot(op.src);
  }
  void operator()(const Lock &op) const {
    slot(op.dst);
    slot(op.src);
  }
  void operator()(const Alias &op) const {
    slot(op.dst);
    slot(op.owner);
    slot(op.target);
  }
  void operator()(const FieldLoad &op) const {
    slot(op.dst);
    slot(op.base);
    if (op.field.empty())
      reject("empty field ID");
  }
  void operator()(const FieldStore &op) const {
    slot(op.base);
    if (!op.src.empty())
      slot(op.src);
    if (op.field.empty() || op.kind == Kind::Void)
      reject("invalid field store");
    kindName(op.kind);
  }
  void operator()(const PoolOp &op) const {
    slot(op.pool);
    if (fn.slots.at(op.pool).kind != Kind::Pool)
      reject("expected pool slot");
    actionName(op.action);
    if (op.action == PoolAction::Push || op.action == PoolAction::Back) {
      slot(op.value);
      if (fn.slots.at(op.value).kind != Kind::Shared)
        reject("expected shared pool value");
    } else if (!op.value.empty())
      reject("unexpected pool value");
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
    slots[id] = {{"name", variable.name},
                 {"kind", kindName(variable.kind)},
                 {"root", variable.root}};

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
