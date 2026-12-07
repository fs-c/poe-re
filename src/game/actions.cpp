#include "game/actions.hpp"
#include "game/player.hpp"
#include "game/handle.hpp"

#include "base/event_log.hpp"
#include "game/offsets.hpp"
#include "host/crash.hpp"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <string_view>

namespace poe {
namespace {

template <typename Fn>
void run_fn(void* fn) {
    (*static_cast<Fn*>(fn))();
}

// Runs `fn` and catches a fault in it (the game's code, or our pointer work
// on its structures). Nothing in this frame needs unwinding. `fn` is called
// through a pointer the compiler cannot see through: clang keeps a __try only
// around calls that may raise, so inlined pointer work would go unguarded.
template <typename Fn>
bool seh_call(Fn& fn, DWORD* code) {
    void (*volatile run)(void*) = &run_fn<Fn>;
    __try {
        run(&fn);
        return true;
    } __except (*code = GetExceptionCode(), EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// A probe (host/crash.hpp): a fault caught here is logged here, not recorded
// as a crash.
template <typename Fn>
bool guarded(const char* what, Fn&& fn) {
    DWORD code = 0;
    crash_probe_enter();
    const bool ok = seh_call(fn, &code);
    crash_probe_leave();
    if (ok) {
        return true;
    }
    auto e = events().event("game");
    e.add("what", "call_raised").add("call", what).hex("code", code);
    events().write(std::move(e));
    return false;
}

// Function entry `to_entry` bytes before the unique AOB hit, 0 if not found.
std::uintptr_t find_entry(const Game& game, std::string_view aob,
                          std::uint32_t to_entry, const char* tag) {
    const auto hit = game.find_unique_code(aob, tag);
    if (!hit) {
        return 0;
    }
    const auto addr = *hit - to_entry;
    return game.pointer_in_image(addr) ? addr : 0;
}

// UseFlaskSlot, QueueSkill and UseSkillAtTarget load session+area and vcall
// it. The area is null or freed during an instance swap, so its vtable must
// be in the image. Why the area is not usable, or null.
const char* area_not_live(const Game& game, std::uintptr_t session) {
    if (session == 0) {
        return "no session";
    }
    const auto area = game.read<std::uintptr_t>(session + session_area_offset());
    if (!area || *area == 0) {
        return "no area";
    }
    const auto vt = game.read<std::uintptr_t>(*area);
    return vt && game.pointer_in_image(*vt) ? nullptr : "area not live";
}

std::uintptr_t skill_hover(const Game& game, std::uintptr_t the_game) {
    std::uintptr_t p = the_game;
    for (const std::uint32_t off :
         {off::kTheGameStateController, off::kStateControllerInputRoot,
          off::kInputRootSkillInput, off::kSkillInputHoverOwner,
          off::kHoverOwnerHover}) {
        const auto next = game.read<std::uintptr_t>(p + off);
        if (!next || !plausible_ptr(*next)) {
            return 0;
        }
        p = *next;
    }
    return p;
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
    if (control != nullptr) {
        InterlockedIncrement(reinterpret_cast<volatile LONG*>(
            static_cast<std::uint8_t*>(control) + off::kSharedPtrUseCount));
    }
    slot[0] = obj;
    slot[1] = control;
    *reinterpret_cast<std::uint8_t**>(vec + 8) = end + off::kGameStateSlotStride;
}

}  // namespace

Actions::Fns Actions::fns() const {
    std::lock_guard<std::mutex> lock(mu_);
    return fns_;
}

bool Actions::ready() const {
    std::lock_guard<std::mutex> lock(mu_);
    return ready_;
}

std::string Actions::note() const {
    std::lock_guard<std::mutex> lock(mu_);
    return note_;
}

void Actions::set_note(const char* fmt, ...) {
    char buf[128];
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    std::lock_guard<std::mutex> lock(mu_);
    note_ = buf;
}

bool Actions::resolve() {
    if (ready()) {
        return true;
    }
    const auto t0 = std::chrono::steady_clock::now();
    Fns f;
    f.use_flask = reinterpret_cast<UseFlaskSlotFn>(
        find_entry(game_, off::kUseFlaskSlotAob, 0, "UseFlaskSlot"));
    f.pop_state = reinterpret_cast<PopGameStateFn>(find_entry(
        game_, off::kPopGameStateAob, off::kPopGameStateAobToEntry, "PopGameState"));
    f.queue_skill = reinterpret_cast<QueueSkillFn>(
        find_entry(game_, off::kQueueSkillFromStateControllerAob,
                   off::kQueueSkillFromStateControllerAobToEntry, "QueueSkill"));
    f.hover_set_entity = reinterpret_cast<HoverSetEntityFn>(
        find_entry(game_, off::kHoverSetEntityAob, off::kHoverSetEntityAobToEntry,
                   "Hover_SetEntity"));
    f.use_at_target = reinterpret_cast<UseSkillAtTargetFn>(
        find_entry(game_, off::kUseSkillAtTargetAob,
                   off::kUseSkillAtTargetAobToEntry, "UseSkillAtTarget"));
    const bool ok = f.use_flask != nullptr && f.pop_state != nullptr &&
                    f.queue_skill != nullptr && f.hover_set_entity != nullptr &&
                    f.use_at_target != nullptr;
    // The panel's note: "resolved", or "missing" and those not found.
    std::string note = ok ? "resolved" : "missing";
    std::vector<std::string> missing;
    for (const auto& [fn, name] : {std::pair{f.use_flask != nullptr, "UseFlaskSlot"},
                                   std::pair{f.pop_state != nullptr, "PopGameState"},
                                   std::pair{f.queue_skill != nullptr, "QueueSkill"},
                                   std::pair{f.hover_set_entity != nullptr, "Hover_SetEntity"},
                                   std::pair{f.use_at_target != nullptr, "UseSkillAtTarget"}}) {
        if (!fn) {
            missing.emplace_back(name);
            note += std::string(" ") + name;
        }
    }
    auto e = events().event("scan");
    e.add("what", "actions").add("ok", ok).add("missing", missing);
    e.add("ms", static_cast<std::int64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                              std::chrono::steady_clock::now() - t0)
                                              .count()));
    events().write(std::move(e));
    std::lock_guard<std::mutex> lock(mu_);
    fns_ = f;
    ready_ = ok;
    note_ = std::move(note);
    return ok;
}

void Actions::use_flask(const PlayerSnapshot& player, int slot) {
    const auto fn = fns().use_flask;
    if (fn == nullptr) {
        return;
    }
    if (const char* why = area_not_live(game_, player.session)) {
        set_note("flask %d skipped (%s)", slot + 1, why);
        return;
    }
    std::uint8_t result = 0;
    if (guarded("UseFlaskSlot", [&] {
            result = fn(reinterpret_cast<void*>(player.session),
                        static_cast<std::uint32_t>(slot));
        })) {
        set_note("flask %d -> %u", slot + 1, result);
    }
}

bool Actions::aim_hover(const PlayerSnapshot& player, GridPoint at,
                        HoverSetEntityFn set_entity) {
    const auto hover = skill_hover(game_, player.the_game);
    struct Vec2 {
        float x;
        float y;
    };
    if (hover == 0 || !game_.write<Vec2>(hover + off::kHoverWorldXY,
                                         Vec2{cell_world(at.x), cell_world(at.y)})) {
        set_note("aim skipped (no hover)");
        return false;
    }
    // A hovered entity overrides the ground. Store 0 first, then
    // Hover_SetEntity with the saved one removes its actor callback; a raw
    // store leaves the callback reading a null actor.
    const auto entity = game_.read<std::uintptr_t>(hover + off::kHoverEntity);
    if (!entity) {
        return false;
    }
    if (*entity == 0) {
        return true;
    }
    std::uintptr_t saved = *entity;
    return game_.write<std::uintptr_t>(hover + off::kHoverEntity, 0) &&
           guarded("Hover_SetEntity", [&] {
               set_entity(reinterpret_cast<void*>(hover), &saved);
           });
}

void Actions::use_skill(const PlayerSnapshot& player, const SkillUse& use) {
    const auto f = fns();
    if (f.queue_skill == nullptr || use.skill == 0 || use.control == 0) {
        return;
    }
    if (const char* why = area_not_live(game_, player.session)) {
        set_note("skill skipped (%s)", why);
        return;
    }
    const auto controller =
        game_.read<std::uintptr_t>(player.the_game + off::kTheGameStateController);
    if (player.the_game == 0 || !controller || *controller == 0) {
        set_note("skill skipped (no state controller)");
        return;
    }
    if (use.aim && !aim_hover(player, *use.aim, f.hover_set_entity)) {
        return;
    }
    // By-value shared_ptr<Skill>: {obj*, control*}.
    struct SharedPtr {
        void* obj;
        void* control;
    } skill{reinterpret_cast<void*>(use.skill), reinterpret_cast<void*>(use.control)};
    if (!guarded("QueueSkill", [&] {
            f.queue_skill(reinterpret_cast<void*>(*controller), use.action_index,
                          &skill);
        })) {
        return;
    }
    if (use.aim) {
        set_note("skill %u at %d,%d", use.action_index, use.aim->x, use.aim->y);
    } else {
        set_note("skill %u", use.action_index);
    }
}

void Actions::move_to(const PlayerSnapshot& player, std::uint16_t move_key,
                      GridPoint at) {
    use_at_target(player, move_key, 0, at, "move");
}

void Actions::interact(const PlayerSnapshot& player, std::int32_t entity_id,
                       GridPoint at) {
    use_at_target(player, kSkillKeyInteract, entity_id, at, "interact");
}

void Actions::use_at_target(const PlayerSnapshot& player, std::uint16_t skill_key,
                            std::int32_t entity_id, GridPoint at,
                            const char* label) {
    const auto fn = fns().use_at_target;
    if (fn == nullptr || skill_key == 0) {
        return;
    }
    if (const char* why = area_not_live(game_, player.session)) {
        set_note("%s skipped (%s)", label, why);
        return;
    }
    const std::int32_t grid[2] = {at.x, at.y};
    if (guarded("UseSkillAtTarget", [&] {
            fn(reinterpret_cast<void*>(player.session), skill_key, entity_id,
               grid, 0, 0);
        })) {
        set_note("%s %d,%d", label, at.x, at.y);
    }
}

void Actions::toggle_pause(const PlayerSnapshot& player) {
    const auto pop = fns().pop_state;
    if (pop == nullptr || player.the_game == 0 || player.escape_slot == 0) {
        set_note("pause skipped (no escape menu)");
        return;
    }
    if (!escape_menu_on_stack(game_, player)) {
        open_escape_menu(player);
        return;
    }
    if (guarded("PopGameState", [&] {
            pop(reinterpret_cast<void*>(player.the_game), 1, true);
        })) {
        set_note("escape menu closed");
    }
}

// PushGameState cannot open it: it Closes the current top, which in game is
// GameStateController (tearing down InGameState). Instead the controller is
// appended to TheGame's stacks the way PushGameState does on an empty stack,
// then its Open (vfunc +0x48) runs, which builds the menu and pauses.
void Actions::open_escape_menu(const PlayerSnapshot& player) {
    const auto obj = game_.read<std::uintptr_t>(player.escape_slot);
    const auto control =
        game_.read<std::uintptr_t>(player.escape_slot + sizeof(void*));
    const auto vt = obj && *obj != 0 ? game_.read<std::uintptr_t>(*obj)
                                     : std::nullopt;
    if (!vt || *vt != player.escape_vtable || !control) {
        set_note("pause skipped (escape menu slot)");
        return;
    }
    const auto widget = game_.read<std::uintptr_t>(*obj + off::kEscapeMenuWidget);
    const auto open = game_.read<std::uintptr_t>(*vt + off::kGameStateVfuncOpen);
    if (!widget || *widget != 0 || !open || !game_.pointer_in_image(*open)) {
        set_note("pause skipped (escape menu already built)");
        return;
    }
    bool room = false;
    const bool ok = guarded("EscapeMenuController_Open", [&] {
        auto* const g = reinterpret_cast<std::uint8_t*>(player.the_game);
        auto* const primary = g + off::kTheGameStateStackBegin;
        auto* const tick = g + off::kTheGameTickStackBegin;
        // While OnFrame runs, the tick stack is resynced from the primary
        // once it is marked dirty.
        const bool in_frame =
            *reinterpret_cast<std::intptr_t*>(g + off::kTheGameStateReentrancy) != 0;
        room = vector_has_room(primary) && (in_frame || vector_has_room(tick));
        if (!room) {
            return;
        }
        auto* const menu = reinterpret_cast<void*>(*obj);
        auto* const ctrl = reinterpret_cast<void*>(*control);
        append_shared(primary, menu, ctrl);
        if (in_frame) {
            *(g + off::kTheGameStateDirty) = 1;
        } else {
            append_shared(tick, menu, ctrl);
        }
        reinterpret_cast<void (*)(void*)>(*open)(menu);
    });
    if (ok) {
        set_note(room ? "escape menu opened" : "pause skipped (state stack full)");
    }
}

}  // namespace poe
