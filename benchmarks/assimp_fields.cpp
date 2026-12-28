// Feed real Assimp declarations through the analyzer with explicit construction
// scenarios. No scene import or assumption about a particular input file.
#include "AssetLib/Blender/BlenderScene.h"

namespace {
using namespace Assimp::Blender;
void linkChild(std::shared_ptr<CollectionChild> first,
               std::shared_ptr<CollectionChild> second) {
  first->next = second;
  second->prev = first;
}
} // namespace

void collectionLinks() {
  auto a = std::make_shared<Assimp::Blender::CollectionChild>();
  auto b = std::make_shared<Assimp::Blender::CollectionChild>();
  linkChild(a, b);
  b.reset();
}
void groupLinks() {
  auto a = std::make_shared<Assimp::Blender::GroupObject>();
  auto b = std::make_shared<Assimp::Blender::GroupObject>();
  a->next = b;
  b->prev = a;
  b.reset();
}
void baseLinks() {
  auto a = std::make_shared<Assimp::Blender::Base>();
  auto b = std::make_shared<Assimp::Blender::Base>();
  a->next = b;
  b->prev = a.get();
  b.reset();
}
