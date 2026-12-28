#pragma once
#include <memory>

struct Image {
  int width;
};

std::shared_ptr<Image> create();
void draw(Image *image);
