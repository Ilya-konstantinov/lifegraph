#pragma once
#include "lifegraph/analysis/constructors.hpp"

namespace lifegraph::project {
int emit(CXTranslationUnit tu, const ctors::Index &index);
} // namespace lifegraph::project
