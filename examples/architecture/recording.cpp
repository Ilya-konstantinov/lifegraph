#include "pipeline.hpp"

namespace media {
Recording::Recording()
    : encoder(std::make_shared<Encoder>()),
      sink(std::make_shared<Sink>(camera.quality())) {
    camera.encoder = encoder;
    preview.encoder = encoder;
    encoder->sink = sink;
}
} // namespace media
