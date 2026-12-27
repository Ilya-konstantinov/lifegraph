#include "lifegraph/analysis/repair.hpp"
#include <algorithm>
#include <iostream>
#include <stdexcept>

using Names = std::vector<std::string>;
using Edges = std::vector<std::pair<std::string, std::string>>;

static void check(bool valid) {
    if (!valid) throw std::runtime_error("repair test failed");
}

// For a fixed destruction order all backward edges and loops must go.
// Enumerating orders is independent of the cycle-branching search.
static void verify(const Edges& edges, const std::vector<bool>& mask) {
    const Names names{"a", "b", "c"};
    auto candidate = names;
    const auto impossible = edges.size() + 1;
    auto best = impossible;
    do {
        std::size_t cost = 0;
        for (std::size_t i = 0; i < edges.size(); ++i) {
            const auto& [a,b] = edges[i];
            if (std::ranges::find(candidate, a) >= std::ranges::find(candidate, b)) {
                if (!mask[i]) { cost = impossible; break; }
                ++cost;
            }
        }
        best = std::min(best, cost);
    } while (std::next_permutation(candidate.begin(), candidate.end()));

    auto [removed, order, exhausted] = lifegraph::analysis::repair(names, edges, mask);
    check(!exhausted);
    if (best == impossible) {
        check(order.empty() && removed.empty());
        return;
    }
    check(removed.size() == best && std::ranges::is_sorted(removed));
    Edges active = edges;
    for (auto it = removed.rbegin(); it != removed.rend(); ++it) {
        check(*it < active.size() && mask[*it]);
        active.erase(active.begin() + *it);
    }
    check(!order.empty() && lifegraph::analysis::plan(names, active).order == order);
}

int main() {
    // All 3^9 graphs with absent, fixed or removable edges including loops.
    for (int code = 0; code < 19683; ++code) {
        int n = code;
        Edges edges;
        std::vector<bool> mask;
        for (auto a : {"a", "b", "c"})
            for (auto b : {"a", "b", "c"}) {
                if (n % 3) {
                    edges.emplace_back(a,b);
                    mask.push_back(n % 3 == 2);
                }
                n /= 3;
            }
        verify(edges, mask);
    }
    Edges parallel{{"a","b"}, {"b","a"}, {"a","b"}};
    for (unsigned i = 0; i < 8; ++i)
        verify(parallel, {bool(i & 1), bool(i & 2), bool(i & 4)});
    bool rejected = false;
    try { lifegraph::analysis::repair({"a"}, {{"a", "a"}}, {}); }
    catch (const std::invalid_argument&) { rejected = true; }
    check(rejected);
    Names nodes;
    Edges edges;
    for (int i = 0; i < 13; ++i) {
        auto a = "a" + std::to_string(i), b = "b" + std::to_string(i);
        nodes.push_back(a);
        nodes.push_back(b);
        edges.emplace_back(a,b);
        edges.emplace_back(b,a);
    }
    auto limited = lifegraph::analysis::repair(nodes, edges, std::vector<bool>(edges.size(), true));
    check(limited.exhausted && limited.order.empty() && limited.removed.empty());
    std::cout << "repair: 19683 graphs, parallel edges, mask and budget passed\n";
}
