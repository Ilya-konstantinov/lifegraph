#include "app/run.hpp"
#include <iostream>
int main() {
  try {
    nlohmann::json request;
    std::cin >> request;
    std::cout << lifegraph::app::run(request).dump() << '\n';
    return 0;
  } catch (const std::exception &e) {
    std::cerr << "Lifegraph core: " << e.what() << '\n';
    return 2;
  }
}
