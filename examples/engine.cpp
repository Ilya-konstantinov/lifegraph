#include <memory>
struct Device { void release(); };
struct Renderer {
    std::shared_ptr<Device> device;
    void detach();
    ~Renderer() { device->release(); }
};
struct Scene {
    std::shared_ptr<Renderer> renderer;
    ~Scene() { renderer->detach(); }
};
struct Engine {
    std::shared_ptr<Scene> scene;
    std::shared_ptr<Renderer> renderer;
    std::shared_ptr<Device> device;
    Engine() {
        device = std::make_shared<Device>();
        renderer = std::make_shared<Renderer>();
        scene = std::make_shared<Scene>();
        renderer->device = device;
        scene->renderer = renderer;
    }
};
