#include "pipeline.hpp"

namespace media {
Monitoring::Monitoring()
    : encoder(std::make_shared<Encoder>()),
      sink(std::make_shared<Sink>(preview.quality())) {
    camera.encoder = encoder;
    preview.encoder = encoder;
    encoder->sink = sink;
}
} // namespace media
