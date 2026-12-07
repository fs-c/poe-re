#include "sim/resume.hpp"

#include "base/json_line.hpp"
#include "sim/observer.hpp"

#include <algorithm>
#include <unordered_map>

#include <cstdlib>
#include <string>

namespace poe::sim {
namespace {

using Clock = std::chrono::steady_clock;

// Seconds as a steady_clock duration.
Clock::duration secs(float s) {
    return std::chrono::duration_cast<Clock::duration>(std::chrono::duration<float>(s));
}

std::optional<LoggedMemo> read_memo(const JsonLine& l) {
    const auto kind = task_kind_named(l.str("kind").value_or(""));
    if (!kind) {
        return std::nullopt;
    }
    LoggedMemo m;
    m.key.kind = *kind;
    m.key.id = static_cast<std::int32_t>(l.integer("id").value_or(0));
    m.key.place = l.point("place").value_or(GridPoint{});
    m.failures = static_cast<int>(l.integer("failures").value_or(0));
    m.cut_short = static_cast<int>(l.integer("cut_short").value_or(0));
    m.engaged = l.boolean("engaged").value_or(false);
    m.gave_up = l.str("gave_up").value_or("");
    m.invested_s = static_cast<float>(l.num("invested").value_or(-1.0));
    m.stalls = static_cast<int>(l.integer("stalls").value_or(0));
    m.stalled_s = static_cast<float>(l.num("stalled_for").value_or(0.0));
    return m;
}

// A kind's "v": folded only when it is `want`; otherwise the kind is dropped.
bool version_ok(const JsonLine& l, int want, const char* kind, std::vector<std::string>& dropped,
                bool& bad) {
    const auto v = l.integer("v");
    if (v == want) {
        return !bad;
    }
    if (!bad) {
        bad = true;
        dropped.push_back(std::string(kind) + " v" + (v ? std::to_string(*v) : "?") +
                          " is not v" + std::to_string(want));
    }
    return false;
}

}  // namespace

std::optional<Resume> fold_resume(const std::vector<std::string>& lines) {
    const auto head = lines.empty() ? std::nullopt : JsonLine::parse(lines.front());
    const auto address = head && head->ev() == "area" ? head->str("address") : std::nullopt;
    if (!address) {
        return std::nullopt;
    }
    Resume r;
    r.address = std::strtoull(address->c_str(), nullptr, 16);
    r.area = head->area();
    if (const auto p = head->point("player")) {
        r.seen.push_back(*p);
    }
    bool bad_skipped = false;
    bool bad_memo = false;
    // By key, in the order first logged; the last line of each wins, with
    // its time.
    std::vector<LoggedMemo> memos;
    std::vector<double> memo_t;
    std::unordered_map<std::int32_t, GroundItem> items;
    std::vector<std::int32_t> item_order;
    std::unordered_map<std::int32_t, MapPoi> pois;
    std::vector<std::int32_t> poi_order;
    double t_end = head->num("t").value_or(0.0);
    std::unordered_map<TaskKey, std::size_t, TaskKeyHash> memo_at;
    for (std::size_t i = 1; i < lines.size(); ++i) {
        const auto l = JsonLine::parse(lines[i]);
        if (!l) {
            continue;  // a line cut short by a crash
        }
        t_end = l->num("t").value_or(t_end);
        const auto ev = l->ev();
        if (ev == "player" || ev == "action") {
            if (const auto p = l->point("pos")) {
                r.seen.push_back(*p);
            }
        } else if (ev == "walk") {
            r.walk_w = static_cast<int>(l->integer("width").value_or(0));
            r.walk_h = static_cast<int>(l->integer("height").value_or(0));
        } else if (ev == "autoplay") {
            r.running = l->boolean("running").value_or(false);
            r.destination = l->point("to");
            r.learning = l->boolean("learning").value_or(false);
            if (!r.running) {
                // EntityMemory is cleared whenever auto-play is not running.
                memos.clear();
                memo_t.clear();
                memo_at.clear();
            }
        } else if (ev == "item") {
            if (const auto i = read_item(*l)) {
                if (i->item) {
                    if (items.insert_or_assign(i->id, *i->item).second) {
                        item_order.push_back(i->id);
                    }
                } else {
                    items.erase(i->id);
                }
            }
        } else if (ev == "poi") {
            if (const auto p = read_poi(*l)) {
                if (pois.insert_or_assign(p->id, *p).second) {
                    poi_order.push_back(p->id);
                }
            }
        } else if (ev == "skipped") {
            if (version_ok(*l, kSkippedVersion, "skipped", r.dropped, bad_skipped)) {
                const auto cells = l->points("cells").value_or(std::vector<GridPoint>{});
                r.skipped.insert(r.skipped.end(), cells.begin(), cells.end());
            }
        } else if (ev == "memo") {
            if (version_ok(*l, kMemoVersion, "memo", r.dropped, bad_memo)) {
                auto m = read_memo(*l);
                if (m && !m->gave_up.empty() && gave_up_named(m->gave_up) == nullptr) {
                    const auto why = "memo reason \"" + m->gave_up + "\" is not this build's";
                    if (std::find(r.dropped.begin(), r.dropped.end(), why) == r.dropped.end()) {
                        r.dropped.push_back(why);
                    }
                    m.reset();
                }
                if (m) {
                    const auto [it, fresh] = memo_at.try_emplace(m->key, memos.size());
                    if (fresh) {
                        memos.push_back(std::move(*m));
                        memo_t.push_back(t_end);
                    } else {
                        memos[it->second] = std::move(*m);
                        memo_t[it->second] = t_end;
                    }
                }
            }
        }
    }
    if (bad_skipped) {
        r.skipped.clear();
    }
    if (!bad_memo) {
        // A memo is logged when what it counts changes, not as time goes by.
        for (std::size_t i = 0; i < memos.size(); ++i) {
            const auto since = static_cast<float>(t_end - memo_t[i]);
            auto& m = memos[i];
            if (m.invested_s >= 0.0f) {
                m.invested_s += since;
            }
            m.stalled_s = (std::max)(0.0f, m.stalled_s - since);
        }
        r.memos = std::move(memos);
    }
    for (const auto id : item_order) {
        if (const auto it = items.find(id); it != items.end()) {
            r.items.push_back(it->second);
        }
    }
    for (const auto id : poi_order) {
        r.pois.push_back(pois.at(id));
    }
    return r;
}

Memo memo_from(const LoggedMemo& m, Clock::time_point now) {
    Memo out;
    out.failures = m.failures;
    out.cut_short = m.cut_short;
    out.engaged = m.engaged;
    out.gave_up = m.gave_up.empty() ? nullptr : gave_up_named(m.gave_up);
    if (m.invested_s >= 0.0f) {
        out.first = now - secs(m.invested_s);
    }
    out.stalls = m.stalls;
    if (m.stalled_s > 0.0f) {
        out.stalled_until = now + secs(m.stalled_s);
    }
    return out;
}

MemoLog::Seen MemoLog::seen(const Memo& m) {
    return {m.failures, m.cut_short, m.engaged, m.gave_up, m.first != Clock::time_point{},
            m.stalls};
}

void MemoLog::tick(const EntityMemory& memory, Clock::time_point now) {
    EventSink& log = events();
    if (memory.all().empty()) {
        // Cleared with auto-play stopping, which the "autoplay" line says.
        logged_.clear();
        return;
    }
    for (const auto& [key, m] : memory.all()) {
        const Seen s = seen(m);
        const auto [it, fresh] = logged_.try_emplace(key, s);
        if (!fresh && it->second == s) {
            continue;
        }
        if (fresh && s == Seen{}) {
            continue;  // looked up, nothing happened yet
        }
        it->second = s;
        auto e = log.event("memo");
        e.add("v", kMemoVersion).add("kind", task_kind_name(key.kind)).add("id", key.id);
        e.add("place", key.place).add("failures", m.failures).add("cut_short", m.cut_short);
        e.add("engaged", m.engaged);
        if (m.gave_up != nullptr) {
            e.add("gave_up", m.gave_up);
        }
        if (s.acted) {
            e.add("invested", m.invested_s(now));
        }
        e.add("stalls", m.stalls);
        if (m.stalled_until > now) {
            e.add("stalled_for", std::chrono::duration<float>(m.stalled_until - now).count());
        }
        log.write(std::move(e));
    }
}

void MemoLog::adopt(const EntityMemory& memory) {
    logged_.clear();
    for (const auto& [key, m] : memory.all()) {
        logged_.emplace(key, seen(m));
    }
}

void log_skipped(const std::vector<GridPoint>& cells) {
    EventSink& log = events();
    auto e = log.event("skipped");
    e.add("v", kSkippedVersion).add("cells", cells);
    log.write(std::move(e));
}

}  // namespace poe::sim
