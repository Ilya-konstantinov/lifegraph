#include "lifegraph/ownership_profile.hpp"
#include <iostream>
#include <thread>
#include <optional>

struct alignas(64) Buffer {
    unsigned char bytes[256]{};
};

int main() {
    lifegraph::OwnershipProfile profile;
    std::optional<Buffer> local;
    local.emplace();
    auto first = profile.alloc("decoder", sizeof(Buffer), alignof(Buffer));
    local->bytes[0] = 3;
    profile.use(first);
    local.reset();
    profile.free(first);

    // Reusing storage starts a new observed generation.
    local.emplace();
    auto next = profile.alloc("decoder", sizeof(Buffer), alignof(Buffer));
    local->bytes[0] = 4;
    profile.use(next);
    local.reset();
    profile.free(next);

    std::optional<Buffer> shared(std::in_place);
    auto job = profile.alloc("worker input", sizeof(Buffer), alignof(Buffer));
    profile.escape(job);
    profile.pin(job);
    std::thread worker([&profile, &shared, job] {
        shared->bytes[0] = 7;
        profile.use(job);
        profile.drop(job);
    });
    worker.join();
    shared.reset();
    profile.free(job);
    std::cout << profile.json() << '\n';
}
