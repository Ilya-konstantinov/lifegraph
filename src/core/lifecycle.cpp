#include "lifecycle.hpp"
#include "execution.hpp"
#include <stdexcept>

namespace lifegraph::core {
namespace {
using Json = nlohmann::json;
constexpr unsigned runLimit = 512, observationLimit = 16;

const char *statusName(Status s) {
  switch (s) {
  case Status::Live:
    return "LIVE";
  case Status::Conditional:
    return "CONDITIONAL";
  case Status::Invalid:
    return "INVALID";
  case Status::Maybe:
    return "MAYBE";
  case Status::Unknown:
    return "UNKNOWN";
  }
  throw std::logic_error("Invalid lifecycle status");
}

bool hasReceiver(const Function &f) {
  return f.result == Kind::Void && !f.params.empty() &&
         f.slots.at(f.params.front()).kind == Kind::Raw;
}

Function scenario(const Function &ctor, const Function &dtor) {
  Function entry;
  entry.id = "synthetic:lifecycle:" + ctor.id;
  entry.name = "<lifecycle " + ctor.name + ">";
  entry.location = ctor.location;
  entry.slots.emplace("object", Variable{"<object>", Kind::Local});
  entry.slots.emplace("this", Variable{"<this>", Kind::Raw});
  Call init{{}, ctor.id, {"this"}};
  for (std::size_t i = 1; i < ctor.params.size(); ++i) {
    auto slot = "arg" + std::to_string(i);
    const auto &param = ctor.slots.at(ctor.params[i]);
    entry.slots.emplace(slot, param);
    entry.params.push_back(slot);
    // The engine transfers by-value handles to the callee and keeps
    // reference arguments live in this frame until after the destructor.
    init.args.push_back(param.kind == Kind::Scalar ? Slot{} : slot);
  }
  entry.blocks[entry.entry].instructions = {
      {ctor.location, Allocate{"object"}},
      {ctor.location, Borrow{"this", "object"}},
      {ctor.location, std::move(init)},
      {dtor.location, Call{{}, dtor.id, {"this"}}},
      {dtor.location, Release{"this", true}},
      {dtor.location, Release{"object", true}}};
  return entry;
}

Json observations(const Finding &f) {
  Json out = Json::array();
  // Prioritize failures when only a sample fits the report.
  for (bool live : {false, true})
    for (const auto &o : f.observations) {
      if (out.size() == observationLimit)
        return out;
      if (o.live == live)
        out.push_back({{"action", o.action},
                       {"object", o.object},
                       {"location", o.location},
                       {"live", o.live},
                       {"path", o.path}});
    }
  return out;
}
} // namespace

nlohmann::json lifecycleReport(const Program &program, const Result &result) {
  std::map<std::string, const Function *> destructors;
  for (const auto &[_, fn] : program.functions)
    if (fn.destroying && !fn.record.empty()) {
      auto [it, first] = destructors.emplace(fn.record, &fn);
      if (!first)
        it->second = nullptr; // ambiguous, never select by map order
    }

  Json rows = Json::array();
  std::map<std::string, unsigned> counts;
  unsigned runs = 0;
  for (const auto &[id, _] : result.findings) {
    const auto &ctor = program.functions.at(id);
    if (!ctor.constructing)
      continue;
    auto match = destructors.find(ctor.record);
    const auto *dtor = match == destructors.end() ? nullptr : match->second;
    Finding finding;
    bool executed = false;
    if (program.conflicts.contains(id))
      finding.reason = "conflicting constructor definitions";
    else if (ctor.record.empty())
      finding.reason = "missing record identity";
    else if (match == destructors.end())
      finding.reason = "missing destructor definition";
    else if (!dtor)
      finding.reason = "ambiguous destructor definitions";
    else if (program.conflicts.contains(dtor->id))
      finding.reason = "conflicting destructor definitions";
    else if (!hasReceiver(ctor) || !hasReceiver(*dtor) ||
             dtor->params.size() != 1)
      finding.reason = "unsupported constructor or destructor signature";
    else if (runs >= runLimit)
      finding.reason = "lifecycle execution budget";
    else {
      ++runs;
      executed = true;
      auto entry = scenario(ctor, *dtor);
      finding = detail::execute(program, entry, {}, {}).finding;
    }
    const auto *status = statusName(finding.status);
    ++counts[status];
    rows.push_back({{"synthetic", true},
                    {"executed", executed},
                    {"record", ctor.record},
                    {"constructor", id},
                    {"destructor", dtor ? Json(dtor->id) : Json(nullptr)},
                    {"name", ctor.name},
                    {"location", ctor.location},
                    {"status", status},
                    {"reason", finding.reason},
                    {"paths", finding.paths},
                    {"states", finding.states},
                    {"observation_count", finding.observations.size()},
                    {"observations", observations(finding)}});
  }
  return {{"synthetic", true},
          {"runs", runs},
          {"run_limit", runLimit},
          {"counts", counts},
          {"scenarios", std::move(rows)}};
}
} // namespace lifegraph::core
