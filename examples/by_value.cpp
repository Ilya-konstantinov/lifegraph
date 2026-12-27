#include <cassert>
#include <string>
std::string log_order;
struct Device {
  void release() {}
  ~Device() { log_order += 'D'; }
};
struct Renderer {
  Device &device;
  void detach() {}
  ~Renderer() {
    device.release();
    log_order += 'R';
  }
};
struct Scene {
  Renderer &renderer;
  ~Scene() {
    renderer.detach();
    log_order += 'S';
  }
};
struct Engine {
  Device device;
  Renderer renderer{device};
  Scene scene{renderer};
  Engine() = default;
  Engine(const Engine &) = delete;
  Engine &operator=(const Engine &) = delete;
};
int main() {
  {
    Engine engine;
  }
  assert(log_order == "SRD");
}
