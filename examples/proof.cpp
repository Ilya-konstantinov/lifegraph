#include <memory>

struct Texture { int value; };
struct Scene {
  std::shared_ptr<Texture> owner;
  std::shared_ptr<Texture> view;
  std::shared_ptr<Texture> backup;
};

void guarded(bool transfer) {
  Scene s;
  s.owner = std::make_shared<Texture>();
  s.view = s.owner;
  if (transfer) {
    s.backup = s.owner;
    s.owner.reset();
  }
  (void)s.view->value;
  s.view.reset();
}

void premature(bool transfer) {
  Scene s;
  s.owner = std::make_shared<Texture>();
  s.view = s.owner;
  if (transfer) {
    s.owner.reset();
  }
  (void)s.view->value;
  s.view.reset();
}

void unsupported() {
  Scene s;
  s.owner = std::make_shared<Texture>();
  s.view = s.owner;
  s.backup = s.view;
}
