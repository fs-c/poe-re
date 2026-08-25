#include "poe/activity.hpp"
#include "poe/buffs.hpp"
#include "poe/flask.hpp"
#include "poe/inventory.hpp"
#include "poe/life.hpp"
#include "poe/offsets.hpp"
#include "poe/player.hpp"
#include "poe/process.hpp"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {

void print_usage() {
    std::cout << "poe-memdump — read-only Path of Exile process inspector\n"
              << "Uses PROCESS_VM_READ only. Does not write memory or inject "
                 "code.\n\n"
              << "Usage:\n"
              << "  poe-memdump [opts] player\n"
              << "  poe-memdump [opts] flasks\n"
              << "  poe-memdump [opts] buffs\n"
              << "  poe-memdump [opts] scan [--min-life N]\n"
              << "  poe-memdump [opts] life <hex-addr>\n"
              << "  poe-memdump [opts] watch <hex-addr> [--ms N]\n"
              << "  poe-memdump [opts] inventories <hex-addr>\n"
              << "  poe-memdump [opts] statics\n\n"
              << "Options:\n"
              << "  --pid N       Attach to this PID\n"
              << "  --exe NAME    Process exe (default: PathOfExileSteam.exe)\n"
              << "  --min-life N  Hide Life candidates with max life below N\n"
              << "  --ms N        Watch refresh interval (default 500)\n"
              << "  --raw         Hex-dump Life, flask inventory, or Buffs "
                 "component\n";
}

std::uintptr_t parse_addr(std::string_view s) {
    if (s.size() >= 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        s.remove_prefix(2);
    }
    char* end = nullptr;
    const auto value = std::strtoull(s.data(), &end, 16);
    if (end == s.data() || value == 0) {
        return 0;
    }
    return static_cast<std::uintptr_t>(value);
}

void print_pool(const char* name,
                const poe::VitalPool& pool,
                std::uintptr_t image_base) {
    const auto vtable_rva =
        pool.vtable >= image_base ? pool.vtable - image_base : 0;
    std::printf(
        "  %-5s  %7d / %-7d  unused=%-7d  reserved=%-7d  ratio=%5.1f%%  "
        "vtable=0x%llX (rva 0x%llX)\n",
        name, pool.current, pool.max, pool.unused(), pool.reserved(),
        pool.ratio() * 100.0, static_cast<unsigned long long>(pool.vtable),
        static_cast<unsigned long long>(vtable_rva));
}

void print_life(const poe::Process& proc,
                const poe::LifeSnapshot& snap,
                bool raw) {
    const auto vtable_rva =
        snap.vtable >= proc.image_base() ? snap.vtable - proc.image_base() : 0;
    std::printf("Life @ 0x%llX\n",
                static_cast<unsigned long long>(snap.address));
    std::printf("  vtable              0x%llX  (rva 0x%llX)%s\n",
                static_cast<unsigned long long>(snap.vtable),
                static_cast<unsigned long long>(vtable_rva),
                proc.pointer_in_image(snap.vtable) ? "" : "  NOT in image");
    print_pool("Life", snap.life, proc.image_base());
    print_pool("Mana", snap.mana, proc.image_base());
    print_pool("ES", snap.es, proc.image_base());
    std::printf("  dead=%s\n", snap.life.current < 1 ? "yes" : "no");

    if (raw) {
        std::vector<std::uint8_t> bytes(poe::off::kLifeScanBytes);
        if (proc.read(snap.address, bytes.data(), bytes.size())) {
            std::printf("  raw +0x000..+0x27F:\n");
            for (std::size_t i = 0; i < bytes.size(); i += 16) {
                std::printf("    +%03zX  ", i);
                for (std::size_t j = 0; j < 16 && i + j < bytes.size(); ++j) {
                    std::printf("%02X ", bytes[i + j]);
                }
                std::printf("\n");
            }
        }
    }
}

void print_player(const poe::Process& proc,
                  const poe::PlayerSnapshot& snap,
                  bool raw) {
    std::printf("Player @ 0x%llX  (local)\n",
                static_cast<unsigned long long>(snap.address));
    std::wcout << L"  name                 "
               << (snap.name.empty() ? L"<none>" : snap.name) << L"\n";
    std::printf("  InGameState         0x%llX\n",
                static_cast<unsigned long long>(snap.ingame_state));
    std::printf("  TheGame             0x%llX\n",
                static_cast<unsigned long long>(snap.the_game));
    std::printf("  EscapeMenu          0x%llX%s\n",
                static_cast<unsigned long long>(snap.escape_menu),
                poe::escape_menu_on_stack(proc, snap) ? "  (stack top)" : "");
    std::printf("  session             0x%llX\n",
                static_cast<unsigned long long>(snap.session));
    std::printf("  handle              0x%llX\n",
                static_cast<unsigned long long>(snap.handle.address));
    std::printf("  game object         0x%llX\n",
                static_cast<unsigned long long>(snap.handle.game_object));
    if (snap.life) {
        std::printf("\n");
        print_life(proc, *snap.life, raw);
    } else {
        std::printf("  life                <unreadable>\n");
    }
}

void print_flasks(const poe::Process& proc,
                  const poe::FlaskBarSnapshot& snap,
                  bool raw) {
    std::printf(
        "Flasks  source=%s  inventories=0x%llX  inventory=0x%llX  "
        "tree=0x%llX\n",
        snap.source ? snap.source : "?",
        static_cast<unsigned long long>(snap.inventories),
        static_cast<unsigned long long>(snap.inventory),
        static_cast<unsigned long long>(snap.item_tree));
    for (const auto& slot : snap.slots) {
        if (!slot.occupied) {
            std::printf("  [%d] empty\n", slot.index + 1);
            continue;
        }
        const char* kind = slot.tincture ? "tincture" : "flask";
        const char* name = slot.name.empty() ? kind : slot.name.c_str();
        std::printf("  [%d] %s  charges %d/%d  per_use=%d  uses=%d\n",
                    slot.index + 1, name, slot.current, slot.max, slot.per_use,
                    slot.uses);
        std::printf("       item=0x%llX  flask=0x%llX  id=%d  effect=%.1fs\n",
                    static_cast<unsigned long long>(slot.item),
                    static_cast<unsigned long long>(slot.flask), slot.entity_id,
                    slot.effect_remaining);
    }
    if (raw && snap.inventory != 0) {
        std::vector<std::uint8_t> bytes(0x1C0);
        if (proc.read(snap.inventory, bytes.data(), bytes.size())) {
            std::printf("  inventory raw +0x000..+0x1BF:\n");
            for (std::size_t i = 0; i < bytes.size(); i += 16) {
                std::printf("    +%03zX  ", i);
                for (std::size_t j = 0; j < 16 && i + j < bytes.size(); ++j) {
                    std::printf("%02X ", bytes[i + j]);
                }
                std::printf("\n");
            }
        }
    }
}

void print_buffs(const poe::Process& proc,
                 const poe::BuffsSnapshot& snap,
                 bool raw) {
    std::printf("Buffs @ 0x%llX  count=%zu\n",
                static_cast<unsigned long long>(snap.address),
                snap.buffs.size());
    for (std::size_t i = 0; i < snap.buffs.size(); ++i) {
        const auto& b = snap.buffs[i];
        const char* name = b.name.empty() ? "<unnamed>" : b.name.c_str();
        std::printf("  [%zu] %s", i, name);
        if (b.charges > 1) {
            std::printf("  x%u", b.charges);
        }
        if (b.timed()) {
            std::printf("  %.1f/%.1fs", b.timer, b.max_time);
        } else if (b.max_time > 0.05f) {
            std::printf("  max=%.1fs", b.max_time);
        }
        if (b.hidden) {
            std::printf("  hidden");
        }
        if (b.invisible) {
            std::printf("  invisible");
        }
        std::printf("\n");
        std::printf("       buff=0x%llX  def=0x%llX  source=%d  flags=0x%02X",
                    static_cast<unsigned long long>(b.address),
                    static_cast<unsigned long long>(b.definition), b.source_id,
                    b.flags);
        if (!b.magnitudes.empty()) {
            std::printf("  mag=");
            for (std::size_t m = 0; m < b.magnitudes.size(); ++m) {
                if (m != 0) {
                    std::printf(",");
                }
                std::printf("%d", b.magnitudes[m]);
            }
        }
        std::printf("\n");
    }
    if (raw && snap.address != 0) {
        std::vector<std::uint8_t> bytes(poe::off::kBuffsScanBytes);
        if (proc.read(snap.address, bytes.data(), bytes.size())) {
            std::printf("  component raw +0x000..+0x17F:\n");
            for (std::size_t i = 0; i < bytes.size(); i += 16) {
                std::printf("    +%03zX  ", i);
                for (std::size_t j = 0; j < 16 && i + j < bytes.size(); ++j) {
                    std::printf("%02X ", bytes[i + j]);
                }
                std::printf("\n");
            }
        }
    }
}

bool attach(poe::Process& proc, std::uint32_t pid, const std::wstring& exe) {
    if (pid != 0) {
        if (!proc.attach_by_pid(pid)) {
            std::cerr << "Failed to open PID " << pid
                      << " for read-only access (PROCESS_VM_READ).\n";
            return false;
        }
    } else if (!proc.attach_by_name(exe)) {
        if (exe != L"PathOfExile.exe" &&
            !proc.attach_by_name(L"PathOfExile.exe")) {
            std::cerr
                << "Process not found. Start the game yourself, then retry.\n";
            return false;
        }
    }

    std::wcout << L"Attached (read-only) to " << proc.exe_name() << L" pid="
               << proc.pid() << L" image=0x" << std::hex << proc.image_base()
               << std::dec << L" size=0x" << std::hex << proc.image_size()
               << std::dec << L"\n";
    return true;
}

int cmd_statics(const poe::Process& proc) {
    int rc = 0;
    const auto life_name =
        proc.read_ascii(proc.rva_to_va(poe::off::kLifeTypeNameRva), 16);
    std::printf("Life type name  RVA 0x%llX -> \"%s\"  %s\n",
                static_cast<unsigned long long>(poe::off::kLifeTypeNameRva),
                life_name ? life_name->c_str() : "<unreadable>",
                (life_name && *life_name == "Life") ? "MATCH" : "MISMATCH");
    if (!life_name || *life_name != "Life") {
        rc = 1;
    }

    const auto player_wide =
        proc.read_utf16(proc.rva_to_va(poe::off::kPlayerTypeNameRva), 16);
    const auto player_ascii =
        proc.read_ascii(proc.rva_to_va(poe::off::kPlayerTypeNameRva), 16);
    const bool player_ok = (player_wide && *player_wide == L"Player") ||
                           (player_ascii && *player_ascii == "Player");
    std::printf("Player type name RVA 0x%llX  %s\n",
                static_cast<unsigned long long>(poe::off::kPlayerTypeNameRva),
                player_ok ? "MATCH" : "MISMATCH");
    if (!player_ok) {
        rc = 1;
    }

    const auto first_ptr = proc.read<std::uintptr_t>(
        proc.rva_to_va(poe::off::kComponentTypeNamesRva));
    if (!first_ptr) {
        std::printf("Component type name table unreadable.\n");
        rc = 1;
    } else {
        const auto first = proc.read_utf16(*first_ptr, 32);
        const bool ok = first && *first == L"Cart";
        std::wcout << L"Component table[0] -> "
                   << (first ? *first : L"<unreadable>")
                   << (ok ? L"  MATCH\n" : L"  (expected Cart)\n");
        if (!ok) {
            rc = 1;
        }
    }

    const auto ctor_hits = poe::scan_life_ctor(proc);
    std::printf("ConstructLifeComponent AOB: %zu hit(s)%s\n", ctor_hits.size(),
                ctor_hits.empty() ? "  MISMATCH" : "");
    if (ctor_hits.empty()) {
        rc = 1;
    }

    const auto session_hits = poe::scan_session_holder(proc);
    std::printf("Session-holder AOB:       %zu hit(s)%s\n", session_hits.size(),
                session_hits.size() == 1 ? "" : "  MISMATCH");
    if (session_hits.size() != 1) {
        rc = 1;
    }

    const struct {
        const char* name;
        std::uint64_t rva;
        const char* expected;
    } ascii_names[] = {
        {"Inventories", poe::off::kInventoriesTypeNameRva, "Inventories"},
        {"Buffs", poe::off::kBuffsTypeNameRva, "Buffs"},
        {"Flask", poe::off::kFlaskTypeNameRva, "Flask"},
        {"Charges", poe::off::kChargesTypeNameRva, "Charges"},
        {"Tincture", poe::off::kTinctureTypeNameRva, "Tincture"},
        {"Mods", poe::off::kModsTypeNameRva, "Mods"},
        {"Base", poe::off::kBaseTypeNameRva, "Base"},
        {"Monster", poe::off::kMonsterTypeNameRva, "Monster"},
        {"Render", poe::off::kRenderTypeNameRva, "Render"},
        {"PetAi", poe::off::kPetAiTypeNameRva, "PetAi"},
    };
    for (const auto& n : ascii_names) {
        const auto text = proc.read_ascii(proc.rva_to_va(n.rva), 16);
        const bool ok = text && *text == n.expected;
        std::printf("%-12s type name RVA 0x%llX -> \"%s\"  %s\n", n.name,
                    static_cast<unsigned long long>(n.rva),
                    text ? text->c_str() : "<unreadable>",
                    ok ? "MATCH" : "MISMATCH");
        if (!ok) {
            rc = 1;
        }
    }
    return rc;
}

int cmd_player(const poe::Process& proc, bool raw) {
    const auto snap = poe::find_local_player(proc);
    if (!snap) {
        std::cerr << "No local player. Are you in an instance?\n";
        return 1;
    }
    print_player(proc, *snap, raw);
    {
        poe::ActivityTracker tracker;
        const auto t0 = std::chrono::steady_clock::now();
        tracker.update(proc, snap->handle, snap->session, t0);
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        const auto act = tracker.update(proc, snap->handle, snap->session,
                                        std::chrono::steady_clock::now());
        std::printf("  activity            %s  %s  %d nearby hostiles  "
                    "awake=%d walked=%d handles=%d nearby=%d monsters=%d\n",
                    act.valid ? "ok" : "unreadable",
                    act.moving ? "moving" : "standing", act.enemy_count,
                    act.awake_count, act.walked_count, act.handle_count,
                    act.nearby_count, act.monster_count);
        std::printf("                      pos=%.1f,%.1f  grid=%d,%d  "
                    "alliance=0x%X  min_dist_sq=%d\n",
                    act.x, act.y, act.grid_x, act.grid_y, act.alliance,
                    act.min_dist_sq);
    }
    if (const auto flasks =
            poe::read_flask_bar(proc, snap->handle, snap->session)) {
        auto bar = *flasks;
        if (const auto buffs = poe::read_buffs(proc, snap->handle)) {
            poe::apply_flask_effects(bar, *buffs);
        }
        std::printf("\n");
        print_flasks(proc, bar, raw);
    } else {
        std::printf("  flasks              <unreadable>\n");
    }
    if (const auto buffs = poe::read_buffs(proc, snap->handle)) {
        std::printf("\n");
        print_buffs(proc, *buffs, raw);
    } else {
        std::printf("  buffs               <unreadable>\n");
    }
    return 0;
}

int cmd_flasks(const poe::Process& proc, bool raw) {
    const auto player = poe::find_local_player(proc);
    if (!player) {
        std::cerr << "No local player. Are you in an instance?\n";
        return 1;
    }
    auto snap = poe::read_flask_bar(proc, player->handle, player->session);
    if (!snap) {
        std::cerr << "Could not read the flask bar.\n";
        return 1;
    }
    if (const auto buffs = poe::read_buffs(proc, player->handle)) {
        poe::apply_flask_effects(*snap, *buffs);
    }
    print_flasks(proc, *snap, raw);
    if (raw && player->session != 0) {
        const auto cache = player->session + poe::off::kSessionInventoryCache;
        const auto begin =
            proc.read<std::uintptr_t>(cache + poe::off::kSessionInvMapBegin);
        const auto end =
            proc.read<std::uintptr_t>(cache + poe::off::kSessionInvMapEnd);
        std::printf("  session=0x%llX  cache=0x%llX\n",
                    static_cast<unsigned long long>(player->session),
                    static_cast<unsigned long long>(cache));
        if (begin && end && *end >= *begin) {
            const auto bytes = *end - *begin;
            const auto count = poe::off::kSessionInvMapStride
                                   ? bytes / poe::off::kSessionInvMapStride
                                   : 0;
            std::printf(
                "  session inv map begin=0x%llX end=0x%llX count=%llu\n",
                static_cast<unsigned long long>(*begin),
                static_cast<unsigned long long>(*end),
                static_cast<unsigned long long>(count));
            const auto n = count > 32 ? 32 : count;
            for (std::uint64_t i = 0; i < n; ++i) {
                const auto entry = *begin + i * poe::off::kSessionInvMapStride;
                const auto key = proc.read<std::uint32_t>(
                    entry + poe::off::kSessionInvMapKey);
                const auto inv = proc.read<std::uintptr_t>(
                    entry + poe::off::kSessionInvMapPtr);
                std::int32_t type = -1;
                if (inv && *inv != 0) {
                    if (const auto t = proc.read<std::int32_t>(
                            *inv + poe::off::kInventoryTypeId)) {
                        type = *t;
                    }
                }
                std::printf("    [%llu] key=%u inv=0x%llX type=%d\n",
                            static_cast<unsigned long long>(i), key ? *key : 0u,
                            static_cast<unsigned long long>(inv ? *inv : 0),
                            type);
            }
        } else {
            std::printf("  session inv map unreadable\n");
        }
    }
    return 0;
}

int cmd_buffs(const poe::Process& proc, bool raw) {
    const auto player = poe::find_local_player(proc);
    if (!player) {
        std::cerr << "No local player. Are you in an instance?\n";
        return 1;
    }
    const auto snap = poe::read_buffs(proc, player->handle);
    if (!snap) {
        std::cerr << "Could not read Buffs.\n";
        return 1;
    }
    print_buffs(proc, *snap, raw);
    return 0;
}

int cmd_scan(const poe::Process& proc, std::int32_t min_life, bool raw) {
    const auto hits = poe::scan_life_components(proc, min_life);
    std::printf("Found %zu Life object(s) with max life >= %d\n\n", hits.size(),
                min_life);
    for (std::size_t i = 0; i < hits.size(); ++i) {
        std::printf("#%zu  ", i);
        print_life(proc, hits[i], raw);
        std::printf("\n");
    }
    return 0;
}

int cmd_life(const poe::Process& proc, std::uintptr_t addr, bool raw) {
    const auto snap = poe::read_life(proc, addr);
    if (!snap) {
        std::cerr << "Could not read a Life object at that address.\n";
        return 1;
    }
    print_life(proc, *snap, raw);
    return 0;
}

int cmd_watch(const poe::Process& proc, std::uintptr_t addr, int ms, bool raw) {
    if (ms < 50) {
        ms = 50;
    }
    std::cout << "Watching 0x" << std::hex << addr << std::dec << " every "
              << ms << " ms. Ctrl+C to stop.\n";
    for (;;) {
        const auto snap = poe::read_life(proc, addr);
        if (!snap) {
            std::cerr << "Read failed.\n";
            return 1;
        }
        std::printf("\n");
        print_life(proc, *snap, raw);
        std::this_thread::sleep_for(std::chrono::milliseconds(ms));
    }
}

int cmd_inventories(const poe::Process& proc, std::uintptr_t addr) {
    const auto snap = poe::read_inventories(proc, addr);
    if (!snap) {
        std::cerr
            << "Could not read an Inventories slot array at that address.\n";
        return 1;
    }
    std::printf("Inventories @ 0x%llX  slots [%zu]\n",
                static_cast<unsigned long long>(snap->address),
                snap->slots.size());
    for (std::size_t i = 0; i < snap->slots.size(); ++i) {
        const auto& s = snap->slots[i];
        std::printf(
            "  [%02zu] type=%3u  payload_tag=%d  slot=0x%llX  inv=0x%llX  "
            "inner=0x%llX\n",
            i, s.type_id, s.payload_tag,
            static_cast<unsigned long long>(s.address),
            static_cast<unsigned long long>(s.inventory),
            static_cast<unsigned long long>(s.inner));
    }
    return 0;
}

}  // namespace

std::wstring widen(std::string_view s) {
    return std::wstring(s.begin(), s.end());
}

int main(int argc, char** argv) {
    std::uint32_t pid = 0;
    std::wstring exe = L"PathOfExileSteam.exe";
    std::int32_t min_life = 1;
    int watch_ms = 500;
    bool raw = false;
    std::vector<std::string> rest;

    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        const auto need = [&](const char* flag) -> const char* {
            if (i + 1 >= argc) {
                std::cerr << "Missing value for " << flag << "\n";
                return nullptr;
            }
            return argv[++i];
        };
        if (a == "--pid") {
            const auto* v = need("--pid");
            if (!v) {
                return 2;
            }
            pid = static_cast<std::uint32_t>(std::atoi(v));
        } else if (a == "--exe") {
            const auto* v = need("--exe");
            if (!v) {
                return 2;
            }
            exe = widen(v);
        } else if (a == "--min-life") {
            const auto* v = need("--min-life");
            if (!v) {
                return 2;
            }
            min_life = std::atoi(v);
        } else if (a == "--ms") {
            const auto* v = need("--ms");
            if (!v) {
                return 2;
            }
            watch_ms = std::atoi(v);
        } else if (a == "--raw") {
            raw = true;
        } else if (a == "--help" || a == "-h") {
            print_usage();
            return 0;
        } else {
            rest.push_back(a);
        }
    }

    if (rest.empty()) {
        print_usage();
        return 2;
    }

    poe::Process proc;
    if (!attach(proc, pid, exe)) {
        return 1;
    }

    const std::string cmd = rest[0];
    if (cmd == "statics") {
        return cmd_statics(proc);
    }
    if (cmd == "player") {
        return cmd_player(proc, raw);
    }
    if (cmd == "flasks") {
        return cmd_flasks(proc, raw);
    }
    if (cmd == "buffs") {
        return cmd_buffs(proc, raw);
    }
    if (cmd == "scan") {
        return cmd_scan(proc, min_life, raw);
    }
    if (cmd == "life" || cmd == "watch" || cmd == "inventories") {
        if (rest.size() < 2) {
            std::cerr << "This command needs a hex address.\n";
            return 2;
        }
        const auto addr = parse_addr(rest[1]);
        if (addr == 0) {
            std::cerr << "Invalid address.\n";
            return 2;
        }
        if (cmd == "life") {
            return cmd_life(proc, addr, raw);
        }
        if (cmd == "watch") {
            return cmd_watch(proc, addr, watch_ms, raw);
        }
        return cmd_inventories(proc, addr);
    }

    std::cerr << "Unknown command: " << cmd << "\n";
    print_usage();
    return 2;
}
