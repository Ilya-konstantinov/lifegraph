#pragma once
#include <memory>

namespace media {
struct Sink {
    explicit Sink(int quality) : quality(quality) {}
    int quality;
    int frames = 0;
};

struct Encoder {
    std::shared_ptr<Sink> sink;
    void append() { ++sink->frames; }
};

struct Camera {
    std::shared_ptr<Encoder> encoder;
    int quality() const { return 90; }
    void capture() { encoder->append(); }
};

struct Preview {
    std::shared_ptr<Encoder> encoder;
    int quality() const { return 40; }
    void render() { encoder->append(); }
};

struct Recording {
    std::shared_ptr<Encoder> encoder;
    Camera camera;
    Preview preview;
    std::shared_ptr<Sink> sink;
    Recording();
};

struct Monitoring {
    std::shared_ptr<Encoder> encoder;
    Camera camera;
    Preview preview;
    std::shared_ptr<Sink> sink;
    Monitoring();
};
} // namespace media
