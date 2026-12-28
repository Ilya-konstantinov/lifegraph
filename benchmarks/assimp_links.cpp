// Construct reciprocal links using the real Assimp 5.4.3 types.
// This experiment makes no assumptions about links present in imported files.
#include "AssetLib/Blender/BlenderScene.h"
#include <cassert>
#include <iostream>
#include <memory>
#include <type_traits>

template <class Node> void check(bool expectCycle) {
  std::weak_ptr<Node> left, right;
  {
    auto a = std::make_shared<Node>();
    auto b = std::make_shared<Node>();
    left = a;
    right = b;
    a->next = b;
    if constexpr (std::is_pointer_v<decltype(b->prev)>)
      b->prev = a.get();
    else
      b->prev = a;
  }
  std::cout << "owners left=" << left.use_count()
            << " right=" << right.use_count() << '\n';
  assert(left.expired() == !expectCycle && right.expired() == !expectCycle);
  if (auto b = right.lock())
    b->prev = nullptr;
  assert(left.expired() && right.expired());
}
int main() {
  check<Assimp::Blender::CollectionChild>(true);
  check<Assimp::Blender::GroupObject>(true);
  check<Assimp::Blender::Base>(false);
}
