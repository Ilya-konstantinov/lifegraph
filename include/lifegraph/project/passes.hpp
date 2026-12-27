#pragma once
#include "lifegraph/frontend/clang.hpp"

namespace lifegraph::project {
// Return serialized facts for one function, using each pass's empty or
// unsupported value.
namespace events {
std::string collect(CXCursor fn);
}
namespace guarded {
std::string extract(CXCursor fn);
}
std::string holdPaths(CXCursor fn);
std::string workerFacts(CXCursor fn);
std::string spawnFacts(CXCursor fn);
std::string regionFacts(CXCursor fn);
std::string inferenceFacts(CXCursor fn);
std::string fieldEscapes(CXCursor fn);
std::string promotionFacts(CXCursor fn);
std::string returnedBuffers(CXCursor fn);
std::string returnedClients(CXCursor fn);
std::string clientFlow(CXCursor fn);
std::string paramFlow(CXCursor fn);
std::string memoryIR(CXCursor fn);

} // namespace lifegraph::project
