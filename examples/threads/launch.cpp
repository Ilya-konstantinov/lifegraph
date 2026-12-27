#include "state.hpp"
#include <thread>

void together(State* state) {
    std::thread a(locked, state);
    std::thread b(writer, state);
    a.join();
    b.join();
}

void interrupted(State* state) {
    std::thread a(&split, state);
    std::thread b(writer, state);
    b.join();
    a.join();
}

int main() {
    State state;
    together(&state);
    interrupted(&state);
}
