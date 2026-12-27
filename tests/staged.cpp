#include "../examples/staged.cpp"
#include <cassert>

int main() {
    std::weak_ptr<Renderer> renderer;
    std::weak_ptr<Scene> scene;
    {
        Engine e;
        renderer = e.renderer;
        scene = e.scene;
    }
    // Both resources remain alive in the original cycle.
    assert(!renderer.expired() && !scene.expired());
    renderer.lock()->detach();
    assert(renderer.expired() && scene.expired());

    {
        Engine e;
        renderer = e.renderer;
        scene = e.scene;
        if (e.renderer) e.renderer->detach();
        assert(!renderer.expired() && !scene.expired());
    }
    assert(renderer.expired() && scene.expired());
}
