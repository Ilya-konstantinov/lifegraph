#pragma once

#include "lifegraph/core/ir.hpp"
#include <nlohmann/json.hpp>

namespace lifegraph::core {

// Export a definition in numeric block order. Successor order is significant.
nlohmann::json encode(const Function &function);

// Validate local references and merge identical definitions by declaration ID.
// Missing callees are unresolved effects for the interpreter. Malformed graphs
// and conflicting definitions throw std::invalid_argument.
void linkInto(Program &program, std::vector<Function> definitions);
Program link(std::vector<Function> definitions);

} // namespace lifegraph::core
