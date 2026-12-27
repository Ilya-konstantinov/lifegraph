#include "lifegraph/memory/interpreter.hpp"

#include <exception>
#include <iostream>

int main() {
  try {
    nlohmann::json index;
    std::cin >> index;
    std::cout << lifegraph::memory::analyze(index).dump() << '\n';
  } catch (const std::exception &error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
