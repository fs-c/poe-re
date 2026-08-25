#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string>

#include "poe/activity.hpp"
#include "poe/buffs.hpp"
#include "poe/flask.hpp"
#include "poe/flask_auto.hpp"
#include "poe/low_life_pause.hpp"
#include "poe/player.hpp"
#include "poe/process.hpp"

namespace gui {

class Inspector {
   public:
    void tick();
    void draw();

    void set_always_on_top(bool enabled) { always_on_top_ = enabled; }
    [[nodiscard]] bool always_on_top() const { return always_on_top_; }

    void set_in_process(bool enabled) { in_process_ = enabled; }
    void set_overlay(bool enabled) { overlay_ = enabled; }
    void set_heading(std::string heading) { heading_ = std::move(heading); }
    void set_on_use_flask(std::function<void(int)> fn) {
        on_use_flask_ = std::move(fn);
    }
    void set_on_open_pause(std::function<void()> fn) {
        on_open_pause_ = std::move(fn);
    }
    void set_action_note(std::string note) {
        std::lock_guard<std::mutex> lock(mu_);
        action_note_ = std::move(note);
    }

    [[nodiscard]] poe::Process& process() { return proc_; }

   private:
    void try_attach();

    poe::Process proc_;
    poe::LocalPlayerLocator locator_;
    poe::FlaskAutoConfig flask_auto_{};
    poe::FlaskAutomator flask_automator_;
    poe::LowLifePauseConfig low_life_pause_{};
    poe::LowLifePauser low_life_pauser_;
    poe::ActivityTracker activity_tracker_;
    poe::ActivitySnapshot activity_;
    std::wstring exe_ = L"PathOfExileSteam.exe";
    std::string heading_ = "poe-gui";
    std::string status_ = "Waiting for Path of Exile…";
    std::string action_note_;
    std::function<void(int)> on_use_flask_;
    std::function<void()> on_open_pause_;
    std::chrono::steady_clock::time_point next_attach_{};
    std::chrono::steady_clock::time_point next_aob_{};
    std::uintptr_t last_session_ = 0;
    std::mutex mu_;
    bool always_on_top_ = false;
    bool in_process_ = false;
    bool overlay_ = false;
};

}  // namespace gui
