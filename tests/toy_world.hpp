#pragma once

#include "game/activity.hpp"
#include "game/controls.hpp"
#include "game/life.hpp"
#include "game/skills.hpp"
#include "sim/auto_play.hpp"

#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

// A world for auto-play to play in, without the game: what it sees each tick
// (ActivitySnapshot, SkillsSnapshot, LifeSnapshot) and what becomes of what
// it hands over (Controls). Crude on purpose. It has what auto-play's
// decisions hang on, as far as the game is known to behave that way:
//
//   the player  walks toward the last Move click at `walk_speed`: straight
//               where the floor is open all the way, else round what is in
//               between when there is a way within kWalkRound cells (the
//               game finds its way to a click), else not at all; its action
//               shows as the game's does (Move, the attack, Interact), from
//               the tick after the call
//   the attack  takes `attack.time_s`; its hit lands `attack.hit_at` of the
//               way through on every monster within `attack.radius` of where
//               it was aimed. A Move during it is held until the hit lands
//               and then cuts the rest; another cast during it is dropped
//   Interact    walks to the entity and, there, picks the item up or opens
//               the chest (which drops what it holds)
//   monsters    stand, or chase the player within `aggro` cells at `speed`
//               and hit it for `hit` life a second within kMelee; take a
//               hit less their `resist`; dead at 0 life, gone from the list,
//               dropping `drop`
//   knowledge   monsters, items and chests are listed within kKnownRange of
//               the player; items and chests seen stay listed
//
// Not modelled: movement skills, doors, anything that takes a click to take
// (a click here always takes), monsters that cannot be attacked, the server
// (everything happens on the tick).
//
// Everything is on a fixed tick (kTick) from a fixed start, so a scenario
// plays the same every time.

namespace poe::sim {

struct ToyMonster {
    std::int32_t id = 0;
    double x = 0.0;
    double y = 0.0;
    std::uint8_t rarity = kRarityNormal;
    int life = 100;
    int life_max = 100;
    // Chasing: within `aggro` cells of the player, at `speed` cells a second.
    float aggro = 0.0f;
    float speed = 0.0f;
    // Life a second off the player while within kMelee of it.
    float hit = 0.0f;
    // The share of a hit it does not take (the attack's tooltip knows
    // nothing of it).
    float resist = 0.0f;
    // The name of the item it drops, empty for none.
    std::string drop;
};

class ToyWorld final : public Controls {
   public:
    using Clock = std::chrono::steady_clock;

    static constexpr float kTick = 1.0f / 30.0f;
    static constexpr float kMelee = 6.0f;
    // An Interact walk ends this close to its entity.
    static constexpr float kTouch = 3.0f;
    // How far out of the way a walk goes round what is between the player
    // and a click.
    static constexpr int kWalkRound = 24;
    static constexpr char kAttackId[] = "toy_attack";
    static constexpr std::int16_t kAttackSkill = 0x0200;

    // Open floor w x h cells, but for `margin` cells of wall all round.
    [[nodiscard]] static std::shared_ptr<WalkMap> room(int w, int h, int margin = 16);
    // Wall over x0..x1, y0..y1 (half-open).
    static void wall(WalkMap& walk, int x0, int y0, int x1, int y1);
    // A layout exported with poe_mem.py export-layout: <stem>.json and
    // <stem>.walk. Nothing when it cannot be read.
    struct Layout {
        std::shared_ptr<WalkMap> walk;
        GridPoint start{};
    };
    [[nodiscard]] static std::optional<Layout> layout(const std::string& stem);

    ToyWorld(std::shared_ptr<const WalkMap> walk, GridPoint start);

    // ---- What is in it ----------------------------------------------------
    std::int32_t add_monster(GridPoint at, std::uint8_t rarity, int life);
    // By its id; null once dead.
    [[nodiscard]] ToyMonster* monster(std::int32_t id);
    std::int32_t add_item(GridPoint at, std::string name,
                          std::uint8_t rarity = kRarityNormal,
                          std::string path = "Metadata/Items/Currency/CurrencyToy");
    // A chest; `drops` are the names of the items it holds.
    std::int32_t add_chest(GridPoint at, MapPoiKind kind = MapPoiKind::Chest,
                           std::vector<std::string> drops = {});

    struct Attack {
        float time_s = 0.5f;
        float hit_at = 0.6f;
        int damage = 100;
        float radius = 12.0f;
    } attack;
    float walk_speed = 45.0f;  // sim/movement.hpp kWalkSpeed
    int life_max = 1000;
    // Life a second the player gets back.
    float regen = 0.0f;

    // ---- One tick ---------------------------------------------------------
    // Advances the world by kTick: the calls made since the last step take
    // effect, and the snapshots are as of after it.
    void step();

    [[nodiscard]] Clock::time_point now() const;
    [[nodiscard]] float seconds() const { return static_cast<float>(tick_) * kTick; }
    [[nodiscard]] const ActivitySnapshot& activity() const { return activity_; }
    [[nodiscard]] const SkillsSnapshot& skills() const { return skills_; }
    [[nodiscard]] const LifeSnapshot& life() const { return life_; }
    [[nodiscard]] GridPoint pos() const {
        return {static_cast<int>(px_), static_cast<int>(py_)};
    }
    // Puts the player somewhere else, standing.
    void place(GridPoint at);

    // ---- Controls ---------------------------------------------------------
    void cast(const SkillSnapshot& skill, GridPoint at) override;
    void move(std::uint16_t move_key, GridPoint at) override;
    void interact(std::int32_t entity_id, GridPoint at) override;

    // ---- What happened ----------------------------------------------------
    // Every call auto-play made, in order.
    struct Call {
        int tick = 0;
        char what = ' ';  // 'c' cast, 'm' move, 'i' interact
        GridPoint at{};
        std::int32_t entity = 0;
        friend bool operator==(const Call&, const Call&) = default;
    };
    std::vector<Call> calls;
    // Casts made while a swing was on (the game would drop them), and the
    // furthest out a move or cast was aimed from where the player stood.
    int dropped_casts = 0;
    float furthest_aim = 0.0f;
    // Ids of what was killed, picked up and opened, in order.
    std::vector<std::int32_t> killed;
    std::vector<std::int32_t> picked_up;
    std::vector<std::int32_t> opened;
    // The lowest the player's life has been.
    int lowest_life = 0;
    // Location cells walked.
    double walked = 0.0;

    [[nodiscard]] int count(char what) const;
    [[nodiscard]] bool was_killed(std::int32_t id) const;
    [[nodiscard]] bool was_picked_up(std::int32_t id) const;
    [[nodiscard]] bool was_opened(std::int32_t id) const;

   private:
    enum class Act { Idle, Walk, Swing, Interact };

    struct Item {
        GroundItem item;
        bool seen = false;
    };
    struct Chest {
        MapPoi poi;
        std::vector<std::string> drops;
        bool seen = false;
    };

    // Sets out for `to`: the way there (way_), empty when there is none.
    void set_out(GridPoint to);
    // `len` cells along way_; false once it is at its end.
    bool walk_on(double len);
    void hit_lands();
    void arrive();
    void snapshot();

    std::shared_ptr<const WalkMap> walk_;
    int tick_ = 0;
    double px_ = 0.0;
    double py_ = 0.0;
    double life_now_ = 0.0;
    Act act_ = Act::Idle;
    // Walk: where to. Swing: where it is aimed, how far in, whether its hit
    // has landed, and a Move held meanwhile. Interact: its entity.
    GridPoint target_{};
    // Walk, Interact: the cells still to walk to, the next one first.
    std::vector<GridPoint> way_;
    std::size_t way_i_ = 0;
    float swing_s_ = 0.0f;
    bool swing_hit_ = false;
    std::optional<GridPoint> held_move_;
    std::int32_t interact_id_ = 0;
    // The calls of this tick, taking effect at the next step.
    struct Pending {
        char what = ' ';
        GridPoint at{};
        std::int32_t entity = 0;
    };
    std::vector<Pending> pending_;

    std::int32_t next_id_ = 100;
    std::vector<ToyMonster> monsters_;
    std::vector<Item> items_;
    std::vector<Chest> chests_;

    ActivitySnapshot activity_;
    SkillsSnapshot skills_;
    LifeSnapshot life_;
};

// Auto-play playing in a ToyWorld: one AutoPlay tick, then one step of the
// world, as the Sim's tick does against the game.
struct ToyRun {
    ToyWorld& world;
    AutoPlayConfig cfg;
    AutoPlay auto_play{Planning::NextTick};
    AutoPlayFrame frame;

    explicit ToyRun(ToyWorld& w);

    void tick(const AutoPlayCommands& commands = {}, PilotHold hold = PilotHold::None);
    // Ticks until `done()` says so or `max_s` seconds have gone by; whether
    // it did.
    template <typename Done>
    bool until(Done&& done, float max_s) {
        const float end = world.seconds() + max_s;
        while (world.seconds() < end) {
            tick();
            if (done()) {
                return true;
            }
        }
        return false;
    }
    // Explores: toggled on, until auto-play goes off again or `max_s`.
    bool explore(float max_s);
};

}  // namespace poe::sim
