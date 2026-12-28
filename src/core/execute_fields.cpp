#include "engine.hpp"
#include <algorithm>

namespace lifegraph::core::detail::interpreter {

Object Engine::base(State &s, const Slot &slot) {
  auto v = s.frame().read(slot);
  require(owner(v.kind) || v.kind == Kind::Raw || v.kind == Kind::Local,
          "invalid field base");
  observe(s, v.object, "field access", live(s).contains(v.object));
  require(v.member.empty(), "subobject is not a record base");
  s.touched = true;
  return v.object;
}

bool Engine::incoming(const Object &obj) const {
  return obj.site.starts_with("argument:") || obj.site.starts_with("input:");
}

void Engine::apply(State &s, const FieldLoad &x) {
  out.finding.fieldsUsed.insert(x.field);
  auto obj = base(s, x.base);
  if (s.failed)
    return;
  auto k = s.frame().kind(x.dst);
  require(owner(k) || k == Kind::Weak || k == Kind::Raw,
          "unsupported field load");
  if (policy.rawFields.contains(x.field))
    require(k == Kind::Raw && !incoming(obj),
            "owner API required by field read");
  auto &fields = s.fields[obj];
  if (!fields.contains(x.field)) {
    if (incoming(obj)) {
      auto stored = x.stored == Kind::Void ? k : x.stored;
      require(k != Kind::Weak && k != Kind::Unique,
              "unknown incoming handle state");
      require(obj.site.size() + x.field.size() < 2048, "input field depth",
              StopStage::Budget);
      require(!policy.weakFields.contains(x.field),
              "unmodeled incoming weak field");
      // Split once per (object,field). Repeated reads observe the same
      // alternative until a modeled update. No inferred aliases between
      // distinct input fields or arguments.
      Object target{"input:" + std::to_string(obj.site.size()) + ":" +
                    obj.site + "/" + x.field};
      out.finding.inputFields.insert(target.site);
      if (!policy.nonnull.contains(target.site)) {
        require(++splits <= 2048, "input field budget", StopStage::Budget);
        State empty = s;
        empty.fields[obj][x.field] = {{}, stored, {}};
        empty.path.push_back(target.site + " empty");
        load(empty, x.dst, {{}, k, {}});
        checkpoint(empty);
        out.observable.push_back(out.timeline.back());
        out.paths.push_back(empty.path.back());
        pending.push_back(std::move(empty));
      }
      s.path.push_back(target.site + " live");
      out.paths.push_back(s.path.back());
      fields[x.field] = {target, stored, {}};
      if (x.move)
        fields[x.field] = {{}, stored, {}};
      if (stored == Kind::Raw)
        s.external.insert(target);
      load(s, x.dst, {target, k, {}});
      return;
    }
    require(!s.manual.contains(obj) || initialized.contains(obj.site),
            "unknown initial field");
    if (x.stored == Kind::Raw)
      for (const auto &frame : s.stack)
        if (frame.fn->constructing)
          require(!frame.values.contains(frame.fn->params.front()) ||
                      frame.values.at(frame.fn->params.front()).object != obj,
                  "raw member before initialization");
    load(s, x.dst, {{}, k, {}});
    return;
  }
  auto v = fields.at(x.field);
  if (policy.weakFields.contains(x.field) && v.kind == Kind::Weak &&
      (k == Kind::Shared || k == Kind::Raw)) {
    if (!promotable(s, v.control()))
      v = {};
    v.kind = Kind::Shared;
  }
  if (x.move || k == Kind::Unique)
    out.consumed.push_back(v);
  if (x.move && k == Kind::Shared) {
    require(v.kind == Kind::Shared && !policy.weakFields.contains(x.field),
            "moving a shared field requires ownership");
    fields.at(x.field) = {{}, Kind::Shared, {}};
  }
  if (v.kind == Kind::Unique) {
    if (k == Kind::Raw)
      v.kind = Kind::Raw;
    else if (k == Kind::Unique)
      fields.at(x.field) = {{}, Kind::Unique, {}};
  }
  if (v.kind == Kind::Shared && k == Kind::Raw)
    v = {v.object, Kind::Raw, {}, std::nullopt, v.member};
  require(v.kind == k, "field load kind mismatch");
  load(s, x.dst, v);
}

FieldStore Engine::releaseStep(const Frame &f, const FieldStore &step) {
  const auto &code = f.fn->blocks.at(f.block).instructions;
  const auto pos = f.next - 1;
  auto first = pos;
  auto member = [&](std::size_t i) {
    auto *field = std::get_if<FieldStore>(&code[i].op);
    return field && field->cleanup && field->base == step.base;
  };
  while (first && member(first - 1))
    --first;
  MemberOrder sequence;
  for (auto i = first; i < code.size() && member(i); ++i) {
    const auto &op = std::get<FieldStore>(code[i].op);
    sequence.emplace_back(op.field, op.kind);
  }
  if (sequence.size() < 2)
    return step;
  out.finding.releaseOrders.insert(sequence);
  auto it = policy.releaseOrders.find(sequence);
  if (it == policy.releaseOrders.end())
    return step;
  require(std::is_permutation(sequence.begin(), sequence.end(),
                              it->second.begin(), it->second.end()),
          "invalid release permutation");
  auto [field, kind] = it->second[pos - first];
  return {step.base, field, {}, kind, false, true};
}

void Engine::apply(State &s, const FieldStore &input) {
  auto x = input.cleanup ? releaseStep(s.frame(), input) : input;
  out.finding.fieldsUsed.insert(x.field);
  auto obj = base(s, x.base);
  if (s.failed)
    return;
  require(!incoming(obj), "unknown prior field release");
  require(owner(x.kind) || x.kind == Kind::Weak || x.kind == Kind::Raw,
          "unsupported field store");
  Value v{{}, x.kind, {}};
  if (!x.src.empty())
    v = s.frame().read(x.src);
  require(v.kind == x.kind, "field store kind mismatch");
  if ((x.kind == Kind::Unique || x.move) && !x.src.empty())
    write(s, x.src, {{}, x.kind, {}});
  v.candidate.clear();
  if (x.move || x.kind == Kind::Unique)
    out.consumed.push_back(v);
  if (v.kind == Kind::Shared && !v.control().empty())
    out.finding.sharedStores.insert(x.field);
  if (policy.rawFields.contains(x.field) && v.kind == Kind::Shared) {
    require(!v.managed, "indirect owner identity");
    v.kind = Kind::Raw;
  }
  if (policy.weakFields.contains(x.field) && v.kind == Kind::Shared)
    v.kind = Kind::Weak;
  s.fields[obj][x.field] = std::move(v);
}
} // namespace lifegraph::core::detail::interpreter
