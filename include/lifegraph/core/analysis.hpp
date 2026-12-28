#pragma once
#include "lifegraph/core/ir.hpp"
#include "lifegraph/core/placement.hpp"
#include "lifegraph/core/selection.hpp"
#include "lifegraph/graph/model.hpp"
#include <optional>

namespace lifegraph::core {
enum class Status { Live, Conditional, Invalid, Maybe, Unknown };

struct Observation {
  std::string location, action, object;
  bool live;
  std::vector<std::string> path;
  bool operator==(const Observation &) const = default;
};
// One reached obstacle per incomplete entry. Later obstacles are unknown.
enum class StopStage { Definition, Operation, Link, Input, Execution, Budget };
struct Stop {
  StopStage stage;
  std::string location, detail;
  std::vector<std::string> frames;
};

struct Finding {
  Status status = Status::Unknown;
  std::string reason;
  unsigned paths = 0; // representative terminal states and failures
  unsigned states = 0, merged = 0, mergedBlocks = 0, refined = 0;
  std::size_t maxAlternatives = 0, forgotten = 0;
  std::vector<Observation> observations;
  std::map<Slot, Sites> pointsTo;
  Layouts layouts;
  Conflicts conflicts;
  Placement placement;
  std::vector<graph::Snapshot> outcomes, snapshots;
  std::map<Slot, Sites> controls;
  Sites inputFields, fieldsUsed, sharedStores;
  Sites nonnullSuffices;
  std::set<MemberOrder> releaseOrders;
  std::optional<Stop> stop = {};
};
struct FieldPlan {
  Sites weaken, entries, excluded, unresolved;
  std::string reason = "No modeled strong cycle at exit", witness;
  std::map<std::string, std::string> blocked;
  std::size_t replays = 0;
};
struct Result {
  FieldPlan fieldPlan, borrowPlan;
  std::map<std::string, Finding> findings;
  std::map<std::string, std::string> labels;
  Constraints requirements;
  Selection selection;
  bool replayed = false;
  std::string reason;
};

// An empty root selects every defined entry. The plan is scoped to these
// entries.
Result analyze(const Program &program, const std::string &root = {});
} // namespace lifegraph::core
