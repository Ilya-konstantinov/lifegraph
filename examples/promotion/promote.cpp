#include <memory>

struct Image {
    int width;
};

struct Decoder {
    std::shared_ptr<Image> image;
    void decode() { image->width = 64; }
};

struct Display {
    std::shared_ptr<Image> image;
    int width() const { return image->width; }
};

struct Session {
    Decoder decoder;
    Display display;

    Session() {
        decoder.image = std::make_shared<Image>();
        display.image = decoder.image;
    }
};

int main() {
    Session s;
    s.decoder.decode();
    return s.display.width() == 64 ? 0 : 1;
}
