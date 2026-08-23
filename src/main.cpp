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
    std::cout
        << "poe-memdump — read-only Path of Exile process inspector\n"
        << "Uses PROCESS_VM_READ only. Does not write memory or inject code.\n\n"
        << "Usage:\n"
        << "  poe-memdump [opts] player\n"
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
        << "  --raw         Hex-dump the Life object (life/watch/player)\n";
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

void print_pool(const char* name, const poe::VitalPool& pool, std::uintptr_t image_base) {
    const auto vtable_rva = pool.vtable >= image_base ? pool.vtable - image_base : 0;
    std::printf("  %-5s  %7d / %-7d  ratio=%5.1f%%  vtable=0x%llX (rva 0x%llX)\n", name, pool.current,
                pool.max, pool.ratio() * 100.0, static_cast<unsigned long long>(pool.vtable),
                static_cast<unsigned long long>(vtable_rva));
}

void print_life(const poe::Process& proc, const poe::LifeSnapshot& snap, bool raw) {
    const auto vtable_rva = snap.vtable >= proc.image_base() ? snap.vtable - proc.image_base() : 0;
    std::printf("Life @ 0x%llX\n", static_cast<unsigned long long>(snap.address));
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

void print_player(const poe::Process& proc, const poe::PlayerSnapshot& snap, bool raw) {
    std::printf("Player @ 0x%llX  (local)\n", static_cast<unsigned long long>(snap.address));
    std::wcout << L"  name                 " << (snap.name.empty() ? L"<none>" : snap.name) << L"\n";
    std::printf("  InGameState         0x%llX\n", static_cast<unsigned long long>(snap.ingame_state));
    std::printf("  session             0x%llX\n", static_cast<unsigned long long>(snap.session));
    std::printf("  handle              0x%llX\n", static_cast<unsigned long long>(snap.handle.address));
    std::printf("  game object         0x%llX\n",
                static_cast<unsigned long long>(snap.handle.game_object));
    if (snap.life) {
        std::printf("\n");
        print_life(proc, *snap.life, raw);
    } else {
        std::printf("  life                <unreadable>\n");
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
        if (exe != L"PathOfExile.exe" && !proc.attach_by_name(L"PathOfExile.exe")) {
            std::cerr << "Process not found. Start the game yourself, then retry.\n";
            return false;
        }
    }

    std::wcout << L"Attached (read-only) to " << proc.exe_name() << L" pid=" << proc.pid()
               << L" image=0x" << std::hex << proc.image_base() << std::dec << L" size=0x"
               << std::hex << proc.image_size() << std::dec << L"\n";
    return true;
}

int cmd_statics(const poe::Process& proc) {
    int rc = 0;
    const auto life_name = proc.read_ascii(proc.rva_to_va(poe::off::kLifeTypeNameRva), 16);
    std::printf("Life type name  RVA 0x%llX -> \"%s\"  %s\n",
                static_cast<unsigned long long>(poe::off::kLifeTypeNameRva),
                life_name ? life_name->c_str() : "<unreadable>",
                (life_name && *life_name == "Life") ? "MATCH" : "MISMATCH");
    if (!life_name || *life_name != "Life") {
        rc = 1;
    }

    const auto player_wide = proc.read_utf16(proc.rva_to_va(poe::off::kPlayerTypeNameRva), 16);
    const auto player_ascii = proc.read_ascii(proc.rva_to_va(poe::off::kPlayerTypeNameRva), 16);
    const bool player_ok =
        (player_wide && *player_wide == L"Player") || (player_ascii && *player_ascii == "Player");
    std::printf("Player type name RVA 0x%llX  %s\n",
                static_cast<unsigned long long>(poe::off::kPlayerTypeNameRva),
                player_ok ? "MATCH" : "MISMATCH");
    if (!player_ok) {
        rc = 1;
    }

    const auto first_ptr = proc.read<std::uintptr_t>(proc.rva_to_va(poe::off::kComponentTypeNamesRva));
    if (!first_ptr) {
        std::printf("Component type name table unreadable.\n");
        rc = 1;
    } else {
        const auto first = proc.read_utf16(*first_ptr, 32);
        const bool ok = first && *first == L"Cart";
        std::wcout << L"Component table[0] -> " << (first ? *first : L"<unreadable>")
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
    return rc;
}

int cmd_player(const poe::Process& proc, bool raw) {
    const auto snap = poe::find_local_player(proc);
    if (!snap) {
        std::cerr << "No local player. Are you in an instance?\n";
        return 1;
    }
    print_player(proc, *snap, raw);
    return 0;
}

int cmd_scan(const poe::Process& proc, std::int32_t min_life, bool raw) {
    const auto hits = poe::scan_life_components(proc, min_life);
    std::printf("Found %zu Life object(s) with max life >= %d\n\n", hits.size(), min_life);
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
    std::cout << "Watching 0x" << std::hex << addr << std::dec << " every " << ms
              << " ms. Ctrl+C to stop.\n";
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
        std::cerr << "Could not read an Inventories slot array at that address.\n";
        return 1;
    }
    std::printf("Inventories @ 0x%llX  slots [%zu]\n", static_cast<unsigned long long>(snap->address),
                snap->slots.size());
    for (std::size_t i = 0; i < snap->slots.size(); ++i) {
        const auto& s = snap->slots[i];
        std::printf("  [%02zu] type=%3u  payload_tag=%d  slot=0x%llX\n", i, s.type_id, s.payload_tag,
                    static_cast<unsigned long long>(s.address));
    }
    return 0;
}

} // namespace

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
