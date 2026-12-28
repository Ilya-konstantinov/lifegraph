#pragma once
#include "lifegraph/core/ir.hpp"
#include <compare>
#include <cstddef>
#include <optional>

namespace lifegraph::core::domain {

// The site is observable in diagnostics and arena layouts. The generation
// distinguishes simultaneous instances and surviving aliases of dead objects.
struct Object {
  std::string site;
  unsigned generation = 0;
  bool empty() const { return site.empty(); }
  std::string label() const;
  auto operator<=>(const Object &) const = default;
};
using Objects = std::set<Object>;

struct Value {
  Object object;
  Kind kind = Kind::Void;
  std::string candidate;
  // Aliasing handles can designate an address independently of ownership.
  // An engaged, empty Object explicitly denotes an absent owner.
  std::optional<Object> managed = std::nullopt;
  std::string member = {};
  std::string address() const {
    return member.empty() ? object.label() : object.label() + "." + member;
  }
  Object control() const { return managed.value_or(object); }
  auto operator<=>(const Value &) const = default;
};
using Fields = std::map<Object, std::map<std::string, Value>>;
struct Position {
  std::string function;
  BlockId block;
  std::size_t next;
  Slot destination;
  auto operator<=>(const Position &) const = default;
};
using Control = std::vector<Position>;

struct Predicate {
  std::string symbol;
  std::optional<bool> truth = {};
  auto operator<=>(const Predicate &) const = default;
};
using Predicates = std::map<Slot, Predicate>;

struct Environment {
  std::map<Slot, Value> slots;
  Value result;
  Object finalizing = {};
  Predicates predicates = {};
  auto operator<=>(const Environment &) const = default;
};
struct Memory {
  std::vector<Environment> frames;
  Objects manual, external;
  Fields fields;
  auto operator<=>(const Memory &) const = default;
};

// Normalize generation names by following declarations and named fields.
// Disconnected heap components may retain distinct representatives.
Memory canonical(Memory memory);

enum class Change { Covered, Added, Overflow };

// Bounded disjunction. Bottom is empty, top covers every heap. A join that
// loses precision to top must invalidate optimization for this entry.
class Disjunction {
  std::set<Memory> alternatives;
  bool unknown = false;

public:
  static constexpr std::size_t limit = 128;
  bool top() const { return unknown; }
  std::size_t size() const { return alternatives.size(); }
  bool contains(const Memory &) const;
  Change join(Memory);
  Change join(const Disjunction &);
};
} // namespace lifegraph::core::domain
