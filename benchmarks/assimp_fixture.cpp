// Exercise Assimp's real Blender converters against lists in parsed model
// schemas. Only the in-memory records are synthetic. No .blend files are
// written.
#include "BlenderSceneGen.h"
#include <assimp/MemoryIOWrapper.h>

#include <array>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <type_traits>
#include <vector>

using namespace Assimp;
using namespace Assimp::Blender;
using Bytes = std::vector<uint8_t>;

void check(bool value, const char *why) {
  if (!value)
    throw std::runtime_error(why);
}

void stream(FileDatabase &db, const Bytes &data) {
  db.reader = std::make_shared<StreamReaderAny>(
      std::make_shared<MemoryIOStream>(data.data(), data.size()), db.little);
}

void schema(FileDatabase &db, const std::string &path) {
  std::ifstream input(path, std::ios::binary);
  Bytes data(std::istreambuf_iterator<char>(input), {});
  check(data.size() >= 12 &&
            std::string(data.begin(), data.begin() + 9) == "BLENDER-v",
        "expected an uncompressed little-endian 64-bit model");
  db.i64bit = db.little = true;
  data.erase(data.begin(), data.begin() + 12);
  stream(db, data);
  SectionParser sections(*db.reader, db.i64bit);
  while (true) {
    sections.Next();
    auto &block = sections.GetCurrent();
    check(block.id != "ENDB", "missing DNA");
    if (block.id == "DNA1") {
      DNAParser(db).Parse();
      return;
    }
  }
}

template <class T> T *target(T *p) { return p; }
template <class T> T *target(const std::shared_ptr<T> &p) { return p.get(); }
// The database owns every target throughout the identity checks.
template <class T> T *target(const std::weak_ptr<T> &p) {
  return p.lock().get();
}

template <class Node>
void run(const std::string &path, const char *type, const std::string &variant,
         bool keepTail) {
  constexpr bool groups = std::is_same_v<Node, GroupObject>;
  constexpr unsigned n = 3;
  using Reverse = decltype(Node::prev);
  constexpr bool strong = std::is_same_v<Reverse, std::shared_ptr<Node>>;
  check(variant == (strong                       ? "baseline"
                    : std::is_pointer_v<Reverse> ? "raw"
                                                 : "weak"),
        "unexpected linked variant");
  std::array<std::weak_ptr<Node>, n> witness;
  std::shared_ptr<Node> tail;
  auto counts = [&](const char *phase, std::array<long, n> expected) {
    std::cout << " " << phase << "=";
    for (unsigned i = 0; i < n; ++i) {
      std::cout << (i ? "," : "") << witness[i].use_count();
      check(witness[i].use_count() == expected[i],
            "unexpected reference count");
    }
  };
  {
    FileDatabase db;
    schema(db, path);
    const auto &parent = db.dna[groups ? "Group" : "Collection"];
    const auto &field = parent[groups ? "gobject" : "children"];
    check(field.type == "ListBase", "expected embedded ListBase");
    const auto &list = db.dna[field.type];
    const auto &node = db.dna[type];
    Bytes data(parent.size + n * node.size);
    auto put = [&](size_t offset, uint64_t address) {
      for (int i = 0; i < 8; ++i)
        data.at(offset + i) = uint8_t(address >> (8 * i));
    };
    auto address = [](unsigned i) { return 0x10000ULL + 0x1000ULL * i; };
    put(field.offset + list["*first"].offset, address(0));
    put(field.offset + list["*last"].offset, address(n - 1));
    for (unsigned i = 0; i < n; ++i) {
      FileBlockHead block{};
      block.id = "DATA";
      block.start = parent.size + i * node.size;
      block.address.val = address(i);
      block.size = node.size;
      block.num = 1;
      block.dna_index = db.dna.indices.at(type);
      db.entries.push_back(block);
      if (i)
        put(block.start + node["*prev"].offset, address(i - 1));
      if (i + 1 < n)
        put(block.start + node["*next"].offset, address(i + 1));
    }
    stream(db, data);
    {
      ListBase links;
      if constexpr (groups) {
        Group group{};
        parent.Convert(group, db);
        check(!group.gobject && !parent.Get("*gobject") &&
                  !db.stats().cached_objects,
              "revisit group extraction for this schema");
        db.reader->SetCurrentPos(field.offset);
        list.Convert(links, db);
      } else {
        Collection collection{};
        parent.Convert(collection, db);
        links = std::move(collection.children);
      }
      auto current = std::dynamic_pointer_cast<Node>(links.first);
      Node *previous = nullptr;
      for (auto &w : witness) {
        check(current && target(current->prev) == previous,
              "wrong backward link");
        w = current;
        previous = current.get();
        current = current->next;
      }
      check(!current && links.last.lock().get() == previous, "wrong list end");
      check(db.stats().cached_objects == n && db.stats().cache_hits == n,
            "expected two predecessor hits and one last hit");
      std::cout << variant << " " << type << " hold_tail=" << keepTail;
      if constexpr (groups)
        std::cout << " group_path=skipped";
      std::cout << " backlinks=2 hits=" << db.stats().cache_hits;
      counts("root+cache", {2 + strong, 2 + strong, 2});
      if (keepTail)
        tail = witness.back().lock();
    }
    counts("cache", {1 + strong, 2 + strong, 2 + keepTail});
  }
  counts("released", {strong, 2 * strong, strong + keepTail});
  if (keepTail && !strong) {
    check(witness[1].expired(), "predecessor unexpectedly owned");
    if constexpr (std::is_same_v<Reverse, std::weak_ptr<Node>>)
      check(!tail->prev.lock(), "expired predecessor locked");
    // Never read a raw prev after the database and head have gone away.
  }
  tail.reset();
  if constexpr (strong) {
    // Break only the measured cycles, after the last observation.
    for (unsigned i = n - 1; i > 0; --i)
      witness[i].lock()->prev.reset();
  }
  counts("cleanup", {0, 0, 0});
  std::cout << std::endl;
}

int main(int argc, char **argv) {
  std::cout << std::unitbuf;
  check(argc == 3, "usage: fixture MODEL_DIRECTORY baseline|weak|raw");
  const std::string root = argv[1];
  for (bool hold : {false, true}) {
    run<CollectionChild>(root + "/box.blend", "CollectionChild", argv[2], hold);
    run<GroupObject>(root + "/BlenderDefault_276.blend", "GroupObject", argv[2],
                     hold);
  }
}
