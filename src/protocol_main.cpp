#include "lifegraph/graph/protocol_report.hpp"

#include <algorithm>
#include <initializer_list>
#include <iostream>
#include <limits>
#include <nlohmann/json.hpp>
#include <set>
#include <stdexcept>

namespace {
using Json = nlohmann::json;
using namespace lifegraph::graph;

Json readInput() {
  // A repeated key could silently remove a constraint or replace an event.
  std::vector<std::set<std::string>> keys;
  return Json::parse(
      std::cin, [&](int, Json::parse_event_t event, Json &value) {
        using Event = Json::parse_event_t;
        if (event == Event::object_start)
          keys.emplace_back();
        if (event == Event::key &&
            !keys.back().insert(value.get<std::string>()).second)
          throw std::invalid_argument("duplicate JSON key " + value.dump());
        if (event == Event::object_end)
          keys.pop_back();
        return true;
      });
}

void checkKeys(const Json &object, std::initializer_list<std::string> allowed) {
  if (!object.is_object())
    throw std::invalid_argument("expected a JSON object");
  for (const auto &[key, value] : object.items())
    if (std::find(allowed.begin(), allowed.end(), key) == allowed.end())
      throw std::invalid_argument("unexpected key " + key);
}

ProtocolEvent parseEvent(const Json &row) {
  ProtocolEvent event;
  event.id = row.at("id").get<std::string>();
  event.kind = row.at("kind").get<std::string>();
  if (event.kind == "begin") {
    checkKeys(row, {"id", "kind", "callback", "uses"});
    event.callback = row.at("callback").get<std::string>();
    if (row.contains("uses"))
      event.uses = row.at("uses").get<std::vector<std::string>>();
  } else if (event.kind == "end") {
    checkKeys(row, {"id", "kind", "callback"});
    event.callback = row.at("callback").get<std::string>();
  } else if (event.kind == "destroy_field") {
    checkKeys(row, {"id", "kind", "field"});
    event.field = row.at("field").get<std::string>();
  } else {
    checkKeys(row, {"id", "kind"});
  }
  return event;
}

Json analyze(const Json &input) {
  checkKeys(input, {"events", "before", "max_states"});
  Protocol model;
  for (const auto &row : input.at("events").get_ref<const Json::array_t &>())
    model.events.push_back(parseEvent(row));
  if (input.contains("before")) {
    for (const auto &edge :
         input.at("before").get_ref<const Json::array_t &>()) {
      if (!edge.is_array() || edge.size() != 2)
        throw std::invalid_argument(
            "before entries must be pairs of event IDs");
      model.before.emplace_back(edge[0].get<std::string>(),
                                edge[1].get<std::string>());
    }
  }
  ProtocolResult result;
  if (input.contains("max_states")) {
    const auto &limit = input.at("max_states");
    if (!limit.is_number_unsigned() || limit == 0 ||
        limit > std::numeric_limits<std::size_t>::max())
      throw std::invalid_argument("max_states must be a positive integer");
    result = checkProtocol(model, limit.get<std::size_t>());
  } else {
    result = checkProtocol(model);
  }
  return protocolReport(result);
}
} // namespace

int main() {
  try {
    std::cout << analyze(readInput()).dump(2) << '\n';
  } catch (const std::exception &error) {
    std::cerr << "protocol: " << error.what() << '\n';
    return 2;
  }
}
