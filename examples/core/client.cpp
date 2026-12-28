#include "model.hpp"

void preview() {
  auto owner = create();
  auto view = owner;
  draw(view.get());
}

void keep() {
  auto owner = create();
  auto last = owner;
  owner.reset();
  draw(last.get());
}

void branch(bool clear) {
  auto owner = create();
  Image *alias = owner.get();
  if (clear)
    owner.reset();
  draw(alias);
}
