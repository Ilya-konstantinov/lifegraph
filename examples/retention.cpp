#include <memory>
#include <vector>

struct Node {
  std::shared_ptr<Node> child;
  std::shared_ptr<Node> parent;
  Node *peer;
};

struct Forest {
  std::vector<std::unique_ptr<Node>> nodes;
};

void ring() {
  auto a = std::make_shared<Node>();
  auto b = std::make_shared<Node>();
  a->child = b;
  b->parent = a;
  b.reset();
}

void orphan() {
  auto a = std::make_shared<Node>();
  auto b = std::make_shared<Node>();
  a->child = b;
  b->child = a;
  a.reset();
  b.reset();
}

void detached() {
  [[clang::annotate("lifegraph.root")]] auto root = std::make_shared<Node>();
  auto saved = std::make_shared<Node>();
  std::vector<std::shared_ptr<Node>> pool;
  pool.push_back(saved);
  root->peer = saved.get();
  saved.reset();
  root->peer = nullptr;
}

void cache() {
  auto buffer = std::make_shared<Node>();
  std::weak_ptr<Node> entry = buffer;
  buffer.reset();
}
