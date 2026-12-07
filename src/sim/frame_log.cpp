#include "sim/frame_log.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>

namespace poe::sim {
namespace {

using Clock = std::chrono::steady_clock;

// ---- Writing -----------------------------------------------------------

// A float as it is: read back, the same float.
std::string num(float v) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%.9g", std::isfinite(v) ? static_cast<double>(v) : 0.0);
    return buf;
}

std::string num(std::int64_t v) {
    return std::to_string(v);
}

std::string jstr(std::string_view s) {
    std::string out;
    json_string(out, s);
    return out;
}

std::string point(GridPoint p) {
    return "[" + std::to_string(p.x) + "," + std::to_string(p.y) + "]";
}

template <typename T>
std::string list(const std::vector<T>& v) {
    std::string out = "[";
    for (std::size_t i = 0; i < v.size(); ++i) {
        out += i > 0 ? "," : "";
        out += num(v[i]);
    }
    return out + "]";
}

std::string joined(const std::vector<std::string>& parts) {
    std::string out = "[";
    for (std::size_t i = 0; i < parts.size(); ++i) {
        out += i > 0 ? "," : "";
        out += parts[i];
    }
    return out + "]";
}

const char* hold_name(PilotHold hold) {
    switch (hold) {
        case PilotHold::None:
            break;
        case PilotHold::Manual:
            return "manual";
        case PilotHold::Paused:
            return "paused";
    }
    return "";
}

// A frame's "cfg": visit_fields by their JSON keys.
struct ConfigJson {
    std::string out;

    void key(const char* k) {
        out += out.empty() ? "{" : ",";
        out += jstr(k) + ":";
    }
    void operator()(const char*, const char* k, float v) {
        key(k);
        out += num(v);
    }
    void operator()(const char*, const char* k, int v) {
        key(k);
        out += std::to_string(v);
    }
    void operator()(const char*, const char* k, bool v) {
        key(k);
        out += v ? "true" : "false";
    }
    void operator()(const char*, const char* k, const std::string& v) {
        key(k);
        out += jstr(v);
    }
    void targets(const std::array<RarityRule, 4>& rules) {
        key("targets");
        out += "[";
        for (std::size_t i = 0; i < rules.size(); ++i) {
            out += i > 0 ? "," : "";
            out += std::to_string(static_cast<int>(rules[i].policy)) + "," + num(rules[i].worth);
        }
        out += "]";
    }
    void loot_rules(const std::vector<LootRule>& rules) {
        key("loot_rules");
        out += "[";
        for (std::size_t i = 0; i < rules.size(); ++i) {
            const auto& r = rules[i];
            out += i > 0 ? "," : "";
            out += "{\"name\":" + jstr(r.name) + ",\"path\":" + jstr(r.path) +
                   ",\"min_rarity\":" + std::to_string(r.min_rarity) +
                   ",\"worth\":" + num(r.worth) + "}";
        }
        out += "]";
    }
    void activate(const std::array<ActivateRule, kMapPoiKinds>& rules) {
        key("activate");
        out += "[";
        for (std::size_t i = 0; i < rules.size(); ++i) {
            const auto& r = rules[i];
            out += i > 0 ? "," : "";
            out += std::to_string(static_cast<int>(r.policy)) + "," + num(r.worth) + "," +
                   std::to_string(r.stay_s);
        }
        out += "]";
    }
};

std::string config_json(const AutoPlayConfig& c) {
    ConfigJson j;
    visit_fields(c, j);
    return j.out + "}";
}

std::string pool(const VitalPool& p) {
    return "[" + std::to_string(p.current) + "," + std::to_string(p.max) + "," +
           std::to_string(p.reserved_flat) + "," + std::to_string(p.reserved_scale) + "]";
}

std::string stats(const StatValues& s) {
    std::string out = "[";
    for (std::size_t i = 0; i < s.values.size(); ++i) {
        out += i > 0 ? "," : "";
        out += std::to_string(s.values[i]);
    }
    return out + "]";
}

constexpr int kGranted = 1;
constexpr int kSuppressed = 2;
constexpr int kOnCooldown = 4;
constexpr int kCastable = 8;
constexpr int kTravel = 16;
constexpr int kBlink = 32;

int skill_flags(const SkillSnapshot& s) {
    return (s.granted ? kGranted : 0) | (s.suppressed ? kSuppressed : 0) |
           (s.on_cooldown ? kOnCooldown : 0) | (s.control != 0 ? kCastable : 0) |
           (s.travel ? kTravel : 0) | (s.blink ? kBlink : 0);
}

// A skill as auto-play reads it, without its place on the bar.
std::string skill_json(const SkillSnapshot& s) {
    const int flags = skill_flags(s);
    return "\"id\":" + std::to_string(s.id) + ",\"key\":" + std::to_string(s.key) +
           ",\"name\":" + jstr(s.id_name) + ",\"label\":" + jstr(s.name) +
           ",\"flags\":" + std::to_string(flags) + ",\"cd\":" + num(s.cooldown_base) +
           ",\"stats\":" + stats(s.stats) + "}";
}

std::string item_json(const GroundItem& it) {
    return "{\"id\":" + std::to_string(it.id) + ",\"at\":" + point(it.at) +
           ",\"name\":" + jstr(it.name) + ",\"rarity\":" + std::to_string(it.rarity) +
           ",\"path\":" + jstr(it.path) + "}";
}

std::string poi_json(const MapPoi& p) {
    return "{\"id\":" + std::to_string(p.id) + ",\"at\":" + point(p.at) +
           ",\"kind\":" + std::to_string(static_cast<int>(p.kind)) + ",\"icon\":" +
           jstr(p.icon) + ",\"state\":" + std::to_string(p.state()) + "}";
}

// A door without its passage, which never changes.
std::string door_json(const Door& d) {
    return "{\"id\":" + std::to_string(d.id) + ",\"at\":" + point(d.at) + ",\"rect\":[" +
           std::to_string(d.x0) + "," + std::to_string(d.y0) + "," + std::to_string(d.x1) +
           "," + std::to_string(d.y1) + "],\"closed\":" + (d.closed ? "true" : "false");
}

std::string hex(const std::vector<std::uint8_t>& bytes) {
    static constexpr char kDigits[] = "0123456789abcdef";
    std::string out;
    out.reserve(bytes.size() * 2);
    for (const auto b : bytes) {
        out += kDigits[b >> 4];
        out += kDigits[b & 0x0F];
    }
    return out;
}

// FNV-1a: names a walk grid's side file by its content.
std::uint64_t fnv1a(const std::vector<std::uint8_t>& bytes) {
    std::uint64_t h = 0xcbf29ce484222325ull;
    for (const auto b : bytes) {
        h = (h ^ b) * 0x100000001b3ull;
    }
    return h;
}

// A print of what a field says: whether it is another than the last frame's
// is told by it, so that the text is made only for what is written. (The
// game waits for the tick; in a crowded area there are hundreds of items.)
struct Print {
    std::uint64_t h = 0x9e3779b97f4a7c15ull;

    Print& add(std::uint64_t v) {
        h ^= v + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
        return *this;
    }
    Print& add(std::int64_t v) { return add(static_cast<std::uint64_t>(v)); }
    Print& add(std::int32_t v) { return add(static_cast<std::uint64_t>(v)); }
    Print& add(std::uint32_t v) { return add(static_cast<std::uint64_t>(v)); }
    Print& add(bool v) { return add(static_cast<std::uint64_t>(v ? 1 : 2)); }
    Print& add(float v) {
        std::uint32_t bits = 0;
        std::memcpy(&bits, &v, sizeof(bits));
        return add(static_cast<std::uint64_t>(bits));
    }
    Print& add(GridPoint p) { return add(p.x).add(p.y); }
    Print& add(std::string_view s) {
        return add(static_cast<std::uint64_t>(std::hash<std::string_view>{}(s)));
    }
    Print& add(const VitalPool& p) {
        return add(p.current).add(p.max).add(p.reserved_flat).add(p.reserved_scale);
    }
    Print& add(const StatValues& s) {
        for (const int v : s.values) {
            add(v);
        }
        return *this;
    }
    // Never 0: that is "not written yet".
    [[nodiscard]] std::uint64_t done() const { return h != 0 ? h : 1; }
};

// Writes `key` when what it says is another than the last frame's (or `all`).
struct Fields {
    Event& e;
    bool all;
    bool any = false;

    template <typename Make>
    void put(std::string_view key, std::uint64_t& last, const Print& now, Make&& make) {
        if (all || now.done() != last) {
            e.raw(key, make());
            last = now.done();
            any = true;
        }
    }
    void always(std::string_view key, std::string_view json) {
        e.raw(key, json);
        any = true;
    }
};

// What one kind of entity (by id) looks like now against the last frame:
// those new or changed (their JSON), those gone.
template <typename T, typename PrintOf, typename Json>
void diff(Fields& f, std::string_view key, std::string_view gone_key, const std::vector<T>& now,
          std::unordered_map<std::int32_t, FrameWriter::Seen>& last, std::uint64_t pass,
          PrintOf&& print, Json&& json) {
    if (f.all) {
        last.clear();
    }
    std::vector<std::string> changed;
    for (const auto& x : now) {
        const std::uint64_t p = print(x);
        const auto [it, fresh] = last.try_emplace(x.id, FrameWriter::Seen{p, pass});
        it->second.pass = pass;
        if (fresh || it->second.print != p) {
            it->second.print = p;
            changed.push_back(json(x, fresh));
        }
    }
    std::vector<std::int64_t> gone;
    if (last.size() != now.size()) {
        for (auto it = last.begin(); it != last.end();) {
            if (it->second.pass != pass) {
                gone.push_back(it->first);
                it = last.erase(it);
            } else {
                ++it;
            }
        }
    }
    if (!changed.empty() || f.all) {
        f.always(key, joined(changed));
    }
    if (!gone.empty()) {
        std::sort(gone.begin(), gone.end());
        f.always(gone_key, list(gone));
    }
}

// visit_fields into a print.
struct ConfigPrint {
    Print& p;

    void operator()(const char*, const char*, float v) { p.add(v); }
    void operator()(const char*, const char*, int v) { p.add(v); }
    void operator()(const char*, const char*, bool v) { p.add(v); }
    void operator()(const char*, const char*, const std::string& v) {
        p.add(std::string_view(v));
    }
    void targets(const std::array<RarityRule, 4>& rules) {
        for (const auto& r : rules) {
            p.add(static_cast<std::int32_t>(r.policy)).add(r.worth);
        }
    }
    void loot_rules(const std::vector<LootRule>& rules) {
        p.add(static_cast<std::int32_t>(rules.size()));
        for (const auto& r : rules) {
            p.add(std::string_view(r.name)).add(std::string_view(r.path)).add(r.min_rarity);
            p.add(r.worth);
        }
    }
    void activate(const std::array<ActivateRule, kMapPoiKinds>& rules) {
        for (const auto& r : rules) {
            p.add(static_cast<std::int32_t>(r.policy)).add(r.worth).add(r.stay_s);
        }
    }
};

std::uint64_t config_print(const AutoPlayConfig& c) {
    Print p;
    ConfigPrint f{p};
    visit_fields(c, f);
    return p.done();
}

// ---- Reading -----------------------------------------------------------

std::optional<std::vector<std::uint8_t>> unhex(std::string_view s) {
    const auto digit = [](char c) {
        return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
    };
    if (s.size() % 2 != 0) {
        return std::nullopt;
    }
    std::vector<std::uint8_t> out(s.size() / 2);
    for (std::size_t i = 0; i < out.size(); ++i) {
        const int hi = digit(s[2 * i]);
        const int lo = digit(s[2 * i + 1]);
        if (hi < 0 || lo < 0) {
            return std::nullopt;
        }
        out[i] = static_cast<std::uint8_t>(hi << 4 | lo);
    }
    return out;
}

float f32(double v) {
    return static_cast<float>(v);
}

// A frame's "cfg" read back by visit_fields: every field there, or none.
struct ConfigRead {
    const JsonLine& j;
    bool ok = true;

    void operator()(const char*, const char* k, float& v) {
        const auto n = j.num(k);
        ok = ok && n.has_value();
        v = f32(n.value_or(0.0));
    }
    void operator()(const char*, const char* k, int& v) {
        const auto n = j.integer(k);
        ok = ok && n.has_value();
        v = static_cast<int>(n.value_or(0));
    }
    void operator()(const char*, const char* k, bool& v) {
        const auto b = j.boolean(k);
        ok = ok && b.has_value();
        v = b.value_or(false);
    }
    void operator()(const char*, const char* k, std::string& v) {
        const auto s = j.str(k);
        ok = ok && s.has_value();
        v = s.value_or("");
    }
    void targets(std::array<RarityRule, 4>& rules) {
        const auto n = j.numbers("targets");
        if (!n || n->size() != rules.size() * 2) {
            ok = false;
            return;
        }
        for (std::size_t i = 0; i < rules.size(); ++i) {
            rules[i] = {static_cast<TargetPolicy>(static_cast<int>((*n)[2 * i])),
                        f32((*n)[2 * i + 1])};
        }
    }
    void loot_rules(std::vector<LootRule>& rules) {
        const auto objects = j.objects("loot_rules");
        if (!objects) {
            ok = false;
            return;
        }
        rules.clear();
        for (const auto& r : *objects) {
            const auto name = r.str("name");
            const auto path = r.str("path");
            const auto rarity = r.integer("min_rarity");
            const auto worth = r.num("worth");
            if (!name || !path || !rarity || !worth) {
                ok = false;
                return;
            }
            rules.push_back({*name, *path, static_cast<int>(*rarity), f32(*worth)});
        }
    }
    void activate(std::array<ActivateRule, kMapPoiKinds>& rules) {
        const auto n = j.numbers("activate");
        if (!n || n->size() != rules.size() * 3) {
            ok = false;
            return;
        }
        for (std::size_t i = 0; i < rules.size(); ++i) {
            rules[i] = {static_cast<ActivatePolicy>(static_cast<int>((*n)[3 * i])),
                        f32((*n)[3 * i + 1]), static_cast<int>((*n)[3 * i + 2])};
        }
    }
};

bool read_config(const JsonLine& j, AutoPlayConfig& c) {
    ConfigRead f{j};
    visit_fields(c, f);
    return f.ok;
}

bool read_pool(const JsonLine& j, std::string_view key, VitalPool& p) {
    const auto v = j.integers(key);
    if (!v || v->size() != 4) {
        return false;
    }
    p.current = static_cast<std::int32_t>((*v)[0]);
    p.max = static_cast<std::int32_t>((*v)[1]);
    p.reserved_flat = static_cast<std::int32_t>((*v)[2]);
    p.reserved_scale = static_cast<std::int32_t>((*v)[3]);
    return true;
}

bool read_stats(const JsonLine& j, std::string_view key, StatValues& s) {
    const auto v = j.integers(key);
    if (!v || v->size() != s.values.size()) {
        return false;
    }
    for (std::size_t i = 0; i < v->size(); ++i) {
        s.values[i] = static_cast<int>((*v)[i]);
    }
    return true;
}

template <typename T>
T* by_id(std::vector<T>& v, std::int32_t id) {
    const auto it = std::find_if(v.begin(), v.end(), [&](const T& x) { return x.id == id; });
    return it != v.end() ? &*it : nullptr;
}

template <typename T>
void erase_ids(std::vector<T>& v, const std::vector<std::int64_t>& ids) {
    std::erase_if(v, [&](const T& x) {
        return std::find(ids.begin(), ids.end(), static_cast<std::int64_t>(x.id)) != ids.end();
    });
}

}  // namespace

std::string walk_file_name(const WalkMap& walk) {
    char name[40];
    std::snprintf(name, sizeof(name), "walk-%016llx.bin",
                  static_cast<unsigned long long>(fnv1a(walk.packed)));
    return name;
}

FrameWriter::Written FrameWriter::write(Event& e, const FrameTick& tick) {
    if (!started_) {
        started_ = true;
        epoch_ = tick.now;
        n_ = 0;
        key_due_ = true;
    }
    const std::int64_t us =
        std::chrono::duration_cast<std::chrono::microseconds>(tick.now - epoch_).count();
    const bool key = key_due_ || tick.now - key_at_ >= kKeyEvery;
    const std::uint64_t pass = ++pass_;

    // Into an event of its own first: whether anything is in it decides
    // whether the tick is written at all.
    Event body;
    Fields f{body, key};
    Written out;

    f.put("cfg", cfg_, Print{}.add(config_print(tick.cfg)), [&] { return config_json(tick.cfg); });
    if (tick.commands.toggle || tick.commands.toggle_learning || tick.commands.go_to) {
        std::string cmd = "{\"toggle\":";
        cmd += tick.commands.toggle ? "true" : "false";
        cmd += ",\"learning\":";
        cmd += tick.commands.toggle_learning ? "true" : "false";
        if (tick.commands.go_to) {
            cmd += ",\"go\":" + point(*tick.commands.go_to);
        }
        f.always("cmd", cmd + "}");
    }
    f.put("hold", hold_, Print{}.add(static_cast<std::int32_t>(tick.hold)),
          [&] { return jstr(hold_name(tick.hold)); });
    f.put("state", state_, Print{}.add(tick.on).add(static_cast<std::int32_t>(tick.mode)), [&] {
        return std::string("[") + (tick.on ? "1," : "0,") +
               std::to_string(static_cast<int>(tick.mode)) + "]";
    });

    const auto& a = tick.activity;
    f.put("activity", area_,
          Print{}.add(a.valid).add(std::string_view(a.incomplete)).add(a.player_id).add(
              a.near_range),
          [&] {
              return std::string("{\"valid\":") + (a.valid ? "true" : "false") + ",\"inc\":" +
                     jstr(a.incomplete) + ",\"pid\":" + std::to_string(a.player_id) +
                     ",\"near\":" + std::to_string(a.near_range) + "}";
          });
    f.put("pos", pos_, Print{}.add(a.pos), [&] { return point(a.pos); });

    // Read again (or for the first time): everything of them is written.
    const bool skills_new = tick.skills != nullptr && !had_skills_;
    if (skills_new) {
        act_ = anim_ = pstats_ = 0;
        skills_.clear();
    }
    had_skills_ = tick.skills != nullptr;
    f.put("sk", sk_, Print{}.add(had_skills_), [&] { return had_skills_ ? "true" : "false"; });
    if (tick.skills != nullptr) {
        const auto& s = *tick.skills;
        f.put("act", act_,
              Print{}.add(s.current_skill_id).add(s.using_skill).add(s.current_action != 0),
              [&] {
                  return "[" + std::to_string(s.current_skill_id) + "," +
                         (s.using_skill ? "1," : "0,") + (s.current_action != 0 ? "1]" : "0]");
              });
        f.put("anim", anim_, Print{}.add(s.anim_elapsed).add(s.anim_duration),
              [&] { return "[" + num(s.anim_elapsed) + "," + num(s.anim_duration) + "]"; });
        f.put("pstats", pstats_, Print{}.add(s.player_stats),
              [&] { return stats(s.player_stats); });
        if (key) {
            skills_.clear();
        }
        const bool resized = skills_.size() != s.skills.size();
        skills_.resize(s.skills.size());
        std::vector<std::string> changed;
        for (std::size_t i = 0; i < s.skills.size(); ++i) {
            const auto& k = s.skills[i];
            const std::uint64_t print = Print{}
                                            .add(k.id)
                                            .add(k.key)
                                            .add(std::string_view(k.id_name))
                                            .add(std::string_view(k.name))
                                            .add(skill_flags(k))
                                            .add(k.cooldown_base)
                                            .add(k.stats)
                                            .done();
            if (print != skills_[i]) {
                changed.push_back("{\"i\":" + std::to_string(i) + "," + skill_json(k));
                skills_[i] = print;
            }
        }
        if (resized || key || skills_new) {
            f.always("nsk", std::to_string(s.skills.size()));
        }
        if (!changed.empty()) {
            f.always("skills", joined(changed));
        }
    }

    if (tick.life != nullptr) {
        if (!had_life_) {
            mana_ = es_ = esm_ = 0;
        }
        f.put("life", life_, Print{}.add(true).add(tick.life->life),
              [&] { return pool(tick.life->life); });
        f.put("mana", mana_, Print{}.add(tick.life->mana), [&] { return pool(tick.life->mana); });
        f.put("es", es_, Print{}.add(tick.life->es), [&] { return pool(tick.life->es); });
        f.put("esm", esm_, Print{}.add(tick.life->es_counts_against_mana),
              [&] { return tick.life->es_counts_against_mana ? "true" : "false"; });
    } else {
        f.put("life", life_, Print{}.add(false), [] { return "[]"; });
    }
    had_life_ = tick.life != nullptr;

    // Monsters: the rows that changed.
    if (key) {
        monsters_.clear();
    }
    std::vector<std::int64_t> rows;
    for (const auto& m : a.monsters) {
        const MonsterRow row{m.at, m.life, m.life_max, m.rarity, m.asleep, pass};
        const auto [it, fresh] = monsters_.try_emplace(m.id, row);
        const bool same = !fresh && it->second.at == row.at && it->second.life == row.life &&
                          it->second.life_max == row.life_max &&
                          it->second.rarity == row.rarity && it->second.asleep == row.asleep;
        it->second = row;
        if (!same) {
            rows.insert(rows.end(), {m.id, m.at.x, m.at.y, m.life, m.life_max, m.rarity,
                                     m.asleep ? 1 : 0});
        }
    }
    std::vector<std::int64_t> gone;
    if (monsters_.size() != a.monsters.size()) {
        for (auto it = monsters_.begin(); it != monsters_.end();) {
            if (it->second.pass != pass) {
                gone.push_back(it->first);
                it = monsters_.erase(it);
            } else {
                ++it;
            }
        }
    }
    if (!rows.empty() || key) {
        f.always("mon", list(rows));
    }
    if (!gone.empty()) {
        std::sort(gone.begin(), gone.end());
        f.always("mon_gone", list(gone));
    }

    // An item's and a POI's name, path and icon are its entity's: they do not
    // change while it is listed.
    diff(
        f, "items", "items_gone", a.ground_items, items_, pass,
        [](const GroundItem& it) {
            return Print{}.add(it.at).add(static_cast<std::int32_t>(it.rarity)).done();
        },
        [](const GroundItem& it, bool) { return item_json(it); });
    diff(
        f, "pois", "pois_gone", a.pois, pois_, pass,
        [](const MapPoi& p) {
            return Print{}
                .add(p.at)
                .add(static_cast<std::int32_t>(p.kind))
                .add(static_cast<std::uint32_t>(p.state()))
                .done();
        },
        [](const MapPoi& p, bool) { return poi_json(p); });
    // A new door with its passage. Doors stay listed.
    diff(
        f, "doors", "doors_gone", a.doors, doors_, pass,
        [](const Door& d) {
            return Print{}.add(d.at).add(d.x0).add(d.y0).add(d.x1).add(d.y1).add(d.closed).done();
        },
        [](const Door& d, bool fresh) {
            std::string text = door_json(d);
            if (fresh && d.passage) {
                text += ",\"passage\":\"" + hex(*d.passage) + "\"";
            }
            return text + "}";
        });

    if (a.walk != walk_ || key) {
        std::string file = a.walk ? walk_file_name(*a.walk) : std::string{};
        if (file != walk_file_ || key) {
            if (a.walk) {
                f.always("walk", "{\"file\":" + jstr(file) + ",\"w\":" +
                                     std::to_string(a.walk->width) + ",\"h\":" +
                                     std::to_string(a.walk->height) + ",\"row\":" +
                                     std::to_string(a.walk->bytes_per_row) + ",\"min\":" +
                                     std::to_string(a.walk->min_walk) + "}");
                out.walk_file = file;
            } else {
                f.always("walk", "{}");
            }
            walk_file_ = std::move(file);
        }
        walk_ = a.walk;
    }

    if (!tick.calls.empty()) {
        std::vector<std::int64_t> calls;
        for (const auto& c : tick.calls) {
            calls.insert(calls.end(), {static_cast<int>(c.what), c.arg, c.at.x, c.at.y});
        }
        f.always("calls", list(calls));
    }

    const std::int64_t n = n_++;
    if (!f.any && idle_.size() < kMaxIdle) {
        idle_.push_back(us);
        return out;
    }
    e.add("v", kFrameVersion).add("n", n).add("us", us);
    if (key) {
        e.add("key", true);
        key_due_ = false;
        key_at_ = tick.now;
    }
    if (!idle_.empty()) {
        // Each as the time until the next tick (the last one's, this frame).
        std::vector<std::int64_t> gaps;
        for (std::size_t i = 0; i < idle_.size(); ++i) {
            gaps.push_back((i + 1 < idle_.size() ? idle_[i + 1] : us) - idle_[i]);
        }
        e.raw("idle", list(gaps));
        idle_.clear();
    }
    // The body's fields after the head's.
    std::string fields = std::move(body).finish();
    if (fields.size() > 2) {
        e.splice(std::string_view(fields).substr(1, fields.size() - 2));
    }
    out.frame = true;
    return out;
}

FrameReader::Read FrameReader::bad(std::string why) {
    error_ = std::move(why);
    synced_ = false;
    return Read::Bad;
}

FrameReader::Read FrameReader::read(const JsonLine& j) {
    if (j.ev() != "frame") {
        return bad("not a frame");
    }
    if (const auto v = j.integer("v"); v != kFrameVersion) {
        return bad("a frame of version " + std::to_string(v.value_or(0)) + ", this build reads " +
                   std::to_string(kFrameVersion));
    }
    const bool key = j.boolean("key").value_or(false);
    if (!key && !synced_) {
        return Read::Skipped;
    }
    Frame& f = frame_;
    if (key) {
        f = Frame{};
    }
    synced_ = true;
    f.t = j.t();
    f.key = key;
    f.n = j.integer("n").value_or(0);
    f.us = j.integer("us").value_or(0);
    f.idle = j.integers("idle").value_or(std::vector<std::int64_t>{});
    // Written as the time from each to the next: back from this frame's.
    for (std::int64_t at = f.us, i = static_cast<std::int64_t>(f.idle.size()) - 1; i >= 0; --i) {
        at -= f.idle[static_cast<std::size_t>(i)];
        f.idle[static_cast<std::size_t>(i)] = at;
    }
    f.calls.clear();
    f.commands = {};

    if (const auto cfg = j.object("cfg"); j.has("cfg") && !(cfg && read_config(*cfg, f.cfg))) {
        return bad("cfg");
    }
    if (const auto cmd = j.object("cmd")) {
        f.commands.toggle = cmd->boolean("toggle").value_or(false);
        f.commands.toggle_learning = cmd->boolean("learning").value_or(false);
        f.commands.go_to = cmd->point("go");
    }
    if (const auto hold = j.str("hold")) {
        f.hold = *hold == "manual"   ? PilotHold::Manual
                 : *hold == "paused" ? PilotHold::Paused
                                     : PilotHold::None;
    }
    if (const auto state = j.integers("state"); state && state->size() == 2) {
        f.on = (*state)[0] != 0;
        f.mode = static_cast<PilotMode>((*state)[1]);
    } else if (j.has("state")) {
        return bad("state");
    }

    auto& a = f.activity;
    if (const auto area = j.object("activity")) {
        a.valid = area->boolean("valid").value_or(false);
        a.incomplete = area->str("inc").value_or("");
        a.player_id = static_cast<std::int32_t>(area->integer("pid").value_or(0));
        a.near_range = static_cast<int>(area->integer("near").value_or(0));
    }
    if (const auto pos = j.point("pos")) {
        a.pos = *pos;
    }

    if (const auto sk = j.boolean("sk")) {
        if (*sk && !f.skills) {
            f.skills.emplace();
        } else if (!*sk) {
            f.skills.reset();
        }
    }
    if (f.skills) {
        auto& s = *f.skills;
        if (const auto act = j.integers("act"); act && act->size() == 3) {
            s.current_skill_id = static_cast<std::int16_t>((*act)[0]);
            s.using_skill = (*act)[1] != 0;
            s.current_action = (*act)[2] != 0 ? 1 : 0;
        } else if (j.has("act")) {
            return bad("act");
        }
        if (const auto anim = j.numbers("anim"); anim && anim->size() == 2) {
            s.anim_elapsed = f32((*anim)[0]);
            s.anim_duration = f32((*anim)[1]);
        } else if (j.has("anim")) {
            return bad("anim");
        }
        if (j.has("pstats") && !read_stats(j, "pstats", s.player_stats)) {
            return bad("pstats");
        }
        if (const auto n = j.integer("nsk")) {
            s.skills.resize(static_cast<std::size_t>(*n));
        }
        if (const auto skills = j.objects("skills")) {
            for (const auto& o : *skills) {
                const auto i = static_cast<std::size_t>(o.integer("i").value_or(-1));
                if (i >= s.skills.size()) {
                    return bad("skills");
                }
                SkillSnapshot& k = s.skills[i];
                const auto flags = o.integer("flags").value_or(0);
                k = SkillSnapshot{};
                // Addresses only say "there is one"; each skill its own.
                k.address = 0x1000 + i;
                k.control = (flags & kCastable) != 0 ? 0x1000 : 0;
                k.id = static_cast<std::int16_t>(o.integer("id").value_or(0));
                k.key = static_cast<std::uint16_t>(o.integer("key").value_or(0));
                k.id_name = o.str("name").value_or("");
                k.name = o.str("label").value_or("");
                k.granted = (flags & kGranted) != 0;
                k.suppressed = (flags & kSuppressed) != 0;
                k.on_cooldown = (flags & kOnCooldown) != 0;
                k.travel = (flags & kTravel) != 0;
                k.blink = (flags & kBlink) != 0;
                k.cooldown_base = f32(o.num("cd").value_or(0.0));
                if (!read_stats(o, "stats", k.stats)) {
                    return bad("skills");
                }
            }
        } else if (j.has("skills")) {
            return bad("skills");
        }
    }

    if (j.has("life")) {
        if (j.integers("life").value_or(std::vector<std::int64_t>{}).empty()) {
            f.life.reset();
        } else {
            if (!f.life) {
                f.life.emplace();
                f.life->address = 0x1000;
            }
            if (!read_pool(j, "life", f.life->life)) {
                return bad("life");
            }
        }
    }
    if (f.life) {
        if ((j.has("mana") && !read_pool(j, "mana", f.life->mana)) ||
            (j.has("es") && !read_pool(j, "es", f.life->es))) {
            return bad("mana, es");
        }
        if (const auto esm = j.boolean("esm")) {
            f.life->es_counts_against_mana = *esm;
        }
    }

    if (const auto mon = j.integers("mon")) {
        if (mon->size() % 7 != 0) {
            return bad("mon");
        }
        for (std::size_t i = 0; i < mon->size(); i += 7) {
            const auto id = static_cast<std::int32_t>((*mon)[i]);
            Monster* m = by_id(a.monsters, id);
            if (m == nullptr) {
                m = &a.monsters.emplace_back();
                m->id = id;
            }
            m->at = {static_cast<int>((*mon)[i + 1]), static_cast<int>((*mon)[i + 2])};
            m->life = static_cast<std::int32_t>((*mon)[i + 3]);
            m->life_max = static_cast<std::int32_t>((*mon)[i + 4]);
            m->rarity = static_cast<std::uint8_t>((*mon)[i + 5]);
            m->asleep = (*mon)[i + 6] != 0;
        }
    } else if (j.has("mon")) {
        return bad("mon");
    }
    if (const auto gone = j.integers("mon_gone")) {
        erase_ids(a.monsters, *gone);
    }

    if (const auto items = j.objects("items")) {
        for (const auto& o : *items) {
            const auto id = static_cast<std::int32_t>(o.integer("id").value_or(0));
            GroundItem* it = by_id(a.ground_items, id);
            if (it == nullptr) {
                it = &a.ground_items.emplace_back();
                it->id = id;
            }
            it->at = o.point("at").value_or(GridPoint{});
            it->name = o.str("name").value_or("");
            it->rarity = static_cast<std::uint8_t>(o.integer("rarity").value_or(0));
            it->path = o.str("path").value_or("");
        }
    } else if (j.has("items")) {
        return bad("items");
    }
    if (const auto gone = j.integers("items_gone")) {
        erase_ids(a.ground_items, *gone);
    }

    if (const auto pois = j.objects("pois")) {
        for (const auto& o : *pois) {
            const auto id = static_cast<std::int32_t>(o.integer("id").value_or(0));
            MapPoi* p = by_id(a.pois, id);
            if (p == nullptr) {
                p = &a.pois.emplace_back();
                p->id = id;
            }
            const auto state = static_cast<unsigned>(o.integer("state").value_or(0));
            p->at = o.point("at").value_or(GridPoint{});
            p->kind = static_cast<MapPoiKind>(o.integer("kind").value_or(0));
            p->icon = o.str("icon").value_or("");
            p->set_state(state);
        }
    } else if (j.has("pois")) {
        return bad("pois");
    }
    if (const auto gone = j.integers("pois_gone")) {
        erase_ids(a.pois, *gone);
    }

    if (const auto doors = j.objects("doors")) {
        for (const auto& o : *doors) {
            const auto id = static_cast<std::int32_t>(o.integer("id").value_or(0));
            const auto rect = o.integers("rect");
            if (!rect || rect->size() != 4) {
                return bad("doors");
            }
            Door* d = by_id(a.doors, id);
            if (d == nullptr) {
                d = &a.doors.emplace_back();
                d->id = id;
            }
            d->at = o.point("at").value_or(GridPoint{});
            d->x0 = static_cast<int>((*rect)[0]);
            d->y0 = static_cast<int>((*rect)[1]);
            d->x1 = static_cast<int>((*rect)[2]);
            d->y1 = static_cast<int>((*rect)[3]);
            d->closed = o.boolean("closed").value_or(false);
            if (const auto passage = o.str("passage")) {
                auto bytes = unhex(*passage);
                if (!bytes) {
                    return bad("doors");
                }
                d->passage =
                    std::make_shared<const std::vector<std::uint8_t>>(std::move(*bytes));
            }
        }
    } else if (j.has("doors")) {
        return bad("doors");
    }
    if (const auto gone = j.integers("doors_gone")) {
        erase_ids(a.doors, *gone);
    }

    if (const auto walk = j.object("walk")) {
        a.walk.reset();
        if (const auto file = walk->str("file")) {
            auto& cached = walk_cache_[*file];
            if (!cached && walks_) {
                auto map = std::make_shared<WalkMap>();
                map->width = static_cast<int>(walk->integer("w").value_or(0));
                map->height = static_cast<int>(walk->integer("h").value_or(0));
                map->bytes_per_row = static_cast<int>(walk->integer("row").value_or(0));
                map->min_walk = static_cast<std::uint8_t>(walk->integer("min").value_or(1));
                map->packed = walks_(*file);
                // One that is not all there is none: every cell is read by
                // its index.
                if (map->width > 0 && map->height > 0 && map->bytes_per_row >= (map->width + 1) / 2 &&
                    map->packed.size() >= static_cast<std::size_t>(map->bytes_per_row) *
                                              static_cast<std::size_t>(map->height)) {
                    cached = std::move(map);
                }
            }
            a.walk = cached;
        }
    }

    if (const auto calls = j.integers("calls")) {
        if (calls->size() % 4 != 0) {
            return bad("calls");
        }
        for (std::size_t i = 0; i < calls->size(); i += 4) {
            if ((*calls)[i] < 0 || (*calls)[i] >= ControlCall::kWhats) {
                return bad("calls: what " + std::to_string((*calls)[i]));
            }
            f.calls.push_back({static_cast<ControlCall::What>((*calls)[i]),
                               static_cast<std::int32_t>((*calls)[i + 1]),
                               {static_cast<int>((*calls)[i + 2]),
                                static_cast<int>((*calls)[i + 3])}});
        }
    }
    return Read::Frame;
}

}  // namespace poe::sim
