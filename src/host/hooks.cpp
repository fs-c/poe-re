#include "parts.hpp"

#include "base/log.hpp"

#include "MinHook.h"

#include <algorithm>
#include <string>
#include <vector>

namespace poe::overlay {
namespace {

struct PlannedHook {
    void* target;
    void* detour;
    void** orig;
    std::string name;  // copied: callers pass a buffer of their own
};
std::vector<PlannedHook> g_planned;
// MinHook is initialized (hooks_start ran): hooks are created as found.
bool g_started = false;

bool create_hook(const PlannedHook& h) {
    const MH_STATUS st = MH_CreateHook(h.target, h.detour, h.orig);
    if (st == MH_OK) {
        dbg_mod(h.name.c_str(), h.target);
        return true;
    }
    dbg("hook %s failed (%d)", h.name.c_str(), static_cast<int>(st));
    return false;
}

}  // namespace

bool claimed(void* const* orig) {
    return std::any_of(g_planned.begin(), g_planned.end(),
                       [&](const PlannedHook& h) { return h.orig == orig; });
}

bool hook_fn(void* target, void* detour, void** orig, const char* name) {
    if (target == nullptr) {
        return false;
    }
    if (std::any_of(g_planned.begin(), g_planned.end(),
                    [&](const PlannedHook& h) { return h.target == target; })) {
        return true;  // both dummies share the function
    }
    const PlannedHook h{target, detour, orig, name};
    if (g_started && !create_hook(h)) {
        return false;
    }
    g_planned.push_back(h);
    return true;
}

void hooks_clear_planned() {
    g_planned.clear();
}

bool hooks_start(const char** why) {
    const MH_STATUS mh = MH_Initialize();
    if (mh != MH_OK) {
        // MH_ERROR_ALREADY_INITIALIZED too: hooks of an earlier start would
        // still be in.
        dbg("MH_Initialize failed (%d)", static_cast<int>(mh));
        *why = "MH_Initialize failed";
        return false;
    }
    g_started = true;
    for (const auto& h : g_planned) {
        if (!create_hook(h)) {
            *why = "a hook could not be created";
            return false;
        }
    }
    const MH_STATUS en = MH_EnableHook(MH_ALL_HOOKS);
    if (en != MH_OK) {
        dbg("MH_EnableHook failed (%d)", static_cast<int>(en));
        *why = "MH_EnableHook failed";
        return false;
    }
    return true;
}

bool hooks_started() {
    return g_started;
}

bool hook_enable(void* target, const char* name) {
    const MH_STATUS en = MH_EnableHook(target);
    if (en != MH_OK && en != MH_ERROR_ENABLED) {
        dbg("%s enable failed (%d)", name, static_cast<int>(en));
        return false;
    }
    return true;
}

void hooks_disable() {
    if (!g_started) {
        return;
    }
    const MH_STATUS st = MH_DisableHook(MH_ALL_HOOKS);
    if (st != MH_OK) {
        dbg("MH_DisableHook failed (%d)", static_cast<int>(st));
    }
}

void hooks_release() {
    if (g_started) {
        const MH_STATUS st = MH_Uninitialize();
        if (st != MH_OK) {
            dbg("MH_Uninitialize failed (%d)", static_cast<int>(st));
        }
        g_started = false;
    }
    g_planned.clear();
}

}  // namespace poe::overlay
