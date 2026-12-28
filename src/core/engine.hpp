#pragma once
#include "execution.hpp"
#include "lifegraph/core/liveness.hpp"
#include <stdexcept>
#include <utility>

// Private state of one entry replay. The linked Program and the selected
// policies stay immutable across the entire worklist exploration.
namespace lifegraph::core::detail::interpreter {
struct Unsupported : std::runtime_error {
  StopStage stage;
  Unsupported(const std::string &reason, StopStage stage)
      : std::runtime_error(reason), stage(stage) {}
};
inline void require(bool ok, const std::string &why,
                    StopStage stage = StopStage::Execution) {
  if (!ok)
    throw Unsupported(why, stage);
}
inline bool owner(Kind k) { return k == Kind::Shared || k == Kind::Unique; }
using domain::Change;
using domain::Control;
using domain::Disjunction;
using domain::Fields;
using domain::Memory;
using domain::Object;
using domain::Objects;
using domain::Predicate;
using domain::Predicates;
using domain::Value;
struct Frame {
  const Function *fn;
  BlockId block;
  std::size_t next = 0;
  std::map<Slot, Value> values;

  std::size_t pathBase = 0;
  Slot destination;
  Value result;
  Object finalizing;
  Predicates predicates;
  explicit Frame(const Function &f) : fn(&f), block(f.entry) {}
  Kind kind(const Slot &s) const { return fn->slots.at(s).kind; }
  Value read(const Slot &s) const {
    require(values.contains(s), "uninitialized slot " + s);
    return values.at(s);
  }
};
struct State {
  std::vector<Frame> stack;
  Objects manual, external;
  Fields fields;
  bool touched = false;
  bool finalCleanup = false;
  std::vector<std::string> path;
  unsigned allocations = 0;
  Frame &frame() { return stack.back(); }
  bool failed = false;
};

class Engine {
  const Program &program;
  const Sites &candidates, &borrowed;
  const Policy &policy;
  Run out;
  std::string location;
  unsigned steps = 0, splits = 0, failures = 0;
  std::size_t cells = 0;
  std::vector<State> pending;
  std::map<Control, Disjunction> reached;
  std::map<const Function *, LiveSlots> liveness;
  std::map<const Function *, std::map<BlockId, BlockId>> classes;
  std::map<BlockId, bool> repeats;
  std::map<BlockId, std::size_t> finalReleases;
  std::size_t stateCells = 0;
  std::map<std::string, std::string> names;
  std::set<std::string> coallocated, arrays, initialized;
  std::map<std::string, std::string> finalizers;
  std::map<std::string, Function> memberCleanups;

  bool discover(State &s);
  void jump(State &s, BlockId dst);
  void assume(State &s, const std::string &symbol, bool truth);
  void explore(State &s);
  Objects live(const State &s, bool record = false);
  bool promotable(const State &s, const Object &object);
  void finalize(State &s, const Object &object);
  void checkpoint(State &s);
  void write(State &s, const Slot &dst, Value v);
  void observe(State &s, const Object &object, const std::string &action,
               bool valid);
  void apply(State &s, const Allocate &x);
  void load(State &s, const Slot &dst, Value v);
  void apply(State &s, const Acquire &x);
  void apply(State &s, const PoolOp &x);
  void apply(State &s, const Alias &x);
  void apply(State &s, const Weaken &x);
  void apply(State &s, const Lock &x);
  void apply(State &s, const Borrow &x);
  void apply(State &s, const Transfer &x);
  void apply(State &s, const Release &x);
  void apply(State &s, const Destroy &x);
  void apply(State &s, const Access &x);
  Object base(State &s, const Slot &slot);
  bool incoming(const Object &obj) const;
  void apply(State &s, const FieldLoad &x);
  FieldStore releaseStep(const Frame &f, const FieldStore &step);
  void apply(State &s, const FieldStore &input);
  void apply(State &, const UnknownEffect &x);
  void apply(State &s, const Return &x);
  void apply(State &s, const Call &x);
  void finish(State &s);

public:
  Engine(const Program &p, const Sites &opts, const Sites &removed,
         const Policy &changes)
      : program(p), candidates(opts), borrowed(removed), policy(changes) {}
  Run run(const Function &entry);
};
} // namespace lifegraph::core::detail::interpreter
