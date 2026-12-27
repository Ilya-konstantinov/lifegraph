// Disjunctive abstract interpretation of the loop-free memory IR.
// Each entry has a separate store. Allocation identity includes the call
// string and the lexical instruction index (two calls on one line remain
// distinct).
#include "lifegraph/memory/interpreter.hpp"
#include "lifegraph/memory/optimizer.hpp"
#include "lifegraph/memory/transfer.hpp"

#include <algorithm>
#include <cstddef>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace lifegraph::memory {
namespace {

using J = nlohmann::json;

struct Unsupported : std::runtime_error {
  using std::runtime_error::runtime_error;
};
void require(bool ok, const std::string &why) {
  if (!ok)
    throw Unsupported{why};
}
struct Value {
  std::string object, mode;
  bool strong() const {
    return (mode == "shared" || mode == "unique") && !object.empty();
  }
};
using Frame = std::map<std::string, Value>;
struct State {
  std::vector<Frame> stack;
  std::set<std::string> raw;
  bool failed = false, returned = false;
  Value result;
  std::vector<std::string> path;
  Value read(const std::string &id) const {
    auto &f = stack.back();
    require(f.contains(id), "unbound pointer: " + id);
    return f.at(id);
  }
  bool live(const std::string &obj) const {
    if (obj.empty())
      return false;
    if (raw.contains(obj))
      return true;
    for (auto &f : stack)
      for (auto &[_, v] : f)
        if (v.strong() && v.object == obj)
          return true;
    return false;
  }
};
using States = std::vector<State>;
std::string mode(const J &ir, const std::string &id) {
  return ir.at("modes").value(id, "");
}
struct Interpreter {
  const J &functions;
  J observations = J::array(), allocations = J::object();
  std::map<std::string, std::set<std::string>> points;
  std::set<std::set<std::string>> owners;
  std::map<std::string, std::string> candidates;
  std::set<std::string> excluded, borrowed;
  std::vector<std::vector<std::string>> live_objects;
  std::size_t snapshots = 0;
  int steps = 0, splits = 0;
  std::vector<std::string> stack;
  explicit Interpreter(const J &fs) : functions(fs) {}
  void snapshot(const State &s) {
    // Optimizations cannot rely on short-lived parameters in another frame.
    if (s.stack.size() != 1)
      return;
    std::map<std::string, std::set<std::string>> strong;
    for (auto &[id, v] : s.stack.front())
      if (v.strong())
        strong[v.object].insert(id);
    snapshots += strong.size();
    require(snapshots <= 100000, "snapshot budget");
    auto &objects = live_objects.emplace_back();
    for (auto &[object, slots] : strong) {
      owners.insert(slots);
      objects.push_back(object);
    }
  }
  void observe(State &s, const Value &v, const std::string &site,
               const std::string &at) {
    bool live = s.live(v.object);
    observations.push_back({{"site", site},
                            {"location", at},
                            {"object", v.object},
                            {"live", live},
                            {"path", s.path},
                            {"calls", stack}});
    s.failed |= !live;
  }
  void write(State &s, const std::string &key, Value v,
             const std::string &ctx) {
    if (key.empty())
      return;
    if (!v.object.empty())
      points[ctx + "/" + key].insert(v.object);
    s.stack.back()[key] = std::move(v);
  }
  States invoke(State s, const std::string &uid, const std::vector<Value> &args,
                const std::string &ctx) {
    require(stack.size() < 16 &&
                std::find(stack.begin(), stack.end(), uid) == stack.end(),
            "recursive call or call limit");
    require(functions.contains(uid), "missing callee: " + uid);
    auto &ir = functions.at(uid).at("memory_ir");
    require(!ir.is_null(), "unsupported callee: " + uid);
    auto &params = ir.at("params");
    require(params.size() == args.size(), "argument count");
    stack.push_back(uid);
    s.stack.emplace_back();
    for (std::size_t i = 0; i < args.size(); ++i) {
      std::string key = params[i];
      auto m = mode(ir, key);
      if (m == "scalar")
        continue;
      require(!m.empty() && args[i].mode == m, "unsupported pointer parameter");
      write(s, key, args[i], ctx);
    }
    auto states = block({std::move(s)}, ir, ir.at("body"), ctx, ctx);
    for (auto &st : states) {
      st.stack.pop_back();
      st.returned = false;
    }
    stack.pop_back();
    return states;
  }
  States block(States states, const J &ir, const J &body,
               const std::string &ctx, const std::string &prefix) {
    int index = 0;
    for (auto &e : body) {
      auto site = prefix + "." + std::to_string(index++);
      std::string op = e.at("op"), at = e.at("location"),
                  dst = e.value("dst", ""), src = e.value("src", "");
      States next;
      for (auto &s : states) {
        require(++steps <= 4096, "instruction budget");
        if (s.returned) {
          next.push_back(std::move(s));
          continue;
        }
        auto m = mode(ir, dst);
        require(op != "unknown",
                e.value("reason", "unknown effect") + " @ " + at);
        if (op == "if") {
          std::string test = e.value("test", "");
          bool known = !test.empty() && s.stack.back().contains(test);
          require(known || ++splits <= 127, "branch budget");
          for (bool side : {true, false}) {
            if (known && side != (!s.read(test).object.empty() ==
                                  e.value("polarity", true)))
              continue;
            std::string arm = side ? "then" : "else";
            State branch = s;
            branch.path.push_back(at + " " + arm);
            auto paths =
                block({std::move(branch)}, ir, e.at(arm), ctx, site + arm);
            for (auto &p : paths)
              next.push_back(std::move(p));
          }
          continue;
        }
        if (op == "call") {
          std::vector<Value> args;
          for (std::string key : e.at("args")) {
            if (key.empty() || mode(ir, key) == "scalar")
              args.push_back({});
            else
              args.push_back(s.read(key));
          }
          std::string callee = e.at("callee");
          auto exits = invoke(std::move(s), callee, args, site);
          for (auto &x : exits) {
            if (!dst.empty() && m != "scalar") {
              require(x.result.mode == m && !m.empty(),
                      "unsupported return type @ " + at);
              write(x, dst, x.result, ctx);
            }
            x.result = {};
            snapshot(x);
            next.push_back(std::move(x));
          }
          continue;
        }
        if (op == "alloc") {
          std::string kind = e.at("mode");
          require(kind == "shared" || kind == "unique" || kind == "raw",
                  "allocation mode");
          if (kind == "raw")
            s.raw.insert(site);
          allocations[site] = {
              {"location", at}, {"mode", kind}, {"call_stack", stack}};
          write(s, dst, {site, kind}, ctx);
        } else if (op == "clear") {
          write(s, dst, {"", m}, ctx);
        } else if (op == "return") {
          std::string result = ir.value("result", "void");
          if (result != "void" && result != "scalar") {
            s.result = src.empty() ? Value{"", result} : s.read(src);
            require(s.result.mode == result, "return conversion @ " + at);
          }
          s.returned = true;
        } else if (op == "use" || op == "free") {
          auto v = s.read(src);
          if (op == "free") {
            if (!v.object.empty()) {
              require(allocations.at(v.object).at("mode") == "raw",
                      "mixed deletion @ " + at);
              observe(s, v, site, at);
              s.raw.erase(v.object);
            }
          } else
            observe(s, v, site, at);
        } else if (op == "borrow" || op == "copy" || op == "move") {
          auto v = s.read(src);
          if (op == "borrow")
            v.mode = "raw";
          require(v.mode == m && !(op == "copy" && m == "unique"),
                  "unsupported conversion @ " + at);
          if (op == "copy" && ctx == "root" && borrowed.contains(dst))
            v.mode = "raw";
          if (op == "move" && src != dst && m != "raw")
            write(s, src, {"", m}, ctx);
          write(s, dst, v, ctx);
        } else
          throw Unsupported{"unsupported operation " + op};
        snapshot(s);
        next.push_back(std::move(s));
      }
      states = std::move(next);
    }
    return states;
  }
  // Only local shared copies whose later operations can use a borrowed handle.
  void collect(const J &ir, const J &body) {
    for (auto &e : body) {
      std::string op = e.at("op"), src = e.value("src", ""),
                  dst = e.value("dst", "");
      if (op == "if") {
        collect(ir, e.at("then"));
        collect(ir, e.at("else"));
      }
      if (op == "copy" && mode(ir, dst) == "shared") {
        if (candidates.contains(dst))
          excluded.insert(dst);
        candidates[dst] = ir.at("names").value(dst, dst);
      } else if (op != "clear")
        excluded.insert(dst);
      if (op != "borrow" && op != "use")
        excluded.insert(src);
      if (op == "call")
        for (std::string arg : e.at("args"))
          excluded.insert(arg);
    }
  }
  J optimize(const J &ir) {
    collect(ir, ir.at("body"));
    for (auto &key : excluded)
      candidates.erase(key);
    std::erase_if(candidates, [&](auto &kv) {
      return !points.contains("root/" + kv.first);
    });
    if (candidates.empty())
      return nullptr;
    std::set<std::set<std::string>> constraints;
    for (auto &slots : owners)
      if (std::all_of(slots.begin(), slots.end(),
                      [&](auto &key) { return candidates.contains(key); }))
        constraints.insert(slots);
    auto plan = optimize_copies(candidates, constraints);
    plan["slots"] = candidates;
    plan["require_survivor"] = constraints;
    return plan;
  }
  J run(const std::string &uid, bool open = false) {
    auto &fn = functions.at(uid);
    auto &ir = fn.at("memory_ir");
    J row = {
        {"name", fn.at("name")}, {"uid", uid}, {"location", fn.at("location")}};
    if (!ir.value("sinks", J::array()).empty())
      row["sinks"] = ir.at("sinks");
    try {
      std::vector<Value> args(ir.at("params").size());
      State initial;
      if (open) {
        // Explicit precondition for an otherwise unbound helper, never an
        // assumption at actual call sites and never used to suggest a borrow.
        row["assumption"] = "distinct non-null live parameter objects on entry";
        for (std::size_t i = 0; i < args.size(); ++i) {
          std::string key = ir.at("params")[i], m = mode(ir, key);
          if (m == "scalar")
            continue;
          std::string object = "parameter:" + std::to_string(i);
          args[i] = {object, m};
          if (m == "raw")
            initial.raw.insert(object);
          row["inputs"][object] = ir.at("names").value(key, key);
        }
      }
      auto states = invoke(std::move(initial), uid, args, "root");
      std::size_t failed = std::count_if(states.begin(), states.end(),
                                         [](auto &s) { return s.failed; });
      require(!states.empty() &&
                  (!observations.empty() || !allocations.empty()),
              "no local object trace");
      row["paths"] = states.size();
      row["status"] = failed == 0               ? "LIVE"
                      : failed == states.size() ? "INVALID"
                                                : "MAYBE";
      if (!failed && !open) {
        auto plan = optimize(ir);
        if (!plan.is_null()) {
          // Re-execute every chosen substitution simultaneously. A failed
          // replay suppresses the complete proposal for this entry point.
          if (!plan.at("borrowed").empty()) {
            Interpreter replay(functions);
            replay.borrowed = plan.at("borrowed").get<std::set<std::string>>();
            auto exits = replay.invoke({}, uid, args, "root");
            require(exits.size() == states.size() && replay.points == points &&
                        replay.observations == observations &&
                        replay.live_objects == live_objects,
                    "inconsistent borrow replay");
            plan["replayed"] = true;
          }
          row["copy_plan"] = plan;
        }
      }
    } catch (const Unsupported &err) {
      row["status"] = "UNKNOWN";
      row["reason"] = err.what();
    } catch (const J::exception &err) {
      row["status"] = "UNKNOWN";
      row["reason"] = err.what();
    }
    row["observations"] = std::move(observations);
    row["allocations"] = std::move(allocations);
    row["points_to"] = points;
    return row;
  }
};
} // namespace

nlohmann::json analyze(const nlohmann::json &index) {
  const bool project = index.contains("functions");
  if (project && (!index.at("errors").empty() || !index.at("skipped").empty()))
    throw std::invalid_argument("partial index");
  const auto &functions = project ? index.at("functions") : index;

  J rows = J::array(), counts = J::object();
  int summaries = 0;
  J conditional = J::array();
  J transfers = J::array();
  for (auto &[uid, fn] : functions.items()) {
    auto &ir = fn.at("memory_ir");
    if (ir.is_null())
      continue;
    ++summaries;
    collect_transfers(fn, transfers);
    bool entry = true;
    for (std::string key : ir.at("params"))
      if (mode(ir, key) != "scalar")
        entry = false;
    if (!entry) {
      auto check = Interpreter(functions).run(uid, true);
      if (check.at("status") != "UNKNOWN" && !check.at("observations").empty())
        conditional.push_back(std::move(check));
      continue;
    }
    auto row = Interpreter(functions).run(uid);
    std::string status = row.at("status");
    counts[status] = counts.value(status, 0) + 1;
    rows.push_back(std::move(row));
  }
  return J{{"summaries", summaries},
           {"counts", counts},
           {"conditional", conditional},
           {"transfers", transfers},
           {"functions", rows}};
}

} // namespace lifegraph::memory
