#pragma once
#include <map>
#include <nlohmann/json.hpp>
#include <set>
#include <string>
#include <utility>

namespace lifegraph::graph {
struct DeclarationRange {
  std::string file;
  unsigned start = 0, end = 0;
};
struct CopySite {
  DeclarationRange edit;
  // Direct argument reads eligible only after full, linked edit replay.
  std::map<std::string, DeclarationRange> getArguments;
  bool sameHandle = false, declaration = false;
  std::string name, variable, source, origin;
  std::set<std::pair<std::string, std::string>> uses, effects;
  std::set<std::string> blockers, hazards, assumptions;
  bool observes = false;
};
struct CopyAudit {
  // Independent of the checked IR plan, with no Clang nodes retained.
  std::map<std::pair<std::string, std::string>, CopySite> sites;
};
nlohmann::json copyAuditReport(const CopyAudit &facts);
} // namespace lifegraph::graph
