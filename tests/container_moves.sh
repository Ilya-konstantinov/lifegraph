#!/usr/bin/env bash
# End-to-end transfer checks. The compilation database contains only the fixture.
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
work=$(mktemp -d)
trap 'rm -rf -- "$work"' EXIT

cat >"$work/items.cpp" <<'CPP'
#include <memory>
#include <vector>

struct Item { int x; };
using Owner = std::shared_ptr<Item>;
void opaque(const Owner&);
template<class T> struct Custom { void push_back(const T&); };

struct Store {
    std::vector<Owner> items;
    Custom<Owner> other;
    void disjoint(bool b) {
        Owner p = std::make_shared<Item>();
        if (b) items.push_back(p);
        else p->x = 2;
    }
    void joined(bool b) {
        Owner p = std::make_shared<Item>();
        if (b) items.push_back(p);
        p->x = 2;
    }
    void repeatedReads(int n) {
        Owner p = std::make_shared<Item>();
        for (int i=0;i<n;++i) p->x = i;
        items.push_back(p);
    }
    bool check(Owner& v) { return v->x != 0; }
    void observed() {
        Owner p = std::make_shared<Item>();
        if (check(p)) items.push_back(p);
    }
    bool remember(Owner& v) { saved=&v; return true; }
    Owner* saved{};
    void retained() {
        Owner p = std::make_shared<Item>();
        if (remember(p)) items.push_back(p);
    }

    void last() {
        Owner p = std::make_shared<Item>();
        items.push_back(p);
    }
    void each(int n) {
        for (int i = 0; i < n; ++i) {
            Owner p = std::make_shared<Item>();
            items.push_back(p);
        }
    }
    void repeated(int n) {
        Owner p = std::make_shared<Item>();
        for (int i = 0; i < n; ++i) {
            items.push_back(p);
        }
    }
    void later() {
        Owner p = std::make_shared<Item>();
        items.push_back(p);
        p->x = 42;
    }
    void captured() {
        Owner p = std::make_shared<Item>();
        auto read = [&p] { return p->x; };
        items.push_back(p);
        (void)read();
    }
    void escaped() {
        Owner p = std::make_shared<Item>();
        opaque(p);
        items.push_back(p);
    }
    void immutable() {
        const Owner p = std::make_shared<Item>();
        items.push_back(p);
    }
    void custom() {
        Owner p = std::make_shared<Item>();
        other.push_back(p);
    }
};
CPP

cat >"$work/compile_commands.json" <<'JSON'
[{"directory":".","file":"items.cpp","arguments":["clang++","-std=c++20","-c","items.cpp"]}]
JSON

code=0
"$root/lifegraph" --project "$work" --synthesize --json "$work/index.json" || code=$?
# REVIEW may accompany an UNKNOWN global architecture plan.
if [[ $code != 0 && $code != 3 ]]; then exit "$code"; fi

cat >"$work/check.cpp" <<'CPP'
#include <fstream>
#include <iostream>
#include <map>
#include <nlohmann/json.hpp>
#include <stdexcept>
#include <string>

int main(int, char** argv) {
    std::ifstream input(argv[1]);
    const auto index = nlohmann::json::parse(input);
    if (!index.at("errors").empty() || !index.at("skipped").empty() ||
        index.at("stats").at("units") != 1)
        throw std::runtime_error("incomplete fixture index");
    // Make sure a missing negative example cannot pass as a successful refusal.
    std::map<std::string, bool> indexed;
    for (const auto& fn : index.at("functions"))
        indexed[fn.at("name").get<std::string>()] = true;
    for (auto method : {"last","each","repeated","later","captured","escaped","immutable","custom","disjoint","joined","repeatedReads","observed","retained"}) {
        const auto key = std::string("Store::") + method;
        if (!indexed.contains(key)) throw std::runtime_error("missing method " + key);
    }

    const auto& rows = index.at("architecture").at("memory_analysis").at("transfers");
    if (!rows.is_array()) throw std::runtime_error("missing transfer array");
    std::map<std::string, int> reviews;
    for (const auto& row : rows) {
        if (row.at("status") == "BLOCKED") continue;
        if (row.at("status") != "REVIEW" || row.at("source") != "p" ||
            row.at("field") != "items" || row.at("location").get<std::string>().find("items.cpp:") == std::string::npos)
            throw std::runtime_error("unexpected transfer " + row.dump());
        ++reviews[row.at("function").get<std::string>()];
    }
    const std::map<std::string, int> expected{{"Store::last",1},{"Store::each",1},{"Store::disjoint",1},{"Store::repeatedReads",1},{"Store::observed",1}};
    if (reviews != expected) throw std::runtime_error("incorrect move candidates: " + rows.dump());
    std::cout << "Container moves: five last uses and eight exclusions OK\n";
}
CPP
"${CXX:-clang++}" -std=c++20 -I"$root/.deps" "$work/check.cpp" -o "$work/check"
"$work/check" "$work/index.json"
