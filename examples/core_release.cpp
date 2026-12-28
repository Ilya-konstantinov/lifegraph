#include <memory>

struct Stage {
  int result = 0;
  int *output = nullptr;
  ~Stage() {
    if (output)
      *output = result;
  }
};

struct Pipeline {
  std::shared_ptr<Stage> writer;
  std::shared_ptr<Stage> sink;
};

// The writer publishes its result when its last owner releases it.
// The implicit cleanup order currently releases the sink first.
void finish() {
  Pipeline p;
  p.writer = std::make_shared<Stage>();
  p.sink = std::make_shared<Stage>();
  p.writer->output = &p.sink->result;
}

void separate() {
  Pipeline p;
  p.writer = std::make_shared<Stage>();
  p.sink = std::make_shared<Stage>();
}
