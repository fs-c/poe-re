#include "game/census.hpp"

#include "game/activity.hpp"
#include "game/handle.hpp"
#include "game/offsets.hpp"
#include "game/std_map.hpp"

#include <cmath>

namespace poe {
namespace {

constexpr int kMaxAwake = 4096;
constexpr int kMaxSleep = 16384;

// Every entity of one of the EntityManager's lists.
void read_list(const Game& game, std::uintptr_t area, std::uint32_t map, int max,
               std::vector<Sighting>& out) {
    const auto head =
        game.read<std::uintptr_t>(area + off::kAreaEntityManager + map);
    if (!head || !plausible_ptr(*head)) {
        return;
    }
    walk_std_map(game, *head, max, [&](const StdMapNode& node) {
        if (!plausible_ptr(node.value)) {
            return;
        }
        const auto id = static_cast<std::uint32_t>(entity_id(game, node.value));
        if (id != 0) {
            out.push_back({id, node.value});
        }
    });
}

std::int32_t life_now(const Game& game, std::uintptr_t life) {
    return game.read<std::int32_t>(life + off::kLifePoolLife + off::kPoolCurrent)
        .value_or(0);
}

const char* change_name(CensusChange c) {
    switch (c) {
        case CensusChange::Appear:
            return "appear";
        case CensusChange::Gone:
            return "gone";
        case CensusChange::Sleep:
            return "sleep";
        case CensusChange::Wake:
            return "wake";
    }
    return "?";
}

}  // namespace

void EntityCensus::reset() {
    book_.reset();
    info_.clear();
    next_awake_ = {};
    next_sleep_ = {};
}

void EntityCensus::tick(const Game& game, std::uintptr_t area, GridPoint pos,
                        std::chrono::steady_clock::time_point now, EventLog& log) {
    if (area != area_) {
        area_ = area;
        reset();
        if (area != 0) {
            log.set_area(++areas_);
            char addr[24];
            std::snprintf(addr, sizeof(addr), "0x%llx",
                          static_cast<unsigned long long>(area));
            auto e = log.event("area");
            e.add("address", addr).add("player", pos);
            log.write(std::move(e));
        }
    }
    if (area == 0 || !log.on()) {
        // Turned on again later, everything there is then appears.
        reset();
        return;
    }
    if (now < next_awake_) {
        return;
    }
    next_awake_ = now + kAwakeEvery;
    const bool full = now >= next_sleep_;
    if (full) {
        next_sleep_ = now + kSleepEvery;
    }
    std::vector<Sighting> awake;
    std::vector<Sighting> sleep;
    read_list(game, area, off::kEntityMgrAwakeMap, kMaxAwake, awake);
    if (full) {
        read_list(game, area, off::kEntityMgrSleepMap, kMaxSleep, sleep);
    }
    std::unordered_map<std::uint32_t, std::uintptr_t> address;
    for (const auto* list : {&awake, &sleep}) {
        for (const auto& s : *list) {
            address[s.id] = s.address;
        }
    }
    apply(game, book_.pass(awake, full ? &sleep : nullptr), address, pos, log);

    // The awake ones move and die.
    for (const auto& s : awake) {
        const auto it = info_.find(s.id);
        if (it == info_.end()) {
            continue;
        }
        Info& info = it->second;
        if (const auto at = read_cell(game, s.address)) {
            info.at = *at;
        }
        if (info.life == 0) {
            continue;
        }
        const bool alive = life_now(game, info.life) > 0;
        if (info.alive && !alive) {
            auto e = log.event("died");
            e.add("id", s.id).add("path", info.path).add("pos", info.at).add("player", pos);
            log.write(std::move(e));
        }
        info.alive = alive;
    }
}

void EntityCensus::apply(const Game& game, const std::vector<CensusBook::Change>& changes,
                         const std::unordered_map<std::uint32_t, std::uintptr_t>& address,
                         GridPoint pos, EventLog& log) {
    for (const auto& c : changes) {
        const auto addr = address.find(c.id);
        if (c.what == CensusChange::Appear && addr != address.end()) {
            Info info;
            if (const auto path = read_entity_path(game, addr->second)) {
                info.path = utf8_from_wide(*path);
            }
            const auto at = read_cell(game, addr->second);
            info.at = at.value_or(GridPoint{});
            std::vector<std::string> comps;
            if (const auto handle = read_handle(game, addr->second)) {
                comps = read_component_names(game, *handle);
                info.life = read_components(game, *handle).get(Component::Life);
                info.alive = info.life != 0 && life_now(game, info.life) > 0;
            }
            auto e = log.event("entity");
            e.add("what", "appear").add("id", c.id).add("path", info.path);
            e.add("list", c.awake ? "awake" : "sleep").add("player", pos);
            if (at) {
                e.add("pos", *at).add("d", static_cast<std::int32_t>(std::lround(dist(*at, pos))));
            }
            e.add("comps", comps);
            log.write(std::move(e));
            info_[c.id] = std::move(info);
            continue;
        }
        const auto it = info_.find(c.id);
        if (it == info_.end()) {
            continue;
        }
        Info& info = it->second;
        if (c.what != CensusChange::Gone && addr != address.end()) {
            if (const auto at = read_cell(game, addr->second)) {
                info.at = *at;
            }
        }
        auto e = log.event("entity");
        e.add("what", change_name(c.what)).add("id", c.id).add("path", info.path);
        e.add("list", c.awake ? "awake" : "sleep").add("player", pos).add("pos", info.at);
        e.add("d", static_cast<std::int32_t>(std::lround(dist(info.at, pos))));
        log.write(std::move(e));
        if (c.what == CensusChange::Gone) {
            info_.erase(it);
        }
    }
}

}  // namespace poe
