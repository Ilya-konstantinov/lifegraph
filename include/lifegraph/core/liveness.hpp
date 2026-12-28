#pragma once

#include "lifegraph/core/ir.hpp"

namespace lifegraph::core {

using LiveSlots = std::map<BlockId, std::set<Slot>>;

// Slots whose incoming value may be read before the next write, for every
// block in a linked function. Owning handles still affect lifetime even when
// the program never reads their value again.
LiveSlots liveIn(const Function &function);

} // namespace lifegraph::core
