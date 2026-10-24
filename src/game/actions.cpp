#include "game/actions.hpp"
#include "game/log.hpp"

#include "game/activity.hpp"
#include "game/offsets.hpp"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace poe {
namespace {

// Function entry `to_entry` bytes before the unique AOB hit. 0 if not found.
std::uintptr_t find_entry(const Game& game,
                          std::string_view aob,
                          std::uint32_t to_entry,
                          const char* tag) {
    const auto hit = game.find_unique_code(aob, tag);
    if (!hit) {
        return 0;
    }
    const auto addr = *hit - to_entry;
    return game.pointer_in_image(addr) ? addr : 0;
}

std::uint8_t invoke_flask(Actions::UseFlaskSlotFn fn,
                          void* session,
                          std::uint32_t slot,
                          bool* crashed) {
    *crashed = false;
    DWORD seh = 0;
    __try {
        return fn(session, slot);
    } __except (seh = GetExceptionCode(), EXCEPTION_EXECUTE_HANDLER) {
        *crashed = true;
        dbg("UseFlaskSlot seh=%08X session=%p slot=%u", seh, session, slot);
        return 0;
    }
}

bool invoke_pop(Actions::PopGameStateFn fn,
                void* game,
                std::uint32_t count,
                bool deferred) {
    DWORD seh = 0;
    __try {
        fn(game, count, deferred);
        return true;
    } __except (seh = GetExceptionCode(), EXCEPTION_EXECUTE_HANDLER) {
        dbg("PopGameState seh=%08X game=%p count=%u deferred=%d", seh, game,
            count, deferred ? 1 : 0);
        return false;
    }
}

// UseFlaskSlot, QueueSkill and UseSkillAtTarget load session+area and vcall
// it. The area is null or freed during an instance swap, so its vtable must be
// in the image. Returns why the area is not usable, or nullptr.
const char* area_not_live(const Game& game, std::uintptr_t session) {
    if (session == 0) {
        return "no session";
    }
    const auto area_off = session_area_offset();
    if (area_off == 0) {
        return "no area offset";
    }
    const auto area = game.read<std::uintptr_t>(session + area_off);
    if (!area || *area == 0) {
        return "no area";
    }
    const auto area_vt = game.read<std::uintptr_t>(*area);
    if (!area_vt || !game.pointer_in_image(*area_vt)) {
        return "area not live";
    }
    return nullptr;
}

bool invoke_clear_hover(Actions::ClearHoverEntityFn fn,
                        void* hover,
                        std::uintptr_t* entity,
                        DWORD* seh_out) {
    if (seh_out != nullptr) {
        *seh_out = 0;
    }
    DWORD seh = 0;
    __try {
        fn(hover, entity);
        return true;
    } __except (seh = GetExceptionCode(), EXCEPTION_EXECUTE_HANDLER) {
        if (seh_out != nullptr) {
            *seh_out = seh;
        }
        return false;
    }
}

bool invoke_skill_at_target(Actions::UseSkillAtTargetFn fn,
                            void* session,
                            std::uint16_t skill_key,
                            std::int32_t entity_id,
                            const std::int32_t* grid,
                            std::uint16_t flags,
                            std::uint8_t extra,
                            DWORD* seh_out) {
    if (seh_out != nullptr) {
        *seh_out = 0;
    }
    DWORD seh = 0;
    __try {
        fn(session, skill_key, entity_id, grid, flags, extra);
        return true;
    } __except (seh = GetExceptionCode(), EXCEPTION_EXECUTE_HANDLER) {
        if (seh_out != nullptr) {
            *seh_out = seh;
        }
        return false;
    }
}

bool invoke_queue_skill(Actions::QueueSkillFn fn,
                        void* controller,
                        std::uint32_t action,
                        void* skill,
                        DWORD* seh_out) {
    if (seh_out != nullptr) {
        *seh_out = 0;
    }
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
    return status;
}

struct SharedPtrAbi {
    void* obj = nullptr;
    void* control = nullptr;
};

std::optional<std::uintptr_t> skill_hover(const Game& game,
                                          std::uintptr_t the_game) {
    if (the_game == 0) {
        return std::nullopt;
    }
    const auto sc =
        game.read<std::uintptr_t>(the_game + off::kTheGameStateController);
    if (!sc || !plausible_ptr(*sc)) {
        return std::nullopt;
    }
    const auto inner =
        game.read<std::uintptr_t>(*sc + off::kStateControllerInputRoot);
    if (!inner || !plausible_ptr(*inner)) {
        return std::nullopt;
    }
    const auto sic =
        game.read<std::uintptr_t>(*inner + off::kInputRootSkillInput);
    if (!sic || !plausible_ptr(*sic)) {
        return std::nullopt;
    }
    const auto owner =
        game.read<std::uintptr_t>(*sic + off::kSkillInputHoverOwner);
    if (!owner || !plausible_ptr(*owner)) {
        return std::nullopt;
    }
    const auto hover =
        game.read<std::uintptr_t>(*owner + off::kHoverOwnerHover);
    if (!hover || !plausible_ptr(*hover)) {
        return std::nullopt;
    }
    return hover;
}

enum class AimStatus { Ok, NoHover, ClearFailed };

AimStatus aim_hover_world(const Game& game,
                          std::uintptr_t the_game,
                          float x,
                          float y,
                          Actions::ClearHoverEntityFn clear_fn) {
    if (!std::isfinite(x) || !std::isfinite(y)) {
        return AimStatus::NoHover;
    }
    const auto hover = skill_hover(game, the_game);
    if (!hover) {
        return AimStatus::NoHover;
    }
    struct Vec2 {
        float x;
        float y;
    };
    if (!game.write<Vec2>(*hover + off::kHoverWorldXY, Vec2{x, y})) {
        return AimStatus::NoHover;
    }
    const auto entity = game.read<std::uintptr_t>(*hover + off::kHoverEntity);
    if (!entity) {
        return AimStatus::NoHover;
    }
    if (*entity == 0) {
        return AimStatus::Ok;
    }
    if (clear_fn == nullptr) {
        dbg("aim hover skipped (Hover_SetEntity unresolved) entity=%p",
            reinterpret_cast<void*>(*entity));
        return AimStatus::ClearFailed;
    }
    std::uintptr_t saved = *entity;
    if (!game.write<std::uintptr_t>(*hover + off::kHoverEntity, 0)) {
        return AimStatus::ClearFailed;
    }
    DWORD seh = 0;
    if (!invoke_clear_hover(clear_fn, reinterpret_cast<void*>(*hover), &saved,
                            &seh)) {
        dbg("Hover_SetEntity seh=%08X hover=%p entity=%p", seh,
            reinterpret_cast<void*>(*hover), reinterpret_cast<void*>(saved));
        return AimStatus::ClearFailed;
    }
    return AimStatus::Ok;
}

}  // namespace

SkillUse aimed_skill_use(const SkillSnapshot& skill,
                         std::int32_t grid_x,
                         std::int32_t grid_y) {
    SkillUse use{skill.address, skill.control, skill.action_index};
    use.grid_x = grid_x;
    use.grid_y = grid_y;
    use.world_x = (static_cast<float>(grid_x) + 0.5f) * kTileWorld;
    use.world_y = (static_cast<float>(grid_y) + 0.5f) * kTileWorld;
    use.targeted = true;
    return use;
}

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
    ClearHoverEntityFn clear_fn = nullptr;
    UseSkillAtTargetFn target_fn = nullptr;
    {
        std::lock_guard<std::mutex> lock(mu_);
        flask_fn = use_flask_;
        pop_fn = pop_state_;
        skill_fn = queue_skill_;
        clear_fn = clear_hover_;
        target_fn = use_at_target_;
        if (flask_fn != nullptr && pop_fn != nullptr && skill_fn != nullptr &&
            target_fn != nullptr && clear_fn != nullptr) {
            return true;
        }
    }

    if (flask_fn == nullptr) {
        flask_fn = reinterpret_cast<UseFlaskSlotFn>(
            find_entry(game, off::kUseFlaskSlotAob, 0, "UseFlaskSlot"));
    }
    if (pop_fn == nullptr) {
        pop_fn = reinterpret_cast<PopGameStateFn>(
            find_entry(game, off::kPopGameStateAob,
                       off::kPopGameStateAobToEntry, "PopGameState"));
    }
    if (skill_fn == nullptr) {
        skill_fn = reinterpret_cast<QueueSkillFn>(find_entry(
            game, off::kQueueSkillFromStateControllerAob,
            off::kQueueSkillFromStateControllerAobToEntry, "QueueSkill"));
    }
    if (clear_fn == nullptr) {
        clear_fn = reinterpret_cast<ClearHoverEntityFn>(
            find_entry(game, off::kHoverSetEntityAob,
                       off::kHoverSetEntityAobToEntry, "Hover_SetEntity"));
    }
    if (target_fn == nullptr) {
        target_fn = reinterpret_cast<UseSkillAtTargetFn>(
            find_entry(game, off::kUseSkillAtTargetAob,
                       off::kUseSkillAtTargetAobToEntry, "UseSkillAtTarget"));
    }

    std::string note = "resolved";
    const std::pair<const void*, const char*> fns[] = {
        {reinterpret_cast<const void*>(flask_fn), "flask"},
        {reinterpret_cast<const void*>(pop_fn), "pop"},
        {reinterpret_cast<const void*>(skill_fn), "skill"},
        {reinterpret_cast<const void*>(clear_fn), "hover"},
        {reinterpret_cast<const void*>(target_fn), "target"},
    };
    for (const auto& [fn, name] : fns) {
        if (fn == nullptr) {
            note += note == "resolved" ? ", missing " : " ";
            note += name;
        }
    }
    const bool ready =
        flask_fn != nullptr && pop_fn != nullptr && skill_fn != nullptr;
    {
        std::lock_guard<std::mutex> lock(mu_);
        use_flask_ = flask_fn;
        pop_state_ = pop_fn;
        queue_skill_ = skill_fn;
        clear_hover_ = clear_fn;
        use_at_target_ = target_fn;
        note_ = note;
    }
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now() - t0)
                        .count();
    dbg("actions %s (%lldms)", note.c_str(), static_cast<long long>(ms));
    return ready;
}

void Actions::use_flask(const Game& game,
                       const PlayerSnapshot& player,
                       std::uint32_t slot) {
    UseFlaskSlotFn fn = nullptr;
    {
        std::lock_guard<std::mutex> lock(mu_);
        fn = use_flask_;
        if (fn == nullptr) {
            note_ = "UseFlaskSlot not resolved";
            return;
        }
    }
    if (const char* why = area_not_live(game, player.session)) {
        set_note(std::string("UseFlaskSlot skipped (") + why + ")");
        return;
    }
    bool crashed = false;
    const std::uint8_t ok = invoke_flask(
        fn, reinterpret_cast<void*>(player.session), slot, &crashed);
    if (crashed) {
        dbg("UseFlaskSlot raised slot=%u session=%p", slot,
            reinterpret_cast<void*>(player.session));
        set_note("UseFlaskSlot raised");
        return;
    }
    char buf[80];
    std::snprintf(buf, sizeof(buf), "UseFlaskSlot(%u) -> %u", slot, ok);
    set_note(buf);
}

void Actions::use_skill(const Game& game,
                       const PlayerSnapshot& player,
                       const SkillUse& use) {
    QueueSkillFn fn = nullptr;
    ClearHoverEntityFn clear_fn = nullptr;
    {
        std::lock_guard<std::mutex> lock(mu_);
        fn = queue_skill_;
        clear_fn = clear_hover_;
        if (fn == nullptr) {
            note_ = "QueueSkill not resolved";
            return;
        }
    }
    if (use.targeted) {
        if (player.the_game == 0) {
            set_note("aim skipped (no TheGame)");
            return;
        }
        const AimStatus aim = aim_hover_world(
            game, player.the_game, use.world_x, use.world_y, clear_fn);
        if (aim == AimStatus::ClearFailed) {
            set_note("aim skipped (Hover_SetEntity)");
            return;
        }
        if (aim != AimStatus::Ok) {
            set_note("aim skipped (no hover)");
            dbg("aim hover failed game=%p xy=%.1f,%.1f",
                reinterpret_cast<void*>(player.the_game), use.world_x,
                use.world_y);
            return;
        }
        dbg("aim hover xy=%.1f,%.1f grid=%d,%d", use.world_x, use.world_y,
            use.grid_x, use.grid_y);
    }
    if (use.skill == 0 || use.control == 0) {
        set_note("QueueSkill skipped (null skill)");
        return;
    }
    if (const char* why = area_not_live(game, player.session)) {
        set_note(std::string("QueueSkill skipped (") + why + ")");
        return;
    }
    const auto controller = game.read<std::uintptr_t>(
        player.the_game + off::kTheGameStateController);
    if (player.the_game == 0 || !controller || *controller == 0) {
        set_note("QueueSkill skipped (no StateController)");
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
    if (use.targeted) {
        std::snprintf(buf, sizeof(buf), "QueueSkill aim=%.0f,%.0f action=%u",
                      use.world_x, use.world_y, use.action_index);
    } else {
        std::snprintf(buf, sizeof(buf), "QueueSkill action=%u skill=%p",
                      use.action_index, reinterpret_cast<void*>(use.skill));
    }
    set_note(buf);
}

void Actions::move_to_grid(const Game& game,
                           const PlayerSnapshot& player,
                           std::uint16_t skill_key,
                           std::int32_t grid_x,
                           std::int32_t grid_y,
                           const char* label) {
    use_at_target(game, player, skill_key, 0, grid_x, grid_y,
                  label != nullptr ? label : "move");
}

void Actions::pick_up(const Game& game,
                      const PlayerSnapshot& player,
                      std::int32_t entity_id,
                      std::int32_t grid_x,
                      std::int32_t grid_y) {
    use_at_target(game, player, off::kSkillKeyInteract, entity_id, grid_x,
                  grid_y, "pick up");
}

void Actions::use_at_target(const Game& game,
                            const PlayerSnapshot& player,
                            std::uint16_t skill_key,
                            std::int32_t entity_id,
                            std::int32_t grid_x,
                            std::int32_t grid_y,
                            const char* label) {
    UseSkillAtTargetFn fn = nullptr;
    {
        std::lock_guard<std::mutex> lock(mu_);
        fn = use_at_target_;
    }
    if (fn == nullptr) {
        set_note(std::string(label) + " skipped (no UseSkillAtTarget)");
        return;
    }
    if (skill_key == 0) {
        set_note(std::string(label) + " skipped (no skill key)");
        return;
    }
    if (const char* why = area_not_live(game, player.session)) {
        set_note(std::string(label) + " skipped (" + why + ")");
        return;
    }
    const std::int32_t grid[2] = {grid_x, grid_y};
    DWORD seh = 0;
    if (!invoke_skill_at_target(fn, reinterpret_cast<void*>(player.session),
                                skill_key, entity_id, grid, 0, 0, &seh)) {
        dbg("UseSkillAtTarget seh=%08X grid=%d,%d key=%u entity=%d", seh, grid_x,
            grid_y, skill_key, entity_id);
        set_note("UseSkillAtTarget raised");
        return;
    }
    char buf[80];
    std::snprintf(buf, sizeof(buf), "%s %d,%d", label, grid_x, grid_y);
    set_note(buf);
}

void Actions::open_pause(const Game& game, const PlayerSnapshot& player) {
    PopGameStateFn pop_fn = nullptr;
    {
        std::lock_guard<std::mutex> lock(mu_);
        pop_fn = pop_state_;
        if (pop_fn == nullptr) {
            note_ = "PopGameState not resolved";
            return;
        }
    }
    if (player.the_game == 0 || player.escape_slot == 0) {
        set_note("pause skipped (null EscapeMenuController)");
        return;
    }
    auto* const the_game = reinterpret_cast<void*>(player.the_game);
    if (escape_menu_on_stack(game, player)) {
        dbg("pause pop game=%p", the_game);
        if (!invoke_pop(pop_fn, the_game, 1, true)) {
            set_note("PopGameState raised");
            return;
        }
        set_note("PopGameState queued");
        return;
    }
    const auto obj = game.read<void*>(player.escape_slot);
    const auto ctrl = game.read<void*>(player.escape_slot + sizeof(void*));
    if (!obj || *obj == 0 || !ctrl) {
        set_note("pause skipped (empty EscapeMenu slot)");
        return;
    }
    const auto vt =
        game.read<std::uintptr_t>(reinterpret_cast<std::uintptr_t>(*obj));
    const auto expected_vt = player.escape_vtable;
    if (!vt || expected_vt == 0 || *vt != expected_vt) {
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

}  // namespace poe
