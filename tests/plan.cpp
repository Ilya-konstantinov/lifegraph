#include "lifegraph/analysis/plan.hpp"

#include <algorithm>
#include <iostream>
#include <stdexcept>

using Names = std::vector<std::string>;
using Edges = std::vector<std::pair<std::string, std::string>>;

static void check(bool valid) {
    if (!valid) throw std::runtime_error("plan test failed");
}

static void reject(const Names& names, const Edges& edges) {
    try {
        lifegraph::analysis::plan(names, edges);
    } catch (const std::invalid_argument&) {
        return;
    }
    check(false);
}

int main() {
    check(lifegraph::analysis::plan({}, {}).order.empty());
    reject({"a", "a"}, {});
    reject({"a"}, {{"unknown", "a"}});
    reject({"a"}, {{"a", "unknown"}});
    check(lifegraph::analysis::plan({"x"}, {{"x", "x"}}).cycle == Names{"x", "x"});
    check(lifegraph::analysis::plan({"z", "b", "a"}, {{"b", "z"}, {"b", "z"}}).order ==
          Names{"b", "z", "a"});

    // All directed graphs on four nodes without self-edges. The first valid
    // permutation is an independent oracle for the preferred-order tie break.
    const Names nodes{"a", "b", "c", "d"};
    for (unsigned mask = 0; mask < (1u << 12); ++mask) {
        Edges edges;
        unsigned bit = 1;
        for (const auto& a : nodes) {
            for (const auto& b : nodes) {
                if (a == b) continue;
                if (bit & mask) edges.emplace_back(a, b);
                bit <<= 1;
            }
        }
        auto [order, cycle] = lifegraph::analysis::plan(nodes, edges);
        auto candidate = nodes;
        bool found = false;
        do {
            found = std::all_of(edges.begin(), edges.end(), [&](const auto& e) {
                return std::ranges::find(candidate, e.first) <
                       std::ranges::find(candidate, e.second);
            });
            if (found) break;
        } while (std::next_permutation(candidate.begin(), candidate.end()));
        if (found) {
            check(cycle.empty() && order == candidate);
        } else {
            check(order.empty() && cycle.size() > 1 && cycle.front() == cycle.back());
            for (std::size_t i = 1; i < cycle.size(); ++i)
                check(std::ranges::find(edges, std::pair{cycle[i-1], cycle[i]}) != edges.end());
        }
        std::reverse(edges.begin(), edges.end());
        auto other = lifegraph::analysis::plan(nodes, edges);
        check(order == other.order && cycle == other.cycle);
    }
    std::cout << "plan: 4096 graphs and edge cases passed\n";
}
