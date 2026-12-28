#include "finalization.hpp"

namespace lifegraph::core::detail {
using namespace domain;
Objects
pendingFinalizers(const Fields &fields, const Objects &live,
                  const std::map<std::string, std::string> &finalizers) {
  // A parent whose only effects are releasing members still determines
  // which siblings remain alive during a child's user-defined destructor.
  std::vector<Object> work;
  for (const auto &[object, _] : fields)
    if (!live.contains(object) && finalizers.contains(object.site))
      work.push_back(object);
  if (work.empty())
    return {};

  // Outside the greatest supported set there are no strong cycles.
  std::map<Object, Objects> parents;
  for (const auto &[object, row] : fields) {
    if (live.contains(object))
      continue;
    for (const auto &[_, v] : row)
      if ((v.kind == Kind::Unique || v.kind == Kind::Shared) &&
          !v.control().empty())
        parents[v.control()].insert(object);
  }

  Objects roots, seen;
  while (!work.empty()) {
    auto child = work.back();
    work.pop_back();
    if (!seen.insert(child).second)
      continue;
    auto it = parents.find(child);
    if (it == parents.end())
      roots.insert(child);
    else
      work.insert(work.end(), it->second.begin(), it->second.end());
  }
  return roots;
}

// Materialize implicit member cleanup only when user code can observe it.
// Otherwise the greatest supported set already gives the final live graph.
Function memberCleanup(const std::string &site, const MemberOrder &order) {
  Function fn;
  fn.id = "$members:" + site;
  fn.name = "<member destruction>";
  fn.location = site;
  fn.destroying = true;
  fn.slots.emplace("self", Variable{"<this>", Kind::Raw});
  fn.params = {"self"};
  auto &block = fn.blocks[fn.entry];
  for (const auto &[field, kind] : order)
    block.instructions.push_back(
        {site, FieldStore{"self", field, {}, kind, false, true}});
  return fn;
}
} // namespace lifegraph::core::detail
