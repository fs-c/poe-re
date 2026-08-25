#pragma once

#include "poe/player.hpp"
#include "poe/process.hpp"

#include <cstdint>
#include <mutex>
#include <string>

namespace poe::inproc {

class Bridge {
   public:
    using UseFlaskSlotFn = std::uint8_t (*)(void* session, std::uint32_t slot);
    using PushGameStateFn = void (*)(void* game,
                                     void* state_shared_ptr,
                                     bool deferred);
    using PopGameStateFn = void (*)(void* game,
                                    std::uint32_t count,
                                    bool deferred);
    using SessionUnpauseFn = void (*)(void* session);

    bool resolve(const Process& proc);
    void use_flask(const Process& proc, std::uint32_t slot);
    void open_pause(const Process& proc);

    [[nodiscard]] bool ready() const;
    [[nodiscard]] std::string note() const;

   private:
    void set_note(std::string text);

    LocalPlayerLocator locator_;
    UseFlaskSlotFn use_flask_ = nullptr;
    PushGameStateFn push_state_ = nullptr;
    PopGameStateFn pop_state_ = nullptr;
    SessionUnpauseFn session_unpause_ = nullptr;
    std::string note_ = "resolving...";
    mutable std::mutex mu_;
};

}  // namespace poe::inproc
