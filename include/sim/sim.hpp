#pragma once

#include "game/activity.hpp"
#include "game/game.hpp"
#include "game/player.hpp"
#include "sim/explore.hpp"
#include "sim/flask_auto.hpp"
#include "sim/low_life_pause.hpp"
#include "sim/pilot.hpp"
#include "sim/skill_auto.hpp"
#include "sim/snapshot.hpp"

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>

namespace poe::sim {

class Sim {
   public:
    explicit Sim(Game& game) : game_(game) {}

    // AOB scan; call from the scanner thread, not Present / Area_Tick.
    void scan_globals();
    [[nodiscard]] bool globals_ready() const { return locator_.ready(); }

    void tick(Actions& actions, const std::function<void()>& request_pause);

    [[nodiscard]] FrameSnapshot snapshot() const;
    [[nodiscard]] std::optional<PlayerSnapshot> pause_player() const;

    // The camera and the player's position, read now rather than as of the
    // last tick: the game draws more often than it ticks, so a world overlay
    // projected from the snapshot trails the picture. Call from Present.
    struct LiveView {
        CameraSnapshot camera;
        float x = 0.0f;
        float y = 0.0f;
    };
    [[nodiscard]] std::optional<LiveView> live_view() const;

    FlaskAutoConfig flask_config() const;
    void set_flask_config(FlaskAutoConfig cfg);
    SkillAutoConfig skill_config() const;
    void set_skill_config(SkillAutoConfig cfg);
    LowLifePauseConfig pause_config() const;
    void set_pause_config(LowLifePauseConfig cfg);
    CharacterConfig character_config() const;
    void set_character_config(CharacterConfig cfg);
    ActivityConfig activity_config() const;
    void set_activity_config(ActivityConfig cfg);
    // Auto-play: explore the area, fighting on the way. Stops on area change
    // and when the area is explored. Starting again resumes from what is
    // already covered.
    void toggle_auto_play();
    // Any thread. Human input that reaches the game: auto-play waits until
    // there has been none for ExploreConfig::manual_pause_s.
    void note_manual_input();
    ExploreConfig explore_config() const;
    void set_explore_config(ExploreConfig cfg);
    PilotConfig pilot_config() const;
    void set_pilot_config(PilotConfig cfg);

    // Set when flask slot lines were copied onto flask rules and should be
    // written to the ini.
    [[nodiscard]] bool take_config_dirty();

   private:
    void reset_automators();
    void publish(FrameSnapshot snap);

    Game& game_;
    LocalPlayerLocator locator_;
    FlaskAutoConfig flask_auto_{};
    FlaskAutomator flask_automator_;
    SkillAutoConfig skill_auto_{};
    SkillAutomator skill_automator_;
    LowLifePauseConfig low_life_pause_{};
    LowLifePauser low_life_pauser_;
    CharacterConfig character_{};
    ActivityConfig activity_cfg_{};
    ActivityTracker activity_tracker_;
    Explorer explorer_;
    ExploreConfig explore_cfg_{};
    bool toggle_auto_play_ = false;
    // steady_clock ticks of the last human input, 0 for none.
    std::atomic<std::int64_t> manual_at_{0};
    // The escape menu is open: input then belongs to the menu, not the game.
    std::atomic<bool> paused_{false};
    Pilot pilot_;
    PilotConfig pilot_cfg_{};
    FrameSnapshot snap_;
    std::uintptr_t last_session_ = 0;
    bool config_dirty_ = false;
    mutable std::mutex mu_;
};

}  // namespace poe::sim
