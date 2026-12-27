#include <memory>
#include <functional>

struct Renderer {
    void draw();
};

// External executor contract: stop closes admission, join drains all work.
struct Queue {
    void submit(std::function<void()> task);
    void stop() noexcept;
    void join() noexcept;
    bool join_for(int milliseconds) noexcept;
};

struct Engine {
    std::shared_ptr<Renderer> renderer;
    Queue queue;

    void render() {
        queue.submit([r = renderer] { r->draw(); });
    }

    ~Engine() {
        queue.stop();
        queue.join_for(10);  // Timeout leaves outstanding work.
    }
};
