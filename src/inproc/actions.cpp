#include "inproc/bridge.hpp"
#include "inproc/log.hpp"

#include "poe/offsets.hpp"
#include "poe/pattern.hpp"

#include <cstdint>
#include <cstdio>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>

namespace poe::inproc {
namespace {

std::optional<std::uintptr_t> find_unique(const Process& proc,
                                          std::string_view aob,
                                          std::size_t* hit_count) {
    const auto pattern = BytePattern::parse(aob);
    if (!pattern) {
        if (hit_count != nullptr) {
            *hit_count = 0;
        }
        return std::nullopt;
    }
    const auto hits =
        proc.find_pattern(*pattern, proc.executable_image_regions());
    if (hit_count != nullptr) {
        *hit_count = hits.size();
    }
    if (hits.size() != 1) {
        return std::nullopt;
    }
    return hits[0];
}

std::uint8_t invoke_flask(Bridge::UseFlaskSlotFn fn,
                          void* session,
                          std::uint32_t slot,
                          bool* crashed) {
    *crashed = false;
#if defined(_MSC_VER)
    __try {
        return fn(session, slot);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        *crashed = true;
        return 0;
    }
#else
    return fn(session, slot);
#endif
}

bool invoke_push(Bridge::PushGameStateFn fn,
                 void* game,
                 void* slot,
                 bool deferred) {
#if defined(_MSC_VER)
    __try {
        fn(game, slot, deferred);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
#else
    fn(game, slot, deferred);
    return true;
#endif
}

bool invoke_pop(Bridge::PopGameStateFn fn,
                void* game,
                std::uint32_t count,
                bool deferred) {
#if defined(_MSC_VER)
    __try {
        fn(game, count, deferred);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
#else
    fn(game, count, deferred);
    return true;
#endif
}

bool invoke_unpause(Bridge::SessionUnpauseFn fn, void* session) {
#if defined(_MSC_VER)
    __try {
        fn(session);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
#else
    fn(session);
    return true;
#endif
}

}  // namespace

void Bridge::set_note(std::string text) {
    std::lock_guard<std::mutex> lock(mu_);
    note_ = std::move(text);
}

bool Bridge::ready() const {
    std::lock_guard<std::mutex> lock(mu_);
    return use_flask_ != nullptr && push_state_ != nullptr &&
           pop_state_ != nullptr && session_unpause_ != nullptr;
}

std::string Bridge::note() const {
    std::lock_guard<std::mutex> lock(mu_);
    return note_;
}

bool Bridge::resolve(const Process& proc) {
    UseFlaskSlotFn flask_fn = nullptr;
    PushGameStateFn push_fn = nullptr;
    PopGameStateFn pop_fn = nullptr;
    SessionUnpauseFn unpause_fn = nullptr;
    {
        std::lock_guard<std::mutex> lock(mu_);
        flask_fn = use_flask_;
        push_fn = push_state_;
        pop_fn = pop_state_;
        unpause_fn = session_unpause_;
        if (flask_fn != nullptr && push_fn != nullptr && pop_fn != nullptr &&
            unpause_fn != nullptr) {
            return true;
        }
    }

    locator_.ensure_globals(proc);

    std::size_t flask_hits = 0;
    std::size_t push_hits = 0;
    std::size_t pop_hits = 0;
    std::size_t unpause_hits = 0;
    if (flask_fn == nullptr) {
        if (const auto flask =
                find_unique(proc, off::kUseFlaskSlotAob, &flask_hits)) {
            flask_fn = reinterpret_cast<UseFlaskSlotFn>(*flask);
        }
    }
    if (push_fn == nullptr) {
        if (const auto hit =
                find_unique(proc, off::kPushGameStateAob, &push_hits)) {
            const auto addr = *hit - off::kPushGameStateAobToEntry;
            if (proc.pointer_in_image(addr)) {
                push_fn = reinterpret_cast<PushGameStateFn>(addr);
            }
        }
    }
    if (pop_fn == nullptr) {
        if (const auto hit =
                find_unique(proc, off::kPopGameStateAob, &pop_hits)) {
            const auto addr = *hit - off::kPopGameStateAobToEntry;
            if (proc.pointer_in_image(addr)) {
                pop_fn = reinterpret_cast<PopGameStateFn>(addr);
            }
        }
    }
    if (unpause_fn == nullptr) {
        if (const auto hit =
                find_unique(proc, off::kSessionUnpauseAob, &unpause_hits)) {
            unpause_fn = reinterpret_cast<SessionUnpauseFn>(*hit);
        }
    }

    char buf[192];
    if (flask_fn == nullptr || push_fn == nullptr || pop_fn == nullptr ||
        unpause_fn == nullptr) {
        std::snprintf(buf, sizeof(buf),
                      "AOB: flask %zu  push %zu  pop %zu  unpause %zu",
                      flask_hits, push_hits, pop_hits, unpause_hits);
        dbg("action AOB flask=%zu/%p push=%zu/%p pop=%zu/%p unpause=%zu/%p",
            flask_hits, reinterpret_cast<void*>(flask_fn), push_hits,
            reinterpret_cast<void*>(push_fn), pop_hits,
            reinterpret_cast<void*>(pop_fn), unpause_hits,
            reinterpret_cast<void*>(unpause_fn));
    } else {
        std::snprintf(buf, sizeof(buf), "resolved");
        dbg("actions resolved flask=%p push=%p pop=%p unpause=%p",
            reinterpret_cast<void*>(flask_fn), reinterpret_cast<void*>(push_fn),
            reinterpret_cast<void*>(pop_fn),
            reinterpret_cast<void*>(unpause_fn));
    }

    {
        std::lock_guard<std::mutex> lock(mu_);
        use_flask_ = flask_fn;
        push_state_ = push_fn;
        pop_state_ = pop_fn;
        session_unpause_ = unpause_fn;
        note_ = buf;
    }
    return flask_fn != nullptr && push_fn != nullptr && pop_fn != nullptr &&
           unpause_fn != nullptr;
}

void Bridge::use_flask(const Process& proc, std::uint32_t slot) {
    UseFlaskSlotFn fn = nullptr;
    {
        std::lock_guard<std::mutex> lock(mu_);
        fn = use_flask_;
        if (fn == nullptr) {
            note_ = "UseFlaskSlot not resolved";
            return;
        }
    }
    if (!locator_.ensure_globals(proc)) {
        set_note("UseFlaskSlot skipped (locator AOB)");
        return;
    }
    const auto player = locator_.refresh(proc);
    if (!player || player->session == 0) {
        set_note("no session (not in instance)");
        return;
    }
    const auto area =
        proc.read<std::uintptr_t>(player->session + off::kSessionArea);
    if (!area || *area == 0) {
        set_note("UseFlaskSlot skipped (no area)");
        return;
    }
    const auto area_vt = proc.read<std::uintptr_t>(*area);
    if (!area_vt || !proc.pointer_in_image(*area_vt)) {
        set_note("UseFlaskSlot skipped (area not live)");
        return;
    }
    bool crashed = false;
    const std::uint8_t ok = invoke_flask(
        fn, reinterpret_cast<void*>(player->session), slot, &crashed);
    if (crashed) {
        dbg("UseFlaskSlot raised slot=%u session=%p", slot,
            reinterpret_cast<void*>(player->session));
        set_note("UseFlaskSlot raised");
        return;
    }
    char buf[80];
    std::snprintf(buf, sizeof(buf), "UseFlaskSlot(%u) -> %u", slot, ok);
    set_note(buf);
}

void Bridge::open_pause(const Process& proc) {
    PushGameStateFn push_fn = nullptr;
    PopGameStateFn pop_fn = nullptr;
    SessionUnpauseFn unpause_fn = nullptr;
    {
        std::lock_guard<std::mutex> lock(mu_);
        push_fn = push_state_;
        pop_fn = pop_state_;
        unpause_fn = session_unpause_;
        if (push_fn == nullptr || pop_fn == nullptr) {
            note_ = "Push/PopGameState not resolved";
            return;
        }
    }
    if (!locator_.ensure_globals(proc)) {
        set_note("pause skipped (locator AOB)");
        return;
    }
    const auto player = locator_.refresh(proc);
    if (!player || player->the_game == 0 || player->escape_slot == 0) {
        set_note("pause skipped (null EscapeMenuController)");
        return;
    }
    auto* const game = reinterpret_cast<void*>(player->the_game);
    auto* const slot = reinterpret_cast<void*>(player->escape_slot);
    if (escape_menu_on_stack(proc, *player)) {
        if (!invoke_pop(pop_fn, game, 1, true)) {
            dbg("PopGameState raised game=%p", game);
            set_note("PopGameState raised");
            return;
        }
        set_note("PopGameState queued");
        return;
    }
    if (unpause_fn != nullptr && player->session != 0) {
        auto* const session = reinterpret_cast<void*>(player->session);
        for (int i = 0; i < 8; ++i) {
            const auto paused = proc.read<std::uint32_t>(
                player->session + off::kSessionPauseCount);
            if (!paused || *paused == 0) {
                break;
            }
            if (!invoke_unpause(unpause_fn, session)) {
                dbg("SessionUnpause raised session=%p count=%u", session,
                    *paused);
                set_note("SessionUnpause raised");
                return;
            }
        }
    }
    if (!invoke_push(push_fn, game, slot, true)) {
        dbg("PushGameState raised game=%p slot=%p", game, slot);
        set_note("PushGameState raised");
        return;
    }
    set_note("PushGameState queued");
}

}  // namespace poe::inproc
