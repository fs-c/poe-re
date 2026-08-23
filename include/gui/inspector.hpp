#pragma once

#include "poe/buffs.hpp"
#include "poe/flask.hpp"
#include "poe/player.hpp"
#include "poe/process.hpp"

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>

namespace gui {

class Inspector {
public:
    void tick();
    void draw();

    void set_always_on_top(bool enabled) { always_on_top_ = enabled; }
    [[nodiscard]] bool always_on_top() const { return always_on_top_; }

private:
    void try_attach();
    void poll();

    poe::Process proc_;
    poe::LocalPlayerLocator locator_;
    std::wstring exe_ = L"PathOfExileSteam.exe";
    std::string status_ = "Waiting for Path of Exile…";
    std::optional<poe::PlayerSnapshot> player_;
    std::optional<poe::FlaskBarSnapshot> flasks_;
    std::optional<poe::BuffsSnapshot> buffs_;
    std::chrono::steady_clock::time_point next_attach_{};
    std::chrono::steady_clock::time_point next_poll_{};
    std::chrono::steady_clock::time_point next_aob_{};
    bool always_on_top_ = false;
};

} // namespace gui
