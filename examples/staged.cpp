#include <memory>

struct Scene;
struct Renderer {
  std::shared_ptr<Scene> active;
  void detach() noexcept { active.reset(); }
  void release() {}
};
struct Scene {
  std::shared_ptr<Renderer> backend;
  void cleanup() { backend->release(); }
  ~Scene() { cleanup(); }
};
struct Engine {
  std::shared_ptr<Renderer> renderer;
  std::shared_ptr<Scene> scene;
  Engine()
      : renderer(std::make_shared<Renderer>()),
        scene(std::make_shared<Scene>()) {
    renderer->active = scene;
    scene->backend = renderer;
  }
};
