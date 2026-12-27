#pragma once

#include <clang-c/Index.h>
#include <set>
#include <string>
#include <vector>

namespace lifegraph::analysis {

struct QueueReport {
  std::vector<std::string> lines;
  bool allJoined = true;
};

// Inspect task captures and the shutdown sequence of the owning class.
QueueReport queues(CXCursor root, const std::set<std::string> &fields);

} // namespace lifegraph::analysis
