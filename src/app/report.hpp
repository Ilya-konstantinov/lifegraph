#pragma once
#include "lifegraph/core/analysis.hpp"
#include <nlohmann/json.hpp>
namespace lifegraph::app {
nlohmann::json report(const core::Program &, const core::Result &);
}
