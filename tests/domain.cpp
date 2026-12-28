#include "lifegraph/core/domain.hpp"

#include <algorithm>
#include <array>
#include <cassert>
#include <iostream>

using namespace lifegraph::core;
using namespace lifegraph::core::domain;

static Memory heap(unsigned mask, unsigned a, unsigned b) {
  Memory m;
  auto &frame = m.frames.emplace_back();
  for (unsigned i = 0; i < 4; ++i)
    frame.slots[std::to_string(i)] = {
        {"site", (mask & (1u << i)) ? a : b}, Kind::Raw, {}};
  m.manual.insert({"site", a});
  return m;
}

// The only live manual allocation is a. The four flags denote exactly which
// pointers reach it. Pointers to b carry a different generation at the same
// source site. No two different masks can have the same access observations.
static void renaming() {
  Disjunction d;
  for (unsigned mask = 0; mask < 16; ++mask) {
    auto h = heap(mask, 1, 2);
    assert(d.join(h) == Change::Added);
    for (unsigned a = 1; a <= 8; ++a)
      for (unsigned b = 1; b <= 8; ++b) {
        if (a == b)
          continue;
        auto renamed = heap(mask, a, b);
        auto key = canonical(renamed);
        assert(key == canonical(h) && canonical(key) == key);
        assert(d.join(renamed) == Change::Covered);
        for (unsigned i = 0; i < 4; ++i) {
          auto obj = key.frames[0].slots.at(std::to_string(i)).object;
          assert(key.manual.contains(obj) == bool(mask & (1u << i)));
        }
      }
  }
  assert(d.size() == 16);
  auto a = heap(3, 10, 20);
  auto b = a;
  b.manual.insert({"site", 30});
  assert(canonical(a) != canonical(b)); // lost reference still counts
  b = a;
  b.frames.emplace_back().result = {{"site", 10}, Kind::Shared, "candidate"};
  a.frames.emplace_back().result = {{"site", 20}, Kind::Shared, "candidate"};
  assert(canonical(a) != canonical(b)); // return value in another frame
  b = a;
  b.frames.back().result.candidate = "other";
  assert(canonical(a) != canonical(b));
  b = a;
  b.frames.back().result.object.site = "other";
  assert(canonical(a) != canonical(b));
}

static void fieldRenaming() {
  std::array<unsigned, 4> ids{1, 2, 3, 4};
  Disjunction d;
  do {
    Object a{"site", ids[0]}, b{"site", ids[1]}, c{"site", ids[2]},
        dead{"site", ids[3]}, fixed{"site", 0};
    Memory m;
    auto &frame = m.frames.emplace_back();
    frame.result = {{}, Kind::Shared, {}, a};
    frame.slots["alias"] = {dead, Kind::Shared, {}, Object{}};
    m.fields[a]["next"] = {dead, Kind::Shared, {}, b};
    m.fields[b]["next"] = {c, Kind::Raw, {}};
    m.fields[c]["back"] = {a, Kind::Raw, {}};
    m.fields[fixed]["borrow"] = {dead, Kind::Raw, {}};
    m.manual.insert(c);
    m.external.insert(fixed);

    auto key = canonical(m);
    assert(canonical(key) == key);
    auto &root = key.frames.front();
    auto &alias = root.slots.at("alias");
    assert(alias.control().empty() && !alias.object.empty());
    auto &next = key.fields.at(root.result.control()).at("next");
    assert(next.object == alias.object);
    assert(key.fields.at(fixed).at("borrow").object == alias.object);
    auto target = key.fields.at(next.control()).at("next").control();
    assert(key.manual.contains(target) && !key.manual.contains(alias.object));
    assert(key.fields.at(target).at("back").object == root.result.control());
    d.join(m);
    assert(d.size() == 1);
    m.fields[a]["next"].managed = c;
    assert(!d.contains(m));
    m.fields[a]["next"].managed = b;
    frame.slots.at("alias").managed.reset();
    assert(!d.contains(m));
    m.frames.clear();
    m.fields.erase(fixed);
    auto cycle = canonical(m);
    assert(cycle.fields.size() == 3 && canonical(cycle) == cycle);
  } while (std::next_permutation(ids.begin(), ids.end()));
}

static Disjunction subset(unsigned mask) {
  Disjunction d;
  for (unsigned i = 0; i < 4; ++i)
    if (mask & (1u << i))
      d.join(heap(i, 8, 7));
  return d;
}
static void joins() {
  for (unsigned a = 0; a < 16; ++a)
    for (unsigned b = 0; b < 16; ++b) {
      auto sum = subset(a);
      auto delta = sum.join(subset(b));
      assert(delta == ((b & ~a) ? Change::Added : Change::Covered));
      assert(sum.join(sum) == Change::Covered);
      for (unsigned i = 0; i < 4; ++i)
        assert(sum.contains(heap(i, 81, 73)) == bool((a | b) & (1u << i)));
    }
  Disjunction d;
  Memory m;
  for (unsigned i = 0; i < Disjunction::limit; ++i) {
    m.manual.insert({"site", i + 1});
    assert(d.join(m) == Change::Added);
  }
  assert(!d.top() && d.join(m) == Change::Covered);
  assert(d.join(Memory{}) == Change::Overflow && d.top());
  auto other = subset(3);
  assert(other.join(d) == Change::Overflow && other.top());
  assert(other.contains(m) && other.join(subset(8)) == Change::Covered);
}
int main() {
  renaming();
  fieldRenaming();
  joins();
  std::cout
      << "Domain: 896 generation substitutions, 256 joins and overflow OK\n";
}
