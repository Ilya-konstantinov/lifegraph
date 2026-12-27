#include "lifegraph/memory/optimizer.hpp"

#include <algorithm>
#include <bit>
#include <iostream>
#include <random>
#include <stdexcept>
#include <vector>

using lifegraph::memory::optimize_copies;
using Names = std::set<std::string>;
using Edges = std::set<Names>;
using Candidates = std::map<std::string, std::string>;
static void check(bool valid) {
    if (!valid) throw std::runtime_error("memory_opt mismatch");
}

static void compare(unsigned n, const std::vector<unsigned>& masks) {
    Candidates candidates;
    for (unsigned i = 0; i < n; ++i) candidates[std::to_string(i)] = "same";
    Edges edges;
    for (unsigned mask : masks) {
        Names edge;
        for (unsigned i = 0; i < n; ++i)
            if (mask & (1u << i)) edge.insert(std::to_string(i));
        edges.insert(edge);
    }
    unsigned optimal = n;
    for (unsigned k = 0; k < (1u << n); ++k) {
        if (std::all_of(masks.begin(), masks.end(), [&](unsigned mask) { return k & mask; }))
            optimal = std::min(optimal, static_cast<unsigned>(std::popcount(k)));
    }
    auto result = optimize_copies(candidates, edges);
    check(result["status"] == "OPTIMAL" && result["cost"] == optimal);
    auto kept = result["kept"].get<Names>();
    auto borrowed = result["borrowed"].get<Names>();
    check(kept.size() == optimal && kept.size() + borrowed.size() == n);
    for (const auto& p : candidates) check(kept.contains(p.first) != borrowed.contains(p.first));
    for (const auto& edge : edges)
        check(std::any_of(edge.begin(), edge.end(), [&](auto& key) { return kept.contains(key); }));
}

int main() {
    compare(0, {});
    for (unsigned family = 0; family < (1u << 15); ++family) {
        std::vector<unsigned> masks;
        for (unsigned i = 0; i < 15; ++i)
            if (family & (1u << i)) masks.push_back(i + 1);
        compare(4, masks);
    }
    std::mt19937 gen(428);
    for (int test = 0; test < 1000; ++test) {
        std::vector<unsigned> masks;
        for (int i = 0; i < 16; ++i) masks.push_back(1 + gen() % 1023);
        compare(10, masks);
    }
    Candidates c{{"a","a"}};
    check(optimize_copies(c, {{}})["status"] == "UNKNOWN");
    check(optimize_copies(c, {{"b"}})["status"] == "UNKNOWN");
    Edges clique;
    for (int i = 0; i < 20; ++i) {
        c[std::to_string(i)] = "v";
        for (int j = 0; j < i; ++j) clique.insert({std::to_string(i), std::to_string(j)});
    }
    auto limited = optimize_copies(c, clique);
    check(limited["status"] == "UNKNOWN" && limited["states"] == 50000 &&
          limited["borrowed"].empty() && limited["kept"].size() == c.size());
    std::cout << "Memory optimizer: 32768 exhaustive families, 1000 random cases, bounds OK\n";
}
