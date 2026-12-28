#pragma once

#include "lifegraph/core/ir.hpp"
#include <nlohmann/json.hpp>

namespace lifegraph::core {

// Export a definition in numeric block order. Successor order is significant.
nlohmann::json encode(const Function &function);

// Validate local references and merge identical definitions by declaration ID.
// Missing callees are unresolved effects for the interpreter. Malformed graphs
// and conflicting definitions throw std::invalid_argument.
// Project mode may quarantine differing lowerings of the same header
// location. Definitions from distinct locations always fail the link.
enum class ConflictPolicy { Reject, QuarantineHeader };
void linkInto(Program &program, std::vector<Function> definitions,
              ConflictPolicy policy = ConflictPolicy::Reject);
Program link(std::vector<Function> definitions);

} // namespace lifegraph::core
