#include "engine.hpp"
#include "snapshot.hpp"
#include <algorithm>

namespace lifegraph::core::detail::interpreter {

void Engine::apply(State &, const UnknownEffect &x) {
  throw Unsupported(x.reason, x.definition ? StopStage::Definition
                                           : StopStage::Operation);
}

void Engine::apply(State &s, const Return &x) {
  auto &f = s.frame();
  if (x.src.empty()) {
    require(f.fn->result == Kind::Scalar || f.fn->result == Kind::Void,
            "missing return value");
    return;
  }
  auto v = f.read(x.src);
  require(v.kind == f.fn->result, "return kind mismatch");
  if (v.kind == Kind::Unique)
    write(s, x.src, {{}, v.kind, {}});
  v.candidate.clear();
  f.result = v;
}

void Engine::apply(State &s, const Call &x) {
  if (x.skipNull) {
    require(x.args.size() == 1, "destructor argument count");
    auto v = s.frame().read(x.args.front());
    if (v.object.empty())
      return;
    require(v.kind == Kind::Raw && v.member.empty() &&
                s.manual.contains(v.object),
            "unsupported manual destruction");
  }
  require(s.stack.size() < 16, "call depth budget", StopStage::Budget);
  auto it = program.functions.find(x.callee);
  require(it != program.functions.end(), "missing definition: " + x.callee,
          StopStage::Link);
  require(!program.conflicts.contains(x.callee),
          "conflicting callee definitions: " + x.callee, StopStage::Link);
  const auto &fn = it->second;

  require(x.args.size() == fn.params.size(), "argument count");
  Frame child(fn);
  child.destination = x.dst;
  for (std::size_t i = 0; i < x.args.size(); ++i) {
    const auto &param = fn.params[i];
    auto k = child.kind(param);
    if (k == Kind::Scalar) {
      child.values[param] = {{}, k, {}};
      if (fn.slots.at(param).invariantBool) {
        Predicate pred{std::to_string(s.stack.size()) + "/" + param};
        if (!x.args[i].empty()) {
          require(s.frame().predicates.contains(x.args[i]),
                  "missing Boolean argument");
          pred = s.frame().predicates.at(x.args[i]);
        } else if (auto value = x.boolArgs.find(i); value != x.boolArgs.end())
          pred.truth = value->second;
        child.predicates.emplace(param, std::move(pred));
      }
      continue;
    }
    require(!x.args[i].empty(), "missing handle argument");
    auto v = s.frame().read(x.args[i]);
    require(k == v.kind && k != Kind::Pool, "unsupported parameter transfer");
    if ((owner(k) || k == Kind::Weak) && !fn.slots.at(param).reference)
      write(s, x.args[i], {{}, k, {}});
    v.candidate.clear();
    out.consumed.push_back(v);
    child.values[param] = v;
  }
  out.paths.push_back("call " + fn.id);
  child.pathBase = s.path.size();
  s.path.push_back(fn.name);
  s.stack.push_back(std::move(child));
}

void Engine::finish(State &s) {
  auto &frame = s.frame();
  auto v = frame.result;
  auto *fn = frame.fn;
  out.paths.push_back("exit " + fn->id);
  out.returns.push_back(v);
  if (owner(frame.fn->result) || frame.fn->result == Kind::Raw ||
      frame.fn->result == Kind::Weak)
    require(v.kind == frame.fn->result, "missing return");
  if (fn->destroying && s.stack.size() == 1)
    s.external.erase(Object{"argument:" + fn->params.front()});
  auto dst = frame.destination;
  auto pathBase = frame.pathBase;
  auto destroyed = frame.finalizing;
  s.stack.pop_back();
  if (!destroyed.empty()) {
    require(!live(s).contains(destroyed), "resurrection during destruction");
    s.fields.erase(destroyed);
  }
  if (!s.stack.empty()) {
    if (!dst.empty()) {
      auto k = s.frame().kind(dst);
      require(k == v.kind || k == Kind::Scalar, "call result kind mismatch");
      write(s, dst, std::move(v));
    }
    s.path.resize(pathBase);
    checkpoint(s);
    return;
  }
  // A returned owner escapes the entry and protects its entire strong
  // closure.
  if (owner(v.kind) && !v.control().empty())
    s.external.insert(v.control());
  if (s.touched) {
    checkpoint(s);
    for (const auto &[_, members] : s.fields)
      for (const auto &[key, val] : members)
        require(!policy.rawFields.contains(key) || val.object.empty(),
                "borrowed field escapes entry");
    out.finding.outcomes.push_back(snapshot(*fn, {}, v, s.fields, s.manual,
                                            s.external, names, coallocated));
  }
  if (v.kind == Kind::Raw && !v.object.empty()) {
    observe(s, v.object, "return raw", live(s).contains(v.object));
    s.manual.erase(v.object);
  }
  // A caller may own manual storage via a still-live field. Without
  // a release contract this neither proves a leak nor discharges it.
  if (!s.manual.empty())
    for (const auto &[_, members] : s.fields)
      for (const auto &[__, val] : members)
        require(!s.manual.contains(val.object),
                "manual ownership escapes through a field");
  for (const auto &obj : s.manual)
    observe(s, obj, "unreleased allocation", false);
  checkpoint(s);
}
} // namespace lifegraph::core::detail::interpreter
