#pragma once
#include "lifegraph/core/ir.hpp"
#include "lifegraph/graph/constructors.hpp"
#include "lifegraph/graph/model.hpp"
#include "lifegraph/graph/protocol.hpp"

namespace lifegraph::core {
struct Extraction {
  graph::Facts graphFacts;
  std::vector<graph::ConstructorFact> constructors;
  std::map<std::string, graph::Protocol> protocols;
};
// Each function is self-contained. No AST pointers survive the translation
// unit.
std::vector<Function> extract(const std::string &absoluteSource,
                              const std::vector<std::string> &flags,
                              const Options &options,
                              Extraction *facts = nullptr);
} // namespace lifegraph::core
