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
  case Kind::Local:
    return "local";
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
  case PoolAction::At:
    return "at";
  case PoolAction::Replace:
    return "replace";
  case PoolAction::ReplaceBack:
    return "replace_back";
  }
  throw std::invalid_argument("Invalid IR pool action");
}

struct EncodeOperation {
  Json operator()(const Allocate &op) const {
    Json order = Json::array();
    for (const auto &[field, kind] : op.memberOrder)
      order.push_back({field, kindName(kind)});
    return {{"op", "allocate"},
            {"dst", op.dst},
            {"size", op.size},
            {"alignment", op.alignment},
            {"array", op.array},
            {"separate", op.separate},
            {"initialized", op.initialized},
            {"member_order", std::move(order)},
            {"finalizer", op.finalizer}};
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
    return {{"op", "field_load"}, {"dst", op.dst},
            {"base", op.base},    {"field", op.field},
            {"move", op.move},    {"stored", kindName(op.stored)}};
  }
  Json operator()(const FieldStore &op) const {
    return {{"op", "field_store"},      {"base", op.base},
            {"field", op.field},        {"src", op.src},
            {"move", op.move},          {"cleanup", op.cleanup},
            {"kind", kindName(op.kind)}};
  }
  Json operator()(const PoolOp &op) const {
    return {{"op", "pool"},
            {"pool", op.pool},
            {"action", actionName(op.action)},
            {"value", op.value},
            {"index", op.index},
            {"move", op.move}};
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
    return {{"op", "release"},
            {"slot", op.slot},
            {"automatic", op.automatic},
            {"uninitialized", op.uninitialized}};
  }
  Json operator()(const Destroy &op) const {
    return {{"op", "destroy"}, {"slot", op.slot}, {"array", op.array}};
  }
  Json operator()(const Access &op) const {
    return {{"op", "access"}, {"slot", op.slot}};
  }
  Json operator()(const Call &op) const {
    return {{"op", "call"},
            {"callee", op.callee},
            {"dst", op.dst},
            {"args", op.args},
            {"bool_args", op.boolArgs},
            {"skip_null", op.skipNull}};
  }
  Json operator()(const Return &op) const {
    return {{"op", "return"}, {"src", op.src}};
  }
  Json operator()(const UnknownEffect &op) const {
    return {{"op", "unknown_effect"},
            {"reason", op.reason},
            {"definition", op.definition}};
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
    if (op.cleanup && (!op.src.empty() || op.move))
      reject("invalid cleanup effect");
    kindName(op.kind);
  }
  void operator()(const PoolOp &op) const {
    slot(op.pool);
    if (fn.slots.at(op.pool).kind != Kind::Pool)
      reject("expected pool slot");
    actionName(op.action);
    if (op.reads() || op.action == PoolAction::Push ||
        (op.replaces() && !op.value.empty())) {
      slot(op.value);
      auto k = fn.slots.at(op.value).kind;
      if (k != Kind::Shared && !(op.reads() && k == Kind::Raw))
        reject("invalid pool value");
    } else if (!op.value.empty())
      reject("unexpected pool value");
    if (op.move && (op.reads() || op.value.empty()))
      reject("invalid pool move");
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
    for (const auto &[index, _] : op.boolArgs)
      if (index >= op.args.size() || !op.args[index].empty())
        reject("invalid Boolean argument");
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
      if (var.invariantBool && (var.kind != Kind::Scalar || var.reference))
        reject("invalid immutable Boolean");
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
      if (!block.condition.empty() && block.successors.size() != 2)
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
                 {"reference", variable.reference},
                 {"observes_type", variable.observesType},
                 {"invariant_bool", variable.invariantBool},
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
          {"record", function.record},
          {"constructing", function.constructing},
          {"destroying", function.destroying},
          {"params", function.params},
          {"entry", function.entry},
          {"slots", std::move(slots)},
          {"blocks", std::move(blocks)}};
}

void linkInto(Program &program, std::vector<Function> definitions,
              ConflictPolicy policy) {
  for (auto &fn : definitions) {
    Validator{fn}.validate();
    const auto id = fn.id;
    auto [existing, inserted] =
        program.functions.try_emplace(id, std::move(fn));
    // try_emplace leaves fn intact on a duplicate. Compare the entire exported
    // definition, including source sites used to identify proposed rewrites.
    if (inserted)
      continue;
    auto &prior = existing->second;
    if (program.conflicts.contains(id) && prior.location == fn.location)
      continue;
    if (encode(prior) == encode(fn))
      continue;
    if (policy == ConflictPolicy::Reject || prior.location.empty() ||
        prior.location != fn.location)
      throw std::invalid_argument("Conflicting IR definitions for " + id);
    // Neither lowering can stand in for the other. Replace the whole
    // body, including optimization sites, with an explicit barrier.
    program.conflicts.insert(id);
    Function unknown;
    unknown.id = id;
    unknown.name = prior.name;
    unknown.location = prior.location;
    if (prior.record == fn.record && prior.constructing == fn.constructing &&
        prior.destroying == fn.destroying) {
      unknown.record = prior.record;
      unknown.constructing = prior.constructing;
      unknown.destroying = prior.destroying;
    }
    unknown.blocks[0].instructions.push_back(
        {prior.location,
         UnknownEffect{"conflicting translation-unit definitions", true}});
    prior = std::move(unknown);
  }
}

Program link(std::vector<Function> definitions) {
  Program program;
  linkInto(program, std::move(definitions));
  return program;
}

} // namespace lifegraph::core
