#pragma once
#include "lifegraph/core/count.hpp"
#include "lifegraph/core/ir.hpp"
#include "lifegraph/graph/constructors.hpp"
#include "lifegraph/graph/copy_audit.hpp"
#include "lifegraph/graph/field_audit.hpp"
#include "lifegraph/graph/manual.hpp"
#include "lifegraph/graph/model.hpp"
#include "lifegraph/graph/parameters.hpp"
#include "lifegraph/graph/protocol.hpp"
#include <set>

namespace lifegraph::core {
struct Extraction {
  graph::Facts graphFacts;
  nlohmann::json contracts;
  CountFacts counts;
  graph::ParameterFacts parameters;
  graph::CopyAudit copies;
  std::map<std::string, std::string> reviewSources;
  std::map<std::string, std::multiset<std::string>> reviewDefinitions;
  std::map<std::string, std::set<unsigned>> stableCopies;
  std::vector<CountModel> copyScopes;
  graph::FieldAudit fieldAudit;
  graph::ManualFacts manual;
  std::vector<graph::ConstructorFact> constructors;
  std::map<std::string, graph::Protocol> protocols;
};
std::string sourceDigest(const std::string &contents);
std::vector<Function> checkSource(const std::string &source,
                                  const std::string &contents,
                                  const std::vector<std::string> &flags,
                                  const Options &options);
// Each function is self-contained. No AST pointers survive the translation
// unit.
std::vector<Function> extract(const std::string &absoluteSource,
                              const std::vector<std::string> &flags,
                              const Options &options,
                              Extraction *facts = nullptr);
} // namespace lifegraph::core
