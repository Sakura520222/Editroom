#ifndef EDITROOM_QT_HISTORY_HPP
#define EDITROOM_QT_HISTORY_HPP

#include "core.hpp"
#include <cstddef>

// Conservative retained-allocation charge, not process RSS or media-cache memory.
size_t projectHistoryBytes(const ErProject &project);

#endif
