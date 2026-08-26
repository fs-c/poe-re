#include "overlay/actions.hpp"
#include "overlay/log.hpp"

#include "poe/offsets.hpp"
#include "poe/pattern.hpp"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <chrono>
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
                                          std::size_t* hit_count,
                                          const char* tag) {
    const auto pattern = BytePattern::parse(aob);
    if (!pattern) {
        if (hit_count != nullptr) {
            *hit_count = 0;
        }
        return std::nullopt;
    }
    const auto hits =
        game.find_pattern(*pattern, game.executable_image_regions(), 1, tag);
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

// TheGame vector<shared_ptr> at `vec`: begin+0, end+8, cap+16.
bool vector_has_room(std::uint8_t* vec) {
    auto* const begin = *reinterpret_cast<std::uint8_t**>(vec);
    auto* const end = *reinterpret_cast<std::uint8_t**>(vec + 8);
    auto* const cap = *reinterpret_cast<std::uint8_t**>(vec + 16);
    return begin != nullptr && end != nullptr && cap != nullptr &&
           end + off::kGameStateSlotStride <= cap;
}

void append_shared(std::uint8_t* vec, void* obj, void* control) {
    auto* const end = *reinterpret_cast<std::uint8_t**>(vec + 8);
    auto* const slot = reinterpret_cast<void**>(end);
    slot[0] = nullptr;
    slot[1] = nullptr;
    if (control != nullptr) {
        InterlockedIncrement(reinterpret_cast<volatile LONG*>(
            static_cast<std::uint8_t*>(control) + off::kSharedPtrUseCount));
    }
    slot[0] = obj;
    slot[1] = control;
    *reinterpret_cast<std::uint8_t**>(vec + 8) = end + off::kGameStateSlotStride;
}

using GameStateOpenFn = void (*)(void* self);

// Append EscapeMenuController onto TheGame's stacks (empty-stack PushGameState
// path) then vcall Open. PushGameState itself Closes the current top
// (GameStateController_LeaveInGame) and cannot be used for pause.
enum class OverlayPauseStatus : int { Ok = 0, NoRoom = 1, Seh = 2 };

OverlayPauseStatus overlay_open_escape(void* the_game,
                                       void* obj,
                                       void* control) {
    OverlayPauseStatus status = OverlayPauseStatus::Seh;
#if defined(_MSC_VER)
    DWORD seh = 0;
    __try {
        auto* const g = static_cast<std::uint8_t*>(the_game);
        auto* const primary = g + off::kTheGameStateStackBegin;
        auto* const tick = g + off::kTheGameTickStackBegin;
        const auto reent = *reinterpret_cast<std::intptr_t*>(
            g + off::kTheGameStateReentrancy);
        if (!vector_has_room(primary) ||
            (reent == 0 && !vector_has_room(tick))) {
            status = OverlayPauseStatus::NoRoom;
        } else {
            append_shared(primary, obj, control);
            if (reent == 0) {
                append_shared(tick, obj, control);
            } else {
                *(g + off::kTheGameStateDirty) = 1;
            }
            void** const vt = *reinterpret_cast<void***>(obj);
            const auto open = reinterpret_cast<GameStateOpenFn>(
                vt[off::kGameStateVfuncOpen / sizeof(void*)]);
            open(obj);
            status = OverlayPauseStatus::Ok;
        }
    } __except (seh = GetExceptionCode(), EXCEPTION_EXECUTE_HANDLER) {
        dbg("overlay_open_escape seh=%08X game=%p obj=%p", seh, the_game, obj);
        status = OverlayPauseStatus::Seh;
    }
#else
    auto* const g = static_cast<std::uint8_t*>(the_game);
    auto* const primary = g + off::kTheGameStateStackBegin;
    auto* const tick = g + off::kTheGameTickStackBegin;
    const auto reent =
        *reinterpret_cast<std::intptr_t*>(g + off::kTheGameStateReentrancy);
    if (!vector_has_room(primary) || (reent == 0 && !vector_has_room(tick))) {
        return OverlayPauseStatus::NoRoom;
    }
    append_shared(primary, obj, control);
    if (reent == 0) {
        append_shared(tick, obj, control);
    } else {
        *(g + off::kTheGameStateDirty) = 1;
    }
    void** const vt = *reinterpret_cast<void***>(obj);
    const auto open = reinterpret_cast<GameStateOpenFn>(
        vt[off::kGameStateVfuncOpen / sizeof(void*)]);
    open(obj);
    status = OverlayPauseStatus::Ok;
#endif
    return status;
}

struct SharedPtrAbi {
    void* obj = nullptr;
    void* control = nullptr;
};

}  // namespace

void Actions::set_note(std::string text) {
    std::lock_guard<std::mutex> lock(mu_);
    note_ = std::move(text);
}

bool Actions::ready() const {
    std::lock_guard<std::mutex> lock(mu_);
    return use_flask_ != nullptr && pop_state_ != nullptr &&
           queue_skill_ != nullptr;
}

std::string Actions::note() const {
    std::lock_guard<std::mutex> lock(mu_);
    return note_;
}

bool Actions::resolve(const Game& game) {
    const auto t0 = std::chrono::steady_clock::now();
    UseFlaskSlotFn flask_fn = nullptr;
    PopGameStateFn pop_fn = nullptr;
    QueueSkillFn skill_fn = nullptr;
    {
        std::lock_guard<std::mutex> lock(mu_);
        flask_fn = use_flask_;
        pop_fn = pop_state_;
        skill_fn = queue_skill_;
        if (flask_fn != nullptr && pop_fn != nullptr && skill_fn != nullptr) {
            return true;
        }
    }

    locator_.ensure_globals(game);

    std::size_t flask_hits = 0;
    std::size_t pop_hits = 0;
    std::size_t skill_hits = 0;
    if (flask_fn == nullptr) {
        if (const auto flask =
                find_unique(game, off::kUseFlaskSlotAob, &flask_hits,
                            "UseFlaskSlot")) {
            flask_fn = reinterpret_cast<UseFlaskSlotFn>(*flask);
        }
    }
    if (pop_fn == nullptr) {
        if (const auto hit =
                find_unique(game, off::kPopGameStateAob, &pop_hits,
                            "PopGameState")) {
            const auto addr = *hit - off::kPopGameStateAobToEntry;
            if (game.pointer_in_image(addr)) {
                pop_fn = reinterpret_cast<PopGameStateFn>(addr);
            }
        }
    }
    if (skill_fn == nullptr) {
        if (const auto hit = find_unique(
                game, off::kQueueSkillFromStateControllerAob, &skill_hits,
                "QueueSkill")) {
            const auto addr =
                *hit - off::kQueueSkillFromStateControllerAobToEntry;
            if (game.pointer_in_image(addr)) {
                skill_fn = reinterpret_cast<QueueSkillFn>(addr);
            }
        }
    }

    char buf[192];
    if (flask_fn == nullptr || pop_fn == nullptr || skill_fn == nullptr) {
        std::snprintf(buf, sizeof(buf), "AOB: flask %zu  pop %zu  skill %zu",
                      flask_hits, pop_hits, skill_hits);
        dbg("action AOB flask=%zu/%p pop=%zu/%p skill=%zu/%p", flask_hits,
            reinterpret_cast<void*>(flask_fn), pop_hits,
            reinterpret_cast<void*>(pop_fn), skill_hits,
            reinterpret_cast<void*>(skill_fn));
    } else {
        std::snprintf(buf, sizeof(buf), "resolved");
        dbg("actions resolved flask=%p pop=%p skill=%p",
            reinterpret_cast<void*>(flask_fn), reinterpret_cast<void*>(pop_fn),
            reinterpret_cast<void*>(skill_fn));
    }

    {
        std::lock_guard<std::mutex> lock(mu_);
        use_flask_ = flask_fn;
        pop_state_ = pop_fn;
        queue_skill_ = skill_fn;
        note_ = buf;
    }
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now() - t0)
                        .count();
    dbg("actions resolve %lldms ready=%d", static_cast<long long>(ms),
        (flask_fn != nullptr && pop_fn != nullptr && skill_fn != nullptr) ? 1
                                                                         : 0);
    return flask_fn != nullptr && pop_fn != nullptr && skill_fn != nullptr;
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
    if (!locator_.ready()) {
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
    if (!locator_.ready()) {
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
    PopGameStateFn pop_fn = nullptr;
    {
        std::lock_guard<std::mutex> lock(mu_);
        pop_fn = pop_state_;
        if (pop_fn == nullptr) {
            note_ = "PopGameState not resolved";
            return;
        }
    }
    if (!locator_.ready()) {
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
    const auto obj = game.read<void*>(player->escape_slot);
    const auto ctrl = game.read<void*>(player->escape_slot + sizeof(void*));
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
    const auto widget = game.read<std::uintptr_t>(
        reinterpret_cast<std::uintptr_t>(*obj) + off::kEscapeMenuWidget);
    if (widget && *widget != 0) {
        dbg("pause skipped (widget already live) obj=%p widget=%p", *obj,
            reinterpret_cast<void*>(*widget));
        set_note("pause skipped (EscapeMenu already constructed)");
        return;
    }
    const auto open_vt = game.read<std::uintptr_t>(*vt + off::kGameStateVfuncOpen);
    if (!open_vt || !game.pointer_in_image(*open_vt)) {
        set_note("pause skipped (Open vfunc)");
        return;
    }
    dbg("pause overlay-open game=%p obj=%p ctrl=%p", the_game, *obj, *ctrl);
    switch (overlay_open_escape(the_game, *obj, *ctrl)) {
        case OverlayPauseStatus::Ok:
            set_note("EscapeMenuController_Open");
            break;
        case OverlayPauseStatus::NoRoom:
            set_note("pause skipped (state stack full)");
            break;
        case OverlayPauseStatus::Seh:
            set_note("EscapeMenuController_Open raised");
            break;
    }
}

}  // namespace poe::overlay
