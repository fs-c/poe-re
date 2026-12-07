#include "game/game.hpp"
#include "base/event_log.hpp"
#include "game/pattern.hpp"
#include "host/crash.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <span>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

namespace poe {
namespace {

// Called through a pointer the compiler cannot see through: clang keeps a
// __try only around calls that may raise, and drops it (and inlines the copy
// unguarded) around a memcpy it knows.
void* (*volatile g_copy)(void*, const void*, std::size_t) = std::memcpy;

bool safe_copy_seh(const void* src, void* dst, std::size_t bytes) {
    __try {
        g_copy(dst, src, bytes);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool safe_copy(const void* src, void* dst, std::size_t bytes) {
    crash_probe_enter();
    const bool ok = safe_copy_seh(src, dst, bytes);
    crash_probe_leave();
    return ok;
}

bool region_executable(const MEMORY_BASIC_INFORMATION& mbi) {
    if (mbi.State != MEM_COMMIT) {
        return false;
    }
    const DWORD prot = mbi.Protect;
    if ((prot & PAGE_GUARD) != 0 || (prot & PAGE_NOACCESS) != 0) {
        return false;
    }
    return (prot & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE |
                    PAGE_EXECUTE_WRITECOPY)) != 0;
}

struct InPlaceScan {
    const BytePattern* pattern;
    const std::uint8_t* data;
    std::size_t size;
    std::vector<std::size_t>* hits;
};

void in_place_scan_run(InPlaceScan* job) {
    *job->hits = job->pattern->find_all(
        std::span<const std::uint8_t>(job->data, job->size));
}

int in_place_scan_seh(InPlaceScan* job) {
    __try {
        in_place_scan_run(job);
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

bool printable_ascii(std::string_view s) {
    if (s.empty()) {
        return false;
    }
    for (unsigned char ch : s) {
        if (ch < 32 || ch > 126) {
            return false;
        }
    }
    return true;
}

}  // namespace

std::string utf8_from_wide(std::wstring_view wide) {
    if (wide.empty()) {
        return {};
    }
    const int bytes = WideCharToMultiByte(CP_UTF8, 0, wide.data(),
                                          static_cast<int>(wide.size()),
                                          nullptr, 0, nullptr, nullptr);
    if (bytes <= 0) {
        return {};
    }
    std::string out(static_cast<std::size_t>(bytes), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()),
                        out.data(), bytes, nullptr, nullptr);
    return out;
}

void Game::collect_exec_regions() {
    exec_regions_.clear();
    if (image_base_ == 0 || image_size_ == 0) {
        return;
    }
    const auto image_end = image_base_ + image_size_;
    MEMORY_BASIC_INFORMATION mbi{};
    std::uintptr_t addr = image_base_;
    while (addr < image_end &&
           VirtualQuery(reinterpret_cast<LPCVOID>(addr), &mbi, sizeof(mbi)) ==
               sizeof(mbi)) {
        const auto region_size = static_cast<std::size_t>(mbi.RegionSize);
        if (region_size == 0) {
            break;
        }
        if (region_executable(mbi) && mbi.Type == MEM_IMAGE) {
            const auto base = reinterpret_cast<std::uintptr_t>(mbi.BaseAddress);
            const auto start = (std::max)(base, image_base_);
            const auto end = (std::min)(base + region_size, image_end);
            if (end > start) {
                exec_regions_.push_back({start, end - start});
            }
        }
        const auto next = addr + region_size;
        if (next <= addr) {
            break;
        }
        addr = next;
    }
}

bool Game::init() {
    image_base_ = 0;
    image_size_ = 0;
    exec_regions_.clear();
    const auto mod = GetModuleHandleW(nullptr);
    if (mod == nullptr) {
        return false;
    }
    const auto base = reinterpret_cast<std::uintptr_t>(mod);
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) {
        return false;
    }
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(
        base + static_cast<std::uintptr_t>(dos->e_lfanew));
    if (nt->Signature != IMAGE_NT_SIGNATURE) {
        return false;
    }
    image_base_ = base;
    image_size_ = nt->OptionalHeader.SizeOfImage;
    collect_exec_regions();
    std::size_t exec_bytes = 0;
    for (const auto& r : exec_regions_) {
        exec_bytes += r.size;
    }
    auto e = events().event("scan");
    e.add("what", "image").hex("base", image_base_).add("size", std::uint64_t{image_size_});
    e.add("exec_regions", std::uint64_t{exec_regions_.size()});
    e.add("exec_bytes", std::uint64_t{exec_bytes});
    events().write(std::move(e));
    return image_base_ != 0 && image_size_ != 0;
}

bool Game::read(std::uintptr_t address, void* dst, std::size_t bytes) const {
    if (image_base_ == 0 || dst == nullptr || bytes == 0) {
        return false;
    }
    return safe_copy(reinterpret_cast<const void*>(address), dst, bytes);
}

bool Game::write(std::uintptr_t address, const void* src,
                 std::size_t bytes) const {
    if (image_base_ == 0 || src == nullptr || bytes == 0 || address == 0) {
        return false;
    }
    return safe_copy(src, reinterpret_cast<void*>(address), bytes);
}

std::optional<std::string> Game::read_ascii(std::uintptr_t address,
                                            std::size_t max_len) const {
    if (address == 0 || max_len == 0) {
        return std::nullopt;
    }
    std::string out;
    out.reserve(max_len);
    char chunk[16];
    while (out.size() < max_len) {
        auto want = (std::min)(sizeof(chunk), max_len - out.size());
        while (want > 0 && !read(address + out.size(), chunk, want)) {
            want /= 2;
        }
        if (want == 0) {
            return out.empty() ? std::nullopt : std::optional{out};
        }
        for (std::size_t i = 0; i < want; ++i) {
            if (chunk[i] == '\0') {
                return out;
            }
            out.push_back(chunk[i]);
        }
    }
    return out;
}

std::optional<std::wstring> Game::read_utf16(std::uintptr_t address,
                                             std::size_t max_chars) const {
    if (address == 0 || max_chars == 0) {
        return std::nullopt;
    }
    std::wstring out;
    out.reserve(max_chars);
    wchar_t chunk[16];
    while (out.size() < max_chars) {
        auto want = (std::min)(std::size_t{16}, max_chars - out.size());
        while (want > 0 && !read(address + out.size() * sizeof(wchar_t), chunk,
                                 want * sizeof(wchar_t))) {
            want /= 2;
        }
        if (want == 0) {
            return out.empty() ? std::nullopt : std::optional{out};
        }
        for (std::size_t i = 0; i < want; ++i) {
            if (chunk[i] == L'\0') {
                return out;
            }
            out.push_back(chunk[i]);
        }
    }
    return out;
}

std::string Game::read_dat_string(std::uintptr_t address,
                                  std::size_t max_chars) const {
    const auto b0 = read<std::uint8_t>(address);
    const auto b1 = read<std::uint8_t>(address + 1);
    if (!b0 || *b0 == 0) {
        return {};
    }
    if (b1 && *b1 == 0) {
        const auto wide = read_utf16(address, max_chars);
        if (!wide || wide->empty()) {
            return {};
        }
        for (wchar_t ch : *wide) {
            if (ch < 32 && ch != 9) {
                return {};
            }
        }
        return utf8_from_wide(*wide);
    }
    const auto ascii = read_ascii(address, max_chars);
    if (!ascii || !printable_ascii(*ascii)) {
        return {};
    }
    return *ascii;
}

bool Game::pointer_in_image(std::uintptr_t p) const {
    return p >= image_base_ && p < image_base_ + image_size_;
}

std::optional<std::uintptr_t> Game::find_unique_code(std::string_view aob,
                                                     const char* tag) const {
    const auto hits = find_code(aob, tag);
    if (hits.size() != 1) {
        auto e = events().event("scan");
        e.add("what", "not_unique").add("tag", tag).add("hits", std::uint64_t{hits.size()});
        events().write(std::move(e));
        return std::nullopt;
    }
    return hits[0];
}

std::vector<std::uintptr_t> Game::find_code(std::string_view aob,
                                            const char* tag) const {
    const auto t0 = std::chrono::steady_clock::now();
    std::vector<std::uintptr_t> hits;
    const auto pattern = BytePattern::parse(aob);
    if (!pattern) {
        auto e = events().event("scan");
        e.add("what", "bad_aob").add("tag", tag);
        events().write(std::move(e));
        return hits;
    }

    std::size_t scanned = 0;
    std::size_t seh_fail = 0;
    for (const auto& region : exec_regions_) {
        if (region.size < pattern->size()) {
            continue;
        }
        scanned += region.size;
        std::vector<std::size_t> local;
        InPlaceScan job{&*pattern,
                        reinterpret_cast<const std::uint8_t*>(region.start),
                        region.size, &local};
        crash_probe_enter();
        const int scan_ok = in_place_scan_seh(&job);
        crash_probe_leave();
        if (scan_ok == 0) {
            ++seh_fail;
            auto e = events().event("scan");
            e.add("what", "region_faulted").add("tag", tag).hex("region", region.start);
            e.add("size", std::uint64_t{region.size});
            events().write(std::move(e));
            continue;
        }
        hits.reserve(hits.size() + local.size());
        for (const auto pos : local) {
            hits.push_back(region.start + pos);
        }
    }

    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now() - t0)
                        .count();
    auto e = events().event("scan");
    e.add("what", "aob").add("tag", tag).add("len", std::uint64_t{pattern->size()});
    e.add("regions", std::uint64_t{exec_regions_.size()}).add("scanned", std::uint64_t{scanned});
    e.add("hits", std::uint64_t{hits.size()}).add("faulted", std::uint64_t{seh_fail});
    e.add("ms", static_cast<std::int64_t>(ms));
    events().write(std::move(e));
    return hits;
}

std::optional<std::uintptr_t> Game::resolve_rip_rel32(
    std::uintptr_t insn,
    std::size_t disp_off,
    std::size_t insn_len) const {
    const auto disp = read<std::int32_t>(insn + disp_off);
    if (!disp) {
        return std::nullopt;
    }
    return static_cast<std::uintptr_t>(static_cast<std::intptr_t>(insn) +
                                       static_cast<std::intptr_t>(insn_len) +
                                       *disp);
}

}  // namespace poe
