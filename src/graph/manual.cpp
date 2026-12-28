#include "lifegraph/graph/manual.hpp"

namespace lifegraph::graph {
namespace {
using Json = nlohmann::json;

struct Lifecycle {
  std::set<std::string> barriers;
  std::set<std::string> allocations, releases;
  size_t constructors = 0, destructors = 0, deletes = 0;
  bool relevant = false;
  Json events = Json::array(), methods = Json::array(),
       lifecycle = Json::array();

  void observe(const std::string &key, const ManualMethod &m,
               const std::string &field) {
    auto state = m.deleted              ? "deleted"
                 : m.definition.empty() ? "missing"
                                        : "defined";
    methods.push_back({{"id", key},
                       {"name", m.name},
                       {"role", m.role},
                       {"coverage", state},
                       {"declaration", m.declaration},
                       {"definition", m.definition}});
    if (m.deleted)
      return;
    if (m.definition.empty()) {
      barriers.insert("missing_definition");
      return;
    }
    bool ctor = m.role == "ctor", dtor = m.role == "dtor";
    constructors += ctor;
    destructors += dtor;
    bool acquired = false, released = false;
    bool writable = false;
    for (auto &e : m.events) {
      if (e.field != field)
        continue;
      events.push_back({{"method", key},
                        {"name", m.name},
                        {"role", m.role},
                        {"kind", e.kind},
                        {"value", e.value},
                        {"location", e.location},
                        {"path", e.path},
                        {"via", e.via}});
      auto isNew = e.value == "new" || e.value == "new[]";
      bool init = e.kind == "init" || e.kind == "default_init";
      if (init || e.kind == "write" || e.kind == "release")
        lifecycle.push_back(events.size() - 1);
      relevant |=
          e.kind == "release" || ((init || e.kind == "write") &&
                                  (isNew || e.value == "conditional_new" ||
                                   e.value == "unsupported_new"));
      if (e.via == "other")
        barriers.insert("other_receiver");
      if (e.path == "lambda")
        barriers.insert("lambda_capture");
      if (released)
        barriers.insert("use_after_release_site");
      if (e.kind == "release") {
        ++deletes;
        releases.insert(e.value);
        if (!dtor)
          barriers.insert("release_outside_destructor");
        if (e.path != "direct" && e.path != "nonnull_guard")
          barriers.insert("release_path_unresolved");
        if (e.via != "this")
          barriers.insert("indirect_release");
        released = true;
      } else if (init || e.kind == "write") {
        if (!ctor || acquired || (!init && !writable))
          barriers.insert("reassignment");
        if (e.path != "direct" || e.via != "this")
          barriers.insert("write_path_unresolved");
        writable = init && (e.value == "omitted" || e.value == "null");
        if (isNew) {
          acquired = true;
          allocations.insert(e.value);
        } else if (!writable)
          barriers.insert("unresolved_source");
      } else {
        if (ctor && !acquired)
          barriers.insert("use_before_acquisition_site");
        if (e.kind == "element_address")
          barriers.insert("element_address_taken");
        if (e.kind == "escape" || e.kind == "address" || e.kind == "return" ||
            e.kind == "argument")
          barriers.insert("possible_escape");
      }
    }
    if (ctor && !acquired)
      barriers.insert("constructor_without_new");
    if (dtor && !released)
      barriers.insert("destructor_without_delete");
  }

  void check(const ManualOwner &owner, const ManualField &field, bool skipped) {
    barriers.insert(owner.gaps.begin(), owner.gaps.end());
    if (skipped)
      barriers.insert("skipped_units");
    if (field.access != "private")
      barriers.insert("exposed_field");
    if (field.restricted)
      barriers.insert("volatile_or_mutable");
    for (auto &[operation, state] : owner.special)
      if (state != "deleted" && state != "suppressed")
        barriers.insert(operation + "_unresolved");
    if (!constructors)
      barriers.insert("no_constructor_body");
    if (!destructors)
      barriers.insert("no_destructor_body");
    if (deletes > 1)
      barriers.insert("multiple_releases");
    if (!allocations.empty() && !releases.empty() &&
        (allocations.size() != 1 || releases.size() != 1 ||
         *releases.begin() !=
             (*allocations.begin() == "new" ? "delete" : "delete[]")))
      barriers.insert("allocation_release_mismatch");
  }
};
} // namespace

nlohmann::json manualReport(const ManualFacts &facts, bool skipped) {
  Json rows = Json::array();
  for (auto &[record, owner] : facts)
    for (auto &[key, field] : owner.fields) {
      Lifecycle life;
      for (auto &[id, m] : owner.methods)
        life.observe(id, m, key);
      if (!life.relevant)
        continue;
      life.check(owner, field, skipped);
      bool review = life.barriers.empty();
      Json row = {{"field", key},
                  {"name", field.name},
                  {"owner", record},
                  {"class", owner.name},
                  {"pointee", field.pointee},
                  {"location", field.location},
                  {"access", field.access},
                  {"status", review ? "REVIEW" : "BLOCKED"},
                  {"barriers", life.barriers},
                  {"copy_move", owner.special},
                  {"methods", std::move(life.methods)},
                  {"events", std::move(life.events)},
                  {"lifecycle_event_indices", std::move(life.lifecycle)},
                  {"allocations", life.allocations},
                  {"releases", life.releases},
                  {"proposal", nullptr},
                  {"assumptions",
                   {"Only inspected member definitions and build "
                    "configurations are covered.",
                    "Normal completion only. Check exceptions, early "
                    "termination and constructor failure.",
                    "Check reentrancy, synchronization, callbacks and aliases "
                    "through the owner or its subobjects.",
                    "Check ABI, pointee completeness and destruction order "
                    "including other resources."}}};
      if (review)
        row["proposal"] = *life.allocations.begin() == "new"
                              ? "Review scalar RAII ownership for this field "
                                "and its destructor delete."
                              : "Review array RAII ownership for this field "
                                "and its destructor delete[].";
      rows.push_back(std::move(row));
    }
  return rows;
}
} // namespace lifegraph::graph
