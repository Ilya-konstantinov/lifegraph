#include <memory>
#ifdef OBSERVE
#include <cassert>
#include <cstdio>
#endif

struct Texture {};
struct Scene {
    std::shared_ptr<Texture> current, queued;
    Texture *preview;
};

void unload(bool wait) {
    Scene s;
    s.current = std::make_shared<Texture>();
    s.queued = s.current;
    s.preview = s.current.get();
#ifdef OBSERVE
    std::weak_ptr<Texture> witness = s.current;
#endif
    s.current.reset();
#ifdef OBSERVE
    assert(witness.use_count() == 1 && s.queued.get() == s.preview);
#endif
    if (wait) {
        s.preview = nullptr;
    }
#ifdef OBSERVE
    bool still_borrowed = s.preview != nullptr;
#endif
    s.queued.reset();
#ifdef OBSERVE
    assert(witness.expired());
    if (still_borrowed) std::puts(wait ? "wait=true" : "wait=false");
#endif
}

#ifdef OBSERVE
int main() { unload(false); unload(true); }
#endif
