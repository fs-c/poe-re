#include "sim/observer.hpp"

#include <cstdio>
#include <string_view>

namespace poe::sim {
namespace {

const char* input_kind(InputEvent::Kind k) {
    using Kind = InputEvent::Kind;
    switch (k) {
        case Kind::Key:
            return "key";
        case Kind::KeyUp:
            return "keyup";
        case Kind::Down:
            return "down";
        case Kind::Up:
            return "up";
        case Kind::Move:
            return "move";
        case Kind::Wheel:
            return "wheel";
    }
    return "?";
}

// FNV-1a: names a walk grid's side file by its content.
std::uint64_t fnv1a(const std::vector<std::uint8_t>& bytes) {
    std::uint64_t h = 0xcbf29ce484222325ull;
    for (const auto b : bytes) {
        h = (h ^ b) * 0x100000001b3ull;
    }
    return h;
}

int step(const VitalPool& p) {
    return p.max > 0 ? p.current * 20 / p.max : 0;
}

}  // namespace

void log_input(EventLog& log, const InputEvent& e) {
    using Kind = InputEvent::Kind;
    auto ev = log.event("input");
    ev.add("what", input_kind(e.kind));
    if (e.kind != Kind::Move) {
        ev.add("code", e.code);
    }
    if (e.kind != Kind::Key && e.kind != Kind::KeyUp && e.kind != Kind::Wheel) {
        ev.add("pos", GridPoint{e.x, e.y});
    }
    if (e.ui) {
        ev.add("ui", true);
    }
    log.write(std::move(ev));
}

void Observer::reset(int area) {
    *this = Observer{};
    area_ = area;
}

void Observer::tick(const FrameSnapshot& snap, std::chrono::steady_clock::time_point now,
                    EventLog& log) {
    if (!log.on()) {
        // Turned on again, everything is new.
        reset(-1);
        return;
    }
    if (log.area() != area_) {
        reset(log.area());
    }
    if (snap.game_ui) {
        std::pair<bool, std::vector<std::string>> ui{snap.game_ui->state_above, {}};
        for (const auto& panel : snap.game_ui->panels) {
            const auto& e = panel.element;
            char text[64];
            std::snprintf(text, sizeof(text), "%d@%.0f,%.0f %.0fx%.0f", panel.index, e.x, e.y,
                          e.w, e.h);
            ui.second.emplace_back(text);
        }
        if (ui != ui_) {
            ui_ = std::move(ui);
            auto e = log.event("ui");
            e.add("state", ui_.first).add("panels", ui_.second);
            log.write(std::move(e));
        }
    }

    const auto& activity = snap.activity;
    if (!activity.valid) {
        return;
    }

    if (activity.pos != pos_ && now - moved_at_ >= kMoveEvery) {
        pos_ = activity.pos;
        moved_at_ = now;
        auto e = log.event("player");
        e.add("pos", pos_);
        log.write(std::move(e));
    }

    if (snap.player && snap.player->life) {
        const auto& l = *snap.player->life;
        const std::array<int, 6> v{step(l.life), l.life.max, step(l.mana),
                                   l.mana.max,   step(l.es),  l.es.max};
        if (v != vitals_) {
            vitals_ = v;
            auto e = log.event("vitals");
            e.add("life", l.life.current).add("life_max", l.life.max);
            e.add("mana", l.mana.current).add("mana_max", l.mana.max);
            e.add("es", l.es.current).add("es_max", l.es.max);
            log.write(std::move(e));
        }
    }

    if (snap.skills) {
        const auto& s = *snap.skills;
        const std::int16_t skill = s.current_action != 0 ? s.current_skill_id : 0;
        if (skill != skill_ || s.using_skill != using_) {
            skill_ = skill;
            using_ = s.using_skill;
            char id[8];
            std::snprintf(id, sizeof(id), "0x%04x", static_cast<unsigned>(skill) & 0xFFFF);
            auto e = log.event("action");
            e.add("skill", id).add("using", using_).add("pos", activity.pos);
            log.write(std::move(e));
        }
    }

    if (snap.buffs) {
        std::set<std::pair<std::string, std::int32_t>> now_buffs;
        for (const auto& b : snap.buffs->buffs) {
            if (!b.name.empty()) {
                now_buffs.emplace(b.name, b.source_id);
            }
        }
        const auto diff = [&](const auto& from, const auto& to, const char* what) {
            for (const auto& buff : from) {
                if (!to.contains(buff)) {
                    auto e = log.event("buff");
                    e.add("what", what).add("name", buff.first).add("source", buff.second);
                    if (std::string_view(what) == "gained") {
                        for (const auto& b : snap.buffs->buffs) {
                            if (b.name == buff.first && b.source_id == buff.second &&
                                b.timed()) {
                                e.add("duration", b.max_time);
                                break;
                            }
                        }
                    }
                    log.write(std::move(e));
                }
            }
        };
        diff(now_buffs, buffs_, "gained");
        diff(buffs_, now_buffs, "lost");
        buffs_ = std::move(now_buffs);
    }

    if (snap.flasks) {
        for (const auto& slot : snap.flasks->slots) {
            const auto i = static_cast<std::size_t>(slot.index);
            const auto now = slot.occupied
                                 ? std::pair<std::string, std::int32_t>{slot.key, slot.entity_id}
                                 : std::pair<std::string, std::int32_t>{};
            if (now != flasks_[i]) {
                flasks_[i] = now;
                auto e = log.event("flask");
                e.add("slot", slot.index + 1).add("name", slot.name).add("key", slot.key);
                e.add("base", slot.base_name).add("id", slot.entity_id);
                log.write(std::move(e));
            }
        }
    }

    std::unordered_map<std::int32_t, GroundItem> items;
    for (const auto& it : activity.ground_items) {
        if (!items_.contains(it.id)) {
            auto e = log.event("item");
            e.add("what", "appear").add("id", it.id).add("name", it.name);
            e.add("rarity", kRarityNames[it.rarity]).add("path", it.path).add("pos", it.at);
            log.write(std::move(e));
        }
        items.emplace(it.id, it);
    }
    for (const auto& [id, it] : items_) {
        if (!items.contains(id)) {
            auto e = log.event("item");
            e.add("what", "gone").add("id", id).add("name", it.name);
            e.add("rarity", kRarityNames[it.rarity]).add("pos", it.at).add("player", activity.pos);
            log.write(std::move(e));
        }
    }
    items_ = std::move(items);

    for (const auto& poi : activity.pois) {
        const auto [it, fresh] = pois_.try_emplace(poi.id, poi.state());
        if (!fresh && it->second == poi.state()) {
            continue;
        }
        it->second = poi.state();
        auto e = log.event("poi");
        e.add("what", fresh ? "appear" : "changed").add("id", poi.id);
        e.add("kind", poi_name(poi.kind)).add("icon", poi.icon).add("pos", poi.at);
        e.add("hidden", poi.hidden).add("targetable", poi.targetable).add("opened", poi.opened);
        e.add("encounter", poi.encounter).add("progress", static_cast<std::int32_t>(poi.progress));
        log.write(std::move(e));
    }

    for (const auto& door : activity.doors) {
        const auto [it, fresh] = doors_.try_emplace(door.id, door.closed);
        if (!fresh && it->second == door.closed) {
            continue;
        }
        it->second = door.closed;
        auto e = log.event("door");
        e.add("what", fresh ? "appear" : "changed").add("id", door.id);
        e.add("pos", door.at).add("closed", door.closed);
        log.write(std::move(e));
    }

    if (!walk_written_ && activity.walk) {
        walk_written_ = true;
        const auto& w = *activity.walk;
        char name[40];
        std::snprintf(name, sizeof(name), "walk-%016llx.bin",
                      static_cast<unsigned long long>(fnv1a(w.packed)));
        auto e = log.event("walk");
        e.add("file", name).add("width", w.width).add("height", w.height);
        e.add("bytes_per_row", w.bytes_per_row).add("min_walk", static_cast<std::int32_t>(w.min_walk));
        log.write(std::move(e));
        log.write_file(name, w.packed);
    }

    if (snap.explore.running != running_ || snap.pilot.mode != mode_) {
        running_ = snap.explore.running;
        mode_ = snap.pilot.mode;
        auto e = log.event("autoplay");
        e.add("running", running_).add("mode", pilot_mode_name(mode_)).add("note", snap.pilot.note);
        log.write(std::move(e));
    }
}

}  // namespace poe::sim
