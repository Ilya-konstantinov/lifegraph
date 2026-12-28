#include "model.hpp"

std::shared_ptr<Image> create() { return std::make_shared<Image>(); }
void draw(Image *image) { image->width = 16; }
