#include "sim/observer.hpp"

#include "sim/frame_log.hpp"

#include "base/json_line.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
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


int step(std::int64_t current, std::int64_t max) {
    return max > 0 ? static_cast<int>(current * 20 / max) : 0;
}

int step(const VitalPool& p) {
    return step(p.current, p.max);
}


}  // namespace

void log_move(const MoveRecord& r) {
    EventSink& log = events();
    auto e = log.event(r.blink ? "blink" : "travel");
    e.add("v", kMoveVersion);
    e.add("trial", r.trial).add("skill", static_cast<int>(r.skill));
    e.add("from", r.from).add("aim", r.aim);
    e.add("aimed", dist(r.aim, r.from)).add("out", r.out);
    if (r.since_travel >= 0.0f) {
        e.add("since_travel", r.since_travel);
    }
    if (r.since_blink >= 0.0f) {
        e.add("since_blink", r.since_blink);
    }
    if (r.chain_s >= 0.0f) {
        e.add("chain_s", r.chain_s);
    }
    if (!r.blink) {
        e.add("attack_s", r.attack_s);
        if (r.after_land >= 0.0f) {
            e.add("after_land", r.after_land);
        }
        e.add("takeoff_s", r.takeoff_s).add("takeoff", r.takeoff);
        e.add("flight_s", r.flight_s).add("blinked", r.blinked).add("stalled", r.stalled);
        e.add("stood_s", r.stood_s);
    }
    e.add("landed", r.landed).add("went", r.went);
    e.add("move_speed", r.move_speed).add("travel_distance", r.travel_distance);
    e.add("window_s", r.window_s).add("end", r.end);
    if (r.window_s > 0.0f) {
        e.add("rate", dist(r.from, r.end) / r.window_s);
    }
    log.write(std::move(e));
}

std::optional<MoveRecord> read_move(std::string_view line) {
    const auto l = JsonLine::parse(line);
    if (!l || l->integer("v") != kMoveVersion) {
        return std::nullopt;
    }
    const auto ev = l->ev();
    if (ev != "travel" && ev != "blink") {
        return std::nullopt;
    }
    const auto f = [&](const char* key, float none) {
        return static_cast<float>(l->num(key).value_or(none));
    };
    const auto p = [&](const char* key) { return l->point(key).value_or(GridPoint{}); };
    MoveRecord r;
    r.blink = ev == "blink";
    r.trial = l->boolean("trial").value_or(false);
    r.chain_s = f("chain_s", -1.0f);
    r.skill = static_cast<std::int16_t>(l->integer("skill").value_or(0));
    r.from = p("from");
    r.aim = p("aim");
    r.out = l->boolean("out").value_or(false);
    r.since_travel = f("since_travel", -1.0f);
    r.since_blink = f("since_blink", -1.0f);
    r.attack_s = f("attack_s", 0.0f);
    r.after_land = f("after_land", -1.0f);
    r.takeoff_s = f("takeoff_s", 0.0f);
    r.takeoff = p("takeoff");
    r.flight_s = f("flight_s", 0.0f);
    r.blinked = l->boolean("blinked").value_or(false);
    r.stalled = l->boolean("stalled").value_or(false);
    r.stood_s = f("stood_s", 0.0f);
    r.landed = p("landed");
    r.went = f("went", 0.0f);
    r.move_speed = static_cast<int>(l->integer("move_speed").value_or(0));
    r.travel_distance = static_cast<int>(l->integer("travel_distance").value_or(0));
    r.window_s = f("window_s", 0.0f);
    r.end = p("end");
    return r;
}

std::optional<ItemEvent> read_item(const JsonLine& l) {
    if (l.ev() != "item") {
        return std::nullopt;
    }
    ItemEvent out;
    out.id = static_cast<std::int32_t>(l.integer("id").value_or(0));
    if (l.str("what").value_or("") == "gone") {
        return out;
    }
    GroundItem it;
    it.id = out.id;
    it.name = l.str("name").value_or("");
    it.path = l.str("path").value_or("");
    it.at = l.point("pos").value_or(GridPoint{});
    const auto rarity = l.str("rarity").value_or("");
    for (std::uint8_t r = 0; r < std::size(kRarityNames); ++r) {
        if (rarity == kRarityNames[r]) {
            it.rarity = r;
        }
    }
    out.item = std::move(it);
    return out;
}

std::optional<MapPoi> read_poi(const JsonLine& l) {
    if (l.ev() != "poi") {
        return std::nullopt;
    }
    const auto kind = poi_kind_named(l.str("kind").value_or(""));
    if (!kind) {
        return std::nullopt;
    }
    MapPoi p;
    p.id = static_cast<std::int32_t>(l.integer("id").value_or(0));
    p.kind = *kind;
    p.icon = l.str("icon").value_or("");
    p.at = l.point("pos").value_or(GridPoint{});
    p.hidden = l.boolean("hidden").value_or(false);
    p.targetable = l.boolean("targetable").value_or(false);
    p.opened = l.boolean("opened").value_or(false);
    p.encounter = l.boolean("encounter").value_or(false);
    p.progress = static_cast<std::uint8_t>(l.integer("progress").value_or(0));
    return p;
}

void log_decision(const PilotSnapshot& pilot) {
    EventSink& log = events();
    const auto& d = pilot.decision;
    const auto object = [](const Task& t) {
        Event o;
        o.add("kind", task_kind_name(t.key.kind)).add("id", t.key.id).add("label", t.label);
        if (t.why_not != nullptr) {
            o.add("why_not", t.why_not);
        } else {
            o.add("worth", t.worth).add("cost", t.cost_s).add("risk", t.risk).add("rate", t.rate);
            if (t.tier == Tier::Safety) {
                o.add("safety", true);
            }
        }
        return std::move(o).finish();
    };
    const auto list = [&](const std::vector<const Task*>& tasks) {
        std::string out = "[";
        for (std::size_t i = 0; i < tasks.size() && i < kDecisionTasks; ++i) {
            out += i > 0 ? "," : "";
            out += object(*tasks[i]);
        }
        return out + "]";
    };
    const Task* chosen =
        d.chosen >= 0 ? &d.tasks[static_cast<std::size_t>(d.chosen)] : nullptr;
    std::vector<const Task*> offered;
    std::vector<const Task*> vetoed;
    for (const auto& t : d.tasks) {
        (t.why_not == nullptr ? offered : vetoed).push_back(&t);
    }
    // Best first; the chosen one (kept by the Arbiter's margin, it may not
    // be the best) is always among those written.
    std::stable_sort(offered.begin(), offered.end(),
                     [](const Task* a, const Task* b) { return a->rate > b->rate; });
    if (const auto at = std::find(offered.begin(), offered.end(), chosen);
        chosen != nullptr && at != offered.end() &&
        static_cast<std::size_t>(at - offered.begin()) >= kDecisionTasks) {
        std::rotate(offered.begin() + (kDecisionTasks - 1), at, at + 1);
    }

    auto e = log.event("decision");
    e.add("v", kDecisionVersion);
    if (chosen != nullptr) {
        e.raw("chosen", object(*chosen));
    }
    e.add("why", d.why).add("lock", lock_name(d.lock));
    e.add("mode", pilot_mode_name(pilot.mode)).add("note", pilot.note);
    e.add("did", intent_name(pilot.did));
    if (pilot.did != Intent::Do::Wait && pilot.did != Intent::Do::Route) {
        e.add("at", pilot.did_at);
    }
    e.add("careful", pilot.careful).add("danger", pilot.danger).add("health", pilot.health);
    e.add("threat", pilot.threat).add("crowd", pilot.crowd).add("enclosed", pilot.enclosed);
    e.add("offered", static_cast<std::int64_t>(offered.size()));
    e.add("vetoed", static_cast<std::int64_t>(vetoed.size()));
    e.raw("tasks", list(offered)).raw("not", list(vetoed));
    log.write(std::move(e));
}

void log_input(const InputEvent& e) {
    EventSink& log = events();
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

void Observer::resume(const std::vector<std::string>& lines) {
    const auto head = lines.empty() ? std::nullopt : JsonLine::parse(lines.front());
    if (!head) {
        return;
    }
    reset(head->area());
    for (const auto& text : lines) {
        const auto l = JsonLine::parse(text);
        if (!l) {
            continue;
        }
        const auto ev = l->ev();
        const auto what = l->str("what").value_or("");
        if (ev == "ui") {
            ui_ = {l->boolean("state").value_or(false), l->strings("panels").value_or(std::vector<std::string>{})};
        } else if (ev == "player") {
            pos_ = l->point("pos").value_or(pos_);
        } else if (ev == "vitals") {
            const auto v = [&](const char* k) { return l->integer(k).value_or(0); };
            vitals_ = {step(v("life"), v("life_max")), static_cast<int>(v("life_max")),
                       step(v("mana"), v("mana_max")), static_cast<int>(v("mana_max")),
                       step(v("es"), v("es_max")),     static_cast<int>(v("es_max"))};
        } else if (ev == "action") {
            const auto id = l->str("skill").value_or("0");
            skill_ = static_cast<std::int16_t>(std::strtoul(id.c_str(), nullptr, 16));
            using_ = l->boolean("using").value_or(false);
        } else if (ev == "buff") {
            const std::pair<std::string, std::int32_t> b{
                l->str("name").value_or(""), static_cast<std::int32_t>(l->integer("source").value_or(0))};
            if (what == "gained") {
                buffs_.insert(b);
            } else {
                buffs_.erase(b);
            }
        } else if (ev == "flask") {
            const auto slot = l->integer("slot").value_or(0) - 1;
            if (slot >= 0 && slot < kFlaskSlots) {
                flasks_[static_cast<std::size_t>(slot)] = l->str("key").value_or("");
            }
        } else if (ev == "item") {
            if (const auto i = read_item(*l)) {
                if (i->item) {
                    items_[i->id] = *i->item;
                } else {
                    items_.erase(i->id);
                }
            }
        } else if (ev == "poi") {
            if (const auto p = read_poi(*l)) {
                pois_[p->id] = p->state();
            }
        } else if (ev == "door") {
            doors_[static_cast<std::int32_t>(l->integer("id").value_or(0))] =
                l->boolean("closed").value_or(false);
        } else if (ev == "walk") {
            walk_written_ = true;
        } else if (ev == "autoplay") {
            running_ = l->boolean("running").value_or(false);
            learning_ = l->boolean("learning").value_or(false);
            to_ = l->point("to");
            mode_ = pilot_mode_named(l->str("mode").value_or(""));
        }
    }
}

void Observer::tick(const FrameSnapshot& snap, std::chrono::steady_clock::time_point now) {
    EventSink& log = events();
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

    if (snap.life) {
        const auto& l = *snap.life;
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
            const auto now = slot.occupied ? slot.key : std::string{};
            if (now != flasks_[i]) {
                flasks_[i] = now;
                auto e = log.event("flask");
                e.add("slot", slot.index + 1).add("name", slot.name).add("key", slot.key);
                e.add("base", slot.base_name);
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
        if (fresh) {
            // The cells it blocks: x0,y0 (in) to x1,y1 (out).
            e.raw("rect", "[" + std::to_string(door.x0) + "," + std::to_string(door.y0) + "," +
                              std::to_string(door.x1) + "," + std::to_string(door.y1) + "]");
        }
        log.write(std::move(e));
    }

    if (!walk_written_ && activity.walk) {
        walk_written_ = true;
        const auto& w = *activity.walk;
        const auto name = walk_file_name(w);
        auto e = log.event("walk");
        e.add("file", name).add("width", w.width).add("height", w.height);
        e.add("bytes_per_row", w.bytes_per_row).add("min_walk", static_cast<std::int32_t>(w.min_walk));
        log.write(std::move(e));
        log.write_file(name, w.packed);
    }

    if (snap.explore.running != running_ || snap.explore.learning != learning_ ||
        snap.explore.destination != to_ || snap.pilot.mode != mode_) {
        running_ = snap.explore.running;
        learning_ = snap.explore.learning;
        to_ = snap.explore.destination;
        mode_ = snap.pilot.mode;
        auto e = log.event("autoplay");
        e.add("running", running_);
        if (to_) {
            e.add("to", *to_);
        }
        if (learning_) {
            e.add("learning", true);
        }
        e.add("mode", pilot_mode_name(mode_)).add("note", snap.pilot.note);
        log.write(std::move(e));
    }

    const auto& d = snap.pilot.decision;
    const std::optional<TaskKey> chosen =
        d.chosen >= 0 ? std::optional<TaskKey>(d.tasks[static_cast<std::size_t>(d.chosen)].key)
                      : std::nullopt;
    // Decisions are made only while the Pilot acts (a hold leaves none).
    const bool deciding = snap.explore.running && !d.tasks.empty();
    if (deciding && (chosen != chosen_ || snap.pilot.careful != careful_)) {
        log_decision(snap.pilot);
    }
    if (deciding || !snap.explore.running) {
        chosen_ = deciding ? chosen : std::nullopt;
        careful_ = deciding && snap.pilot.careful;
    }
}

}  // namespace poe::sim
