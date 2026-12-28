#pragma once
#include "lifegraph/core/count.hpp"
#include <nlohmann/json.hpp>

namespace clang {
class FunctionDecl;
}
namespace lifegraph::core {
void countFacts(const clang::FunctionDecl *fn, const std::string &id,
                const std::string &source, const nlohmann::json &contracts,
                CountFacts &out);
} // namespace lifegraph::core
