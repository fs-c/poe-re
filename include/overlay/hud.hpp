#pragma once

#include "poe/activity.hpp"
#include "poe/buffs.hpp"
#include "poe/flask.hpp"
#include "poe/flask_auto.hpp"
#include "poe/game.hpp"
#include "poe/low_life_pause.hpp"
#include "poe/player.hpp"
#include "poe/skill_auto.hpp"

#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string>

namespace poe::overlay {

struct SkillUseRequest {
    std::uintptr_t skill = 0;
    std::uintptr_t control = 0;
    std::uint32_t action_index = 0;
};

class Hud {
   public:
    explicit Hud(Game& game) : game_(game) {}

    void tick();
    void draw();
    // AOB scan; call from the scanner thread, not Present / Area_Tick.
    void scan_globals();
    [[nodiscard]] bool globals_ready() const { return locator_.ready(); }

    void set_on_use_flask(std::function<void(int)> fn) {
        on_use_flask_ = std::move(fn);
    }
    void set_on_use_skill(std::function<void(SkillUseRequest)> fn) {
        on_use_skill_ = std::move(fn);
    }
    void set_on_open_pause(std::function<void()> fn) {
        on_open_pause_ = std::move(fn);
    }
    void set_action_note(std::string note) {
        std::lock_guard<std::mutex> lock(mu_);
        action_note_ = std::move(note);
    }

    FlaskAutoConfig flask_config();
    void set_flask_config(FlaskAutoConfig cfg);
    SkillAutoConfig skill_config();
    void set_skill_config(SkillAutoConfig cfg);
    LowLifePauseConfig pause_config();
    void set_pause_config(LowLifePauseConfig cfg);
    ActivityConfig activity_config();
    void set_activity_config(ActivityConfig cfg);

   private:
    Game& game_;
    LocalPlayerLocator locator_;
    FlaskAutoConfig flask_auto_{};
    FlaskAutomator flask_automator_;
    SkillAutoConfig skill_auto_{};
    SkillAutomator skill_automator_;
    LowLifePauseConfig low_life_pause_{};
    LowLifePauser low_life_pauser_;
    ActivityConfig activity_cfg_{};
    ActivityTracker activity_tracker_;
    ActivitySnapshot activity_;
    std::string status_ = "waiting for instance";
    std::string action_note_;
    std::function<void(int)> on_use_flask_;
    std::function<void(SkillUseRequest)> on_use_skill_;
    std::function<void()> on_open_pause_;
    std::uintptr_t last_session_ = 0;
    std::mutex mu_;
};

}  // namespace poe::overlay
