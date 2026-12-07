#include "sim/core.hpp"

#include "base/log.hpp"

#include <algorithm>
#include <cstdio>
#include <utility>

namespace poe::sim {
namespace {

using Clock = std::chrono::steady_clock;

// How long a reload waits for its area's walk grid to resume there.
constexpr auto kResumeWait = std::chrono::seconds(10);

float ms(Clock::time_point from, Clock::time_point to) {
    return std::chrono::duration<float, std::milli>(to - from).count();
}

}  // namespace

void Core::resume_from(const std::vector<std::string>& lines) {
    observer_.resume(lines);
    resume_ = fold_resume(lines);
    if (resume_) {
        // The area goes on: no "area" line, nothing forgotten.
        area_ = resume_->address;
    }
}

void Core::seed_moves(const std::vector<std::string>& lines) {
    std::vector<MoveRecord> records;
    for (const auto& l : lines) {
        if (auto r = read_move(l)) {
            records.push_back(*r);
        }
    }
    auto_play_.seed_moves(records);
}

bool Core::enter(std::uintptr_t area, GridPoint pos) {
    if (area == area_) {
        return false;
    }
    area_ = area;
    reset();
    if (area != 0) {
        log_.set_area(log_.area() + 1);
        char addr[24];
        std::snprintf(addr, sizeof(addr), "0x%llx", static_cast<unsigned long long>(area));
        auto e = log_.event("area");
        e.add("address", addr).add("player", pos);
        log_.write(std::move(e));
    }
    return true;
}

void Core::leave() {
    reset();
}

void Core::reset() {
    flasks_.reset();
    skills_.reset();
    pauser_.reset();
    auto_play_.reset();
    frames_.reset();
}

void Core::resume(const ActivitySnapshot& activity, Clock::time_point now) {
    const Resume& r = *resume_;
    auto e = log_.event("resume");
    if (area_ != r.address) {
        e.add("dropped", "another area");
    } else if ((!activity.valid || !activity.walk) && now < *resume_by_) {
        return;  // not yet
    } else if (!activity.valid || !activity.walk) {
        e.add("dropped", "walk grid not read");
    } else if (r.walk_w != 0 &&
               (activity.walk->width != r.walk_w || activity.walk->height != r.walk_h)) {
        e.add("dropped", "another walk grid");
    } else {
        auto_play_.restore(activity.walk, r.seen, r.skipped);
        if (r.running) {
            std::vector<std::pair<TaskKey, Memo>> memos;
            for (const auto& m : r.memos) {
                memos.emplace_back(m.key, memo_from(m, now));
            }
            auto_play_.resume(r.destination, r.learning, memos);
            memo_log_.adopt(auto_play_.memory());
        }
        e.add("seen", static_cast<std::int64_t>(r.seen.size()));
        e.add("skipped", static_cast<std::int64_t>(r.skipped.size()));
        e.add("running", r.running);
        if (r.destination) {
            e.add("to", *r.destination);
        }
        if (r.learning) {
            e.add("learning", true);
        }
        e.add("memos", static_cast<std::int64_t>(r.running ? r.memos.size() : 0));
        if (!r.dropped.empty()) {
            e.add("dropped_kinds", r.dropped);
        }
        dbg("resume: %zu positions, %zu cells given up, %zu memos, auto-play %s", r.seen.size(),
            r.skipped.size(), r.memos.size(), r.running ? "on" : "off");
    }
    log_.write(std::move(e));
    resume_.reset();
}

CoreTick Core::tick(const Config& cfg, Commands commands, TickInput in, Controls& ctl) {
    const auto started = Clock::now();
    const auto now = in.now;
    if (!resume_by_) {
        resume_by_ = now + kResumeWait;
    }
    CoreTick out;
    FrameSnapshot& snap = out.snap;
    snap.status = "in an instance";
    if (in.life) {
        in.life->es_counts_against_mana = cfg.es_counts_against_mana;
    }
    const LifeSnapshot* life = in.life ? &*in.life : nullptr;
    const SkillsSnapshot* skills = in.skills ? &*in.skills : nullptr;
    // Every call of the tick, whoever makes it, for the frame.
    RecordingControls rec(&ctl);

    if (life != nullptr &&
        pauser_.tick(cfg.pause_at_low_health, cfg.pause_threshold, *life, in.paused)) {
        dbg("pause: health at %.0f%%", life->ehp_unreserved_ratio() * 100.0f);
        out.pause = true;
    }
    if (in.flasks) {
        for (const int slot : flasks_.tick(cfg, *in.flasks, life, in.activity.near_hostiles(), now,
                                           snap.flask_status)) {
            dbg("flask: %d (%s) used", slot + 1,
                in.flasks->slots[static_cast<std::size_t>(slot)].name.c_str());
            rec.use_flask(slot);
        }
    }
    if (skills != nullptr) {
        for (const auto& use :
             skills_.tick(cfg, *skills, in.activity, life, now, snap.skill_status)) {
            const auto it =
                std::find_if(skills->skills.begin(), skills->skills.end(),
                             [&](const SkillSnapshot& s) { return s.address == use.skill; });
            dbg("skill: %s used",
                it != skills->skills.end() ? it->name.c_str() : "detonate mines");
            rec.use_skill(use);
        }
    }
    for (const int slot : commands.flasks) {
        rec.use_flask(slot);
    }
    for (const auto& use : commands.skills) {
        rec.use_skill(use);
    }
    if (resume_ && area_ != 0) {
        resume(in.activity, now);
    }

    // Auto-play. The Pilot neither fights nor moves while the game is paused
    // or the player is in control; planning carries on.
    const AutoPlayCommands& told = commands.auto_play;
    float manual_left_s = 0.0f;
    if (in.manual_at != Clock::time_point{} &&
        (auto_play_.on() || told.toggle || told.go_to || told.toggle_learning)) {
        const std::chrono::duration<float> idle = now - in.manual_at;
        manual_left_s = (std::max)(0.0f, cfg.auto_play.manual_pause_s - idle.count());
    }
    const PilotHold hold = in.paused            ? PilotHold::Paused
                           : manual_left_s > 0.0f ? PilotHold::Manual
                                                  : PilotHold::None;
    const auto automation_done = Clock::now();
    const bool was_on = auto_play_.on();
    AutoPlayFrame frame =
        auto_play_.tick(cfg.auto_play, told, in.activity, skills, life, rec, now, hold);
    const auto publish_from = Clock::now();
    // The frame: what the tick was given and every call it made
    // (sim/frame_log.hpp).
    if (!was_on && !auto_play_.on() && !told.toggle && !told.toggle_learning && !told.go_to) {
        frames_.pause();
    } else {
        auto e = log_.event("frame");
        const auto written =
            frames_.write(e, FrameTick{cfg.auto_play, told, hold, in.activity, skills, life, now,
                                       rec.calls, auto_play_.on(), frame.pilot.mode});
        if (written.frame) {
            if (!written.walk_file.empty() && in.activity.walk) {
                log_.write_file(written.walk_file, in.activity.walk->packed);
            }
            log_.write(std::move(e));
        }
    }
    if (frame.went_to) {
        auto e = log_.event("go_to");
        e.add("pos", *frame.went_to);
        log_.write(std::move(e));
    }
    if (const auto cells = auto_play_.take_skipped(); !cells.empty()) {
        log_skipped(log_, cells);
    }
    memo_log_.tick(auto_play_.memory(), now, log_);
    for (const auto& r : auto_play_.take_move_records()) {
        log_move(log_, r);
    }

    snap.paused = in.paused;
    snap.life = std::move(in.life);
    snap.game_ui = std::move(in.game_ui);
    snap.buffs = std::move(in.buffs);
    snap.flasks = std::move(in.flasks);
    snap.skills = std::move(in.skills);
    snap.activity = std::move(in.activity);
    snap.pilot = std::move(frame.pilot);
    snap.explore = std::move(frame.explore);
    snap.explore.manual_left_s = snap.paused || !auto_play_.on() ? 0.0f : manual_left_s;
    if (!resume_) {
        // Until then it would log the state before the resume.
        observer_.tick(snap, now, log_);
    }
    auto& t = snap.times;
    t.player = ms(started, automation_done);
    t.explore = frame.explore_ms;
    t.pilot = frame.pilot_ms;
    t.publish = frame.snapshot_ms + ms(publish_from, Clock::now());
    return out;
}

}  // namespace poe::sim
