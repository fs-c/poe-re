#pragma once

#include "game/event_log.hpp"
#include "game/game.hpp"
#include "game/grid.hpp"

#include <chrono>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace poe {

// An entity found in one of the EntityManager's lists.
struct Sighting {
    std::uint32_t id = 0;
    std::uintptr_t address = 0;
};

enum class CensusChange : std::uint8_t {
    Appear,  // first seen (or its id names another entity now)
    Gone,    // in neither list any more
    Sleep,   // moved from the awake list to the sleep list
    Wake,    // and back
    Adopt,   // a seeded entity seen again (not logged)
};

// Which entities are in the awake and the sleep list, pass by pass, and what
// changed. The awake list is read every pass, the sleep list only on some: an
// entity gone from the awake list on a pass without the sleep list is held as
// awake until the next pass with it says whether it sleeps or is gone.
class CensusBook {
   public:
    struct Entry {
        std::uintptr_t address = 0;
        bool awake = false;
    };
    struct Change {
        CensusChange what;
        std::uint32_t id;
        bool awake;  // the list it is in now (for Gone, the one it was in)
    };

    // `sleep` is null on a pass without the sleep list.
    std::vector<Change> pass(const std::vector<Sighting>& awake,
                             const std::vector<Sighting>* sleep) {
        std::vector<Change> out;
        ++pass_;
        const auto see = [&](const Sighting& s, bool in_awake) {
            auto it = known_.find(s.id);
            if (it != known_.end() && it->second.entry.address == 0) {
                it->second.entry.address = s.address;
                out.push_back({CensusChange::Adopt, s.id, in_awake});
            }
            if (it != known_.end() && it->second.entry.address != s.address) {
                out.push_back({CensusChange::Gone, s.id, it->second.entry.awake});
                known_.erase(it);
                it = known_.end();
            }
            if (it == known_.end()) {
                known_.emplace(s.id, Known{{s.address, in_awake}, pass_});
                out.push_back({CensusChange::Appear, s.id, in_awake});
                return;
            }
            it->second.seen = pass_;
            if (it->second.entry.awake != in_awake) {
                it->second.entry.awake = in_awake;
                out.push_back(
                    {in_awake ? CensusChange::Wake : CensusChange::Sleep, s.id, in_awake});
            }
        };
        for (const auto& s : awake) {
            see(s, true);
        }
        if (sleep == nullptr) {
            return out;
        }
        for (const auto& s : *sleep) {
            see(s, false);
        }
        for (auto it = known_.begin(); it != known_.end();) {
            if (it->second.seen != pass_) {
                out.push_back({CensusChange::Gone, it->first, it->second.entry.awake});
                it = known_.erase(it);
            } else {
                ++it;
            }
        }
        return out;
    }

    // An entity known from before (the event log, on a reload), its address
    // not: the first pass that sees it adopts it.
    void seed(std::uint32_t id, bool awake) { known_[id] = Known{{0, awake}, pass_}; }

    void reset() { *this = CensusBook{}; }
    [[nodiscard]] std::size_t size() const { return known_.size(); }

   private:
    struct Known {
        Entry entry;
        std::uint64_t seen = 0;
    };
    std::unordered_map<std::uint32_t, Known> known_;
    std::uint64_t pass_ = 0;
};

// Writes to the event log every entity of the area as it appears, sleeps,
// wakes and goes ("entity"), monsters and other entities with Life as they die
// ("died"), and each area entered ("area"). Every entity counts, the client's
// own scenery and effects too. The awake list is read every kAwakeEvery, the
// sleep list every kSleepEvery.
//
// On a reload it goes on from the event log (resume): the area it was in, and
// the entities logged there, which are not logged again when still there.
class EntityCensus {
   public:
    static constexpr auto kAwakeEvery = std::chrono::milliseconds(100);
    static constexpr auto kSleepEvery = std::chrono::milliseconds(1000);

    void reset();
    // `lines`: the area's lines (EventLog::take_resume), its "area" line first.
    void resume(const std::vector<std::string>& lines);
    // Area_Tick. `pos` is the player's cell.
    void tick(const Game& game, std::uintptr_t area, GridPoint pos,
              std::chrono::steady_clock::time_point now, EventLog& log);

   private:
    struct Info {
        std::string path;
        GridPoint at{};
        std::uintptr_t life = 0;  // Life component, 0 when none
        bool alive = false;
    };

    void apply(const Game& game, const std::vector<CensusBook::Change>& changes,
               const std::unordered_map<std::uint32_t, std::uintptr_t>& address,
               GridPoint pos, EventLog& log);

    std::uintptr_t area_ = 0;
    int areas_ = 0;
    CensusBook book_;
    std::unordered_map<std::uint32_t, Info> info_;
    std::chrono::steady_clock::time_point next_awake_{};
    std::chrono::steady_clock::time_point next_sleep_{};
};

}  // namespace poe
