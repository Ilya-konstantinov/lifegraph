#include "snapshot.hpp"
#include <algorithm>
namespace lifegraph::core::detail {
using namespace domain;
graph::Snapshot snapshot(const Function &f, const std::map<Slot, Value> &slots,
                         const Value &result, const Fields &fields,
                         const Objects &manual, const Objects &external,
                         const std::map<std::string, std::string> &names,
                         const std::set<std::string> &coallocated) {
  graph::Snapshot snap;
  snap.function = f.id;
  snap.location = f.location;
  snap.explicitRoots =
      std::ranges::any_of(f.slots, [](const auto &x) { return x.second.root; });
  Objects pools;
  std::map<Object, std::string> labels;
  std::set<std::string> used;
  auto label = [&](const Object &obj) {
    auto [it, newName] = labels.try_emplace(obj);
    if (newName) {
      auto name = names.find(obj.site);
      it->second =
          (name != names.end() && !name->second.empty() &&
           name->second.front() != '<' && used.insert(name->second).second)
              ? name->second
              : obj.label();
      snap.objects.push_back(it->second);
      if (coallocated.contains(obj.site))
        snap.makeShared.push_back(it->second);
    }
    return it->second;
  };
  auto handle = [&](const Value &v, bool root) {
    if ((v.kind == Kind::Shared || v.kind == Kind::Unique ||
         v.kind == Kind::Local) &&
        !v.control().empty())
      snap.owners.push_back(label(v.control()));
    if (v.kind == Kind::Weak && !v.control().empty())
      snap.weakObservers.push_back(label(v.control()));
    if ((!snap.explicitRoots || root) && !v.object.empty())
      snap.roots.push_back(label(v.object));
  };
  for (const auto &[id, v] : slots) {
    if (v.kind == Kind::Pool) {
      pools.insert(v.object);
      if (auto pool = fields.find(v.object); pool != fields.end())
        for (const auto &[_, child] : pool->second)
          handle(child, f.slots.at(id).root);
    } else
      handle(v, f.slots.at(id).root);
  }
  handle(result, true);
  for (const auto &v : external)
    handle({v, Kind::Shared, {}}, true);
  for (const auto &v : manual)
    snap.owners.push_back(label(v));
  for (const auto &[obj, members] : fields) {
    if (pools.contains(obj))
      continue;
    auto source = label(obj);
    for (const auto &[field, v] : members) {
      using R = graph::Relation;
      auto edge = [&](const Object &target, R r) {
        if (target.empty())
          return;
        auto split = field.rfind('@');
        auto name =
            split == std::string::npos ? field : field.substr(split + 1);
        snap.edges.push_back({source, label(target), name, field, r});
      };
      if (v.kind == Kind::Shared)
        edge(v.control(), R::Shared);
      if (v.kind == Kind::Unique)
        edge(v.control(), R::Unique);
      if (v.kind == Kind::Weak)
        edge(v.control(), R::Weak);
      if (v.kind == Kind::Raw || v.managed)
        edge(v.object, R::Borrow);
    }
  }
  return snap;
}
} // namespace lifegraph::core::detail
