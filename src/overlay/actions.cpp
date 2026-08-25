#include "overlay/actions.hpp"
#include "overlay/log.hpp"

#include "poe/offsets.hpp"
#include "poe/pattern.hpp"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>

namespace poe::overlay {
namespace {

std::optional<std::uintptr_t> find_unique(const Game& game,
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
        game.find_pattern(*pattern, game.executable_image_regions());
    if (hit_count != nullptr) {
        *hit_count = hits.size();
    }
    if (hits.size() != 1) {
        return std::nullopt;
    }
    return hits[0];
}

std::uint8_t invoke_flask(Actions::UseFlaskSlotFn fn,
                          void* session,
                          std::uint32_t slot,
                          bool* crashed) {
    *crashed = false;
#if defined(_MSC_VER)
    DWORD seh = 0;
    __try {
        return fn(session, slot);
    } __except (seh = GetExceptionCode(), EXCEPTION_EXECUTE_HANDLER) {
        *crashed = true;
        dbg("UseFlaskSlot seh=%08X session=%p slot=%u", seh, session, slot);
        return 0;
    }
#else
    return fn(session, slot);
#endif
}

bool invoke_push(Actions::PushGameStateFn fn,
                 void* game,
                 void* slot,
                 bool deferred) {
#if defined(_MSC_VER)
    DWORD seh = 0;
    __try {
        fn(game, slot, deferred);
        return true;
    } __except (seh = GetExceptionCode(), EXCEPTION_EXECUTE_HANDLER) {
        dbg("PushGameState seh=%08X game=%p slot=%p deferred=%d", seh, game,
            slot, deferred ? 1 : 0);
        return false;
    }
#else
    fn(game, slot, deferred);
    return true;
#endif
}

bool invoke_pop(Actions::PopGameStateFn fn,
                void* game,
                std::uint32_t count,
                bool deferred) {
#if defined(_MSC_VER)
    DWORD seh = 0;
    __try {
        fn(game, count, deferred);
        return true;
    } __except (seh = GetExceptionCode(), EXCEPTION_EXECUTE_HANDLER) {
        dbg("PopGameState seh=%08X game=%p count=%u deferred=%d", seh, game,
            count, deferred ? 1 : 0);
        return false;
    }
#else
    fn(game, count, deferred);
    return true;
#endif
}

bool invoke_unpause(Actions::SessionUnpauseFn fn, void* session) {
#if defined(_MSC_VER)
    DWORD seh = 0;
    __try {
        fn(session);
        return true;
    } __except (seh = GetExceptionCode(), EXCEPTION_EXECUTE_HANDLER) {
        dbg("SessionUnpause seh=%08X session=%p", seh, session);
        return false;
    }
#else
    fn(session);
    return true;
#endif
}

bool invoke_queue_skill(Actions::QueueSkillFn fn,
                        void* controller,
                        std::uint32_t action,
                        void* skill,
                        DWORD* seh_out) {
    if (seh_out != nullptr) {
        *seh_out = 0;
    }
#if defined(_MSC_VER)
    DWORD seh = 0;
    __try {
        fn(controller, action, skill);
        return true;
    } __except (seh = GetExceptionCode(), EXCEPTION_EXECUTE_HANDLER) {
        if (seh_out != nullptr) {
            *seh_out = seh;
        }
        return false;
    }
#else
    fn(controller, action, skill);
    return true;
#endif
}

// PushGameState takes MSVC shared_ptr by value and destroys it. The extra
// use_count is consumed by the callee; do not decref this copy afterwards.
struct SharedPtrAbi {
    void* obj = nullptr;
    void* control = nullptr;
};

SharedPtrAbi addref_shared(void* obj, void* control) {
    SharedPtrAbi copy{obj, control};
    if (copy.control != nullptr) {
        InterlockedIncrement(reinterpret_cast<volatile LONG*>(
            static_cast<std::uint8_t*>(copy.control) +
            off::kSharedPtrUseCount));
    }
    return copy;
}

}  // namespace

void Actions::set_note(std::string text) {
    std::lock_guard<std::mutex> lock(mu_);
    note_ = std::move(text);
}

bool Actions::ready() const {
    std::lock_guard<std::mutex> lock(mu_);
    return use_flask_ != nullptr && push_state_ != nullptr &&
           pop_state_ != nullptr && session_unpause_ != nullptr &&
           queue_skill_ != nullptr;
}

std::string Actions::note() const {
    std::lock_guard<std::mutex> lock(mu_);
    return note_;
}

bool Actions::resolve(const Game& game) {
    UseFlaskSlotFn flask_fn = nullptr;
    PushGameStateFn push_fn = nullptr;
    PopGameStateFn pop_fn = nullptr;
    SessionUnpauseFn unpause_fn = nullptr;
    QueueSkillFn skill_fn = nullptr;
    {
        std::lock_guard<std::mutex> lock(mu_);
        flask_fn = use_flask_;
        push_fn = push_state_;
        pop_fn = pop_state_;
        unpause_fn = session_unpause_;
        skill_fn = queue_skill_;
        if (flask_fn != nullptr && push_fn != nullptr && pop_fn != nullptr &&
            unpause_fn != nullptr && skill_fn != nullptr) {
            return true;
        }
    }

    locator_.ensure_globals(game);

    std::size_t flask_hits = 0;
    std::size_t push_hits = 0;
    std::size_t pop_hits = 0;
    std::size_t unpause_hits = 0;
    std::size_t skill_hits = 0;
    if (flask_fn == nullptr) {
        if (const auto flask =
                find_unique(game, off::kUseFlaskSlotAob, &flask_hits)) {
            flask_fn = reinterpret_cast<UseFlaskSlotFn>(*flask);
        }
    }
    if (push_fn == nullptr) {
        if (const auto hit =
                find_unique(game, off::kPushGameStateAob, &push_hits)) {
            const auto addr = *hit - off::kPushGameStateAobToEntry;
            if (game.pointer_in_image(addr)) {
                push_fn = reinterpret_cast<PushGameStateFn>(addr);
            }
        }
    }
    if (pop_fn == nullptr) {
        if (const auto hit =
                find_unique(game, off::kPopGameStateAob, &pop_hits)) {
            const auto addr = *hit - off::kPopGameStateAobToEntry;
            if (game.pointer_in_image(addr)) {
                pop_fn = reinterpret_cast<PopGameStateFn>(addr);
            }
        }
    }
    if (unpause_fn == nullptr) {
        if (const auto hit =
                find_unique(game, off::kSessionUnpauseAob, &unpause_hits)) {
            unpause_fn = reinterpret_cast<SessionUnpauseFn>(*hit);
        }
    }
    if (skill_fn == nullptr) {
        if (const auto hit = find_unique(
                game, off::kQueueSkillFromStateControllerAob, &skill_hits)) {
            const auto addr =
                *hit - off::kQueueSkillFromStateControllerAobToEntry;
            if (game.pointer_in_image(addr)) {
                skill_fn = reinterpret_cast<QueueSkillFn>(addr);
            }
        }
    }

    char buf[192];
    if (flask_fn == nullptr || push_fn == nullptr || pop_fn == nullptr ||
        unpause_fn == nullptr || skill_fn == nullptr) {
        std::snprintf(
            buf, sizeof(buf),
            "AOB: flask %zu  push %zu  pop %zu  unpause %zu  skill %zu",
            flask_hits, push_hits, pop_hits, unpause_hits, skill_hits);
        dbg("action AOB flask=%zu/%p push=%zu/%p pop=%zu/%p unpause=%zu/%p "
            "skill=%zu/%p",
            flask_hits, reinterpret_cast<void*>(flask_fn), push_hits,
            reinterpret_cast<void*>(push_fn), pop_hits,
            reinterpret_cast<void*>(pop_fn), unpause_hits,
            reinterpret_cast<void*>(unpause_fn), skill_hits,
            reinterpret_cast<void*>(skill_fn));
    } else {
        std::snprintf(buf, sizeof(buf), "resolved");
        dbg("actions resolved flask=%p push=%p pop=%p unpause=%p skill=%p",
            reinterpret_cast<void*>(flask_fn), reinterpret_cast<void*>(push_fn),
            reinterpret_cast<void*>(pop_fn),
            reinterpret_cast<void*>(unpause_fn),
            reinterpret_cast<void*>(skill_fn));
    }

    {
        std::lock_guard<std::mutex> lock(mu_);
        use_flask_ = flask_fn;
        push_state_ = push_fn;
        pop_state_ = pop_fn;
        session_unpause_ = unpause_fn;
        queue_skill_ = skill_fn;
        note_ = buf;
    }
    return flask_fn != nullptr && push_fn != nullptr && pop_fn != nullptr &&
           unpause_fn != nullptr && skill_fn != nullptr;
}

void Actions::use_flask(const Game& game, std::uint32_t slot) {
    UseFlaskSlotFn fn = nullptr;
    {
        std::lock_guard<std::mutex> lock(mu_);
        fn = use_flask_;
        if (fn == nullptr) {
            note_ = "UseFlaskSlot not resolved";
            return;
        }
    }
    if (!locator_.ensure_globals(game)) {
        set_note("UseFlaskSlot skipped (locator AOB)");
        return;
    }
    const auto player = locator_.refresh(game);
    if (!player || player->session == 0) {
        set_note("no session (not in instance)");
        return;
    }
    const auto area =
        game.read<std::uintptr_t>(player->session + off::kSessionArea);
    if (!area || *area == 0) {
        set_note("UseFlaskSlot skipped (no area)");
        return;
    }
    const auto area_vt = game.read<std::uintptr_t>(*area);
    if (!area_vt || !game.pointer_in_image(*area_vt)) {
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

void Actions::use_skill(const Game& game, SkillUse use) {
    QueueSkillFn fn = nullptr;
    {
        std::lock_guard<std::mutex> lock(mu_);
        fn = queue_skill_;
        if (fn == nullptr) {
            note_ = "QueueSkill not resolved";
            return;
        }
    }
    if (use.skill == 0 || use.control == 0) {
        set_note("QueueSkill skipped (null skill)");
        return;
    }
    if (!locator_.ensure_globals(game)) {
        set_note("QueueSkill skipped (locator AOB)");
        return;
    }
    const auto player = locator_.refresh(game);
    if (!player || player->the_game == 0 || player->session == 0) {
        set_note("no session (not in instance)");
        return;
    }
    const auto controller = game.read<std::uintptr_t>(
        player->the_game + off::kTheGameStateController);
    if (!controller || *controller == 0) {
        set_note("QueueSkill skipped (no StateController)");
        return;
    }
    const auto area =
        game.read<std::uintptr_t>(player->session + off::kSessionArea);
    if (!area || *area == 0) {
        set_note("QueueSkill skipped (no area)");
        return;
    }
    const auto area_vt = game.read<std::uintptr_t>(*area);
    if (!area_vt || !game.pointer_in_image(*area_vt)) {
        set_note("QueueSkill skipped (area not live)");
        return;
    }
    SharedPtrAbi skill{reinterpret_cast<void*>(use.skill),
                       reinterpret_cast<void*>(use.control)};
    DWORD seh = 0;
    if (!invoke_queue_skill(fn, reinterpret_cast<void*>(*controller),
                            use.action_index, &skill, &seh)) {
        dbg("QueueSkill seh=%08X ctrl=%p skill=%p action=%u", seh,
            reinterpret_cast<void*>(*controller),
            reinterpret_cast<void*>(use.skill), use.action_index);
        set_note("QueueSkill raised");
        return;
    }
    char buf[96];
    std::snprintf(buf, sizeof(buf), "QueueSkill action=%u skill=%p",
                  use.action_index, reinterpret_cast<void*>(use.skill));
    set_note(buf);
}

void Actions::open_pause(const Game& game) {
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
    if (!locator_.ensure_globals(game)) {
        set_note("pause skipped (locator AOB)");
        return;
    }
    const auto player = locator_.refresh(game);
    if (!player || player->the_game == 0 || player->escape_slot == 0) {
        set_note("pause skipped (null EscapeMenuController)");
        return;
    }
    auto* const the_game = reinterpret_cast<void*>(player->the_game);
    if (escape_menu_on_stack(game, *player)) {
        dbg("pause pop game=%p", the_game);
        if (!invoke_pop(pop_fn, the_game, 1, true)) {
            set_note("PopGameState raised");
            return;
        }
        set_note("PopGameState queued");
        return;
    }
    if (unpause_fn != nullptr && player->session != 0) {
        auto* const session = reinterpret_cast<void*>(player->session);
        for (int i = 0; i < 8; ++i) {
            const auto paused = game.read<std::uint32_t>(
                player->session + off::kSessionPauseCount);
            if (!paused || *paused == 0) {
                break;
            }
            dbg("pause drain leftover count=%u session=%p", *paused, session);
            if (!invoke_unpause(unpause_fn, session)) {
                set_note("SessionUnpause raised");
                return;
            }
        }
    }
    const auto obj = game.read<void*>(player->escape_slot);
    const auto ctrl =
        game.read<void*>(player->escape_slot + sizeof(void*));
    if (!obj || *obj == 0 || !ctrl) {
        set_note("pause skipped (empty EscapeMenu slot)");
        return;
    }
    const auto vt =
        game.read<std::uintptr_t>(reinterpret_cast<std::uintptr_t>(*obj));
    const auto expected_vt =
        game.rva_to_va(off::kEscapeMenuControllerVtableRva);
    if (!vt || *vt != expected_vt) {
        dbg("pause bad vtable obj=%p vt=%p expected=%p", *obj,
            vt ? reinterpret_cast<void*>(*vt) : nullptr,
            reinterpret_cast<void*>(expected_vt));
        set_note("pause skipped (EscapeMenu vtable)");
        return;
    }
    std::uint32_t uses = 0;
    if (*ctrl != nullptr) {
        if (const auto n = game.read<std::uint32_t>(
                reinterpret_cast<std::uintptr_t>(*ctrl) +
                off::kSharedPtrUseCount)) {
            uses = *n;
        }
    }
    auto state = addref_shared(*obj, *ctrl);
    dbg("pause push game=%p obj=%p ctrl=%p uses=%u", the_game, state.obj,
        state.control, uses);
    if (!invoke_push(push_fn, the_game, &state, true)) {
        set_note("PushGameState raised");
        return;
    }
    set_note("PushGameState queued");
}

}  // namespace poe::overlay
