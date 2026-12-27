#include "pipeline.hpp"
#include <cassert>

int main() {
    media::Recording recording;
    media::Monitoring monitoring;
    recording.camera.capture();
    recording.preview.render();
    monitoring.preview.render();
    assert(recording.sink->quality == 90 && recording.sink->frames == 2);
    assert(monitoring.sink->quality == 40 && monitoring.sink->frames == 1);
}
