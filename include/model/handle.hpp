#pragma once

#include <cstdint>

namespace poe {

// An entity's handle as the game keeps it: the addresses to reach its object
// and its component slots.
struct GameObjectHandle {
    std::uintptr_t address = 0;
    std::uintptr_t object_ref = 0;
    std::uintptr_t game_object = 0;
    std::uintptr_t slots = 0;
};

}  // namespace poe
