#include <cassert>
#include <chrono>
#include <future>
#include <iostream>
#include <memory>
#include <thread>

struct Renderer {
  int draw() const { return 1; }
};

// The weak witness detects a lifetime gap without dereferencing a stale
// pointer.
void trial(bool deadline, bool keep) {
  auto owner = std::make_shared<Renderer>();
  std::weak_ptr<Renderer> witness = owner;
  std::promise<void> ready, go;
  std::promise<int> result;
  auto done = result.get_future();
  std::thread worker([&, hold = keep ? owner : nullptr] {
    auto release = go.get_future();
    ready.set_value();
    release.wait();
    auto live = witness.lock();
    result.set_value(live ? live->draw() : 0);
  });
  ready.get_future().wait();
  if (deadline) {
    auto status = done.wait_for(std::chrono::milliseconds(5));
    assert(status == std::future_status::timeout);
    owner.reset();
  }
  go.set_value();
  worker.join();
  owner.reset();
  int drawn = done.get();
  assert(drawn == (!deadline || keep));
  std::cout << (deadline ? "timeout" : "join")
            << (keep ? " strong" : " borrowed")
            << (drawn ? " live" : " expired") << '\n';
}
int main() {
  for (bool d : {false, true})
    for (bool k : {false, true})
      trial(d, k);
}
