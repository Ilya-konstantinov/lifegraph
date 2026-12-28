#pragma once
#include <nlohmann/json.hpp>
namespace lifegraph::app {
nlohmann::json run(const nlohmann::json &request);
}
