#include "poe/game.hpp"

#include <algorithm>
#include <cstdint>
#include <cstring>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

namespace poe {
namespace {

#if defined(_MSC_VER)
bool safe_copy(const void* src, void* dst, std::size_t bytes) {
    __try {
        std::memcpy(dst, src, bytes);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
#else
bool safe_copy(const void* src, void* dst, std::size_t bytes) {
    std::memcpy(dst, src, bytes);
    return true;
}
#endif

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

}  // namespace

bool Game::init() {
    image_base_ = 0;
    image_size_ = 0;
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
    return image_base_ != 0 && image_size_ != 0;
}

bool Game::read(std::uintptr_t address, void* dst, std::size_t bytes) const {
    if (image_base_ == 0 || dst == nullptr || bytes == 0) {
        return false;
    }
    return safe_copy(reinterpret_cast<const void*>(address), dst, bytes);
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

bool Game::pointer_in_image(std::uintptr_t p) const {
    return p >= image_base_ && p < image_base_ + image_size_;
}

std::vector<MemoryRegion> Game::executable_image_regions() const {
    std::vector<MemoryRegion> regions;
    if (image_base_ == 0) {
        return regions;
    }
    MEMORY_BASIC_INFORMATION mbi{};
    std::uintptr_t addr = 0;
    while (VirtualQuery(reinterpret_cast<LPCVOID>(addr), &mbi, sizeof(mbi)) ==
           sizeof(mbi)) {
        const auto region_size = static_cast<std::size_t>(mbi.RegionSize);
        if (region_executable(mbi) && mbi.Type == MEM_IMAGE &&
            region_size > 0) {
            const auto base = reinterpret_cast<std::uintptr_t>(mbi.BaseAddress);
            if (base >= image_base_ && base < image_base_ + image_size_) {
                regions.push_back({base, region_size});
            }
        }
        const auto next = addr + region_size;
        if (next <= addr) {
            break;
        }
        addr = next;
    }
    return regions;
}

std::vector<std::uintptr_t> Game::find_pattern(
    const BytePattern& pattern,
    const std::vector<MemoryRegion>& regions,
    std::size_t alignment) const {
    std::vector<std::uintptr_t> hits;
    if (pattern.empty()) {
        return hits;
    }

    constexpr std::size_t kChunk = 2 * 1024 * 1024;
    std::vector<std::uint8_t> chunk;
    const auto overlap = pattern.size() > 1 ? pattern.size() - 1 : 0;

    for (const auto& region : regions) {
        if (region.size < pattern.size()) {
            continue;
        }
        std::size_t region_off = 0;
        while (region_off + pattern.size() <= region.size) {
            const std::size_t remaining = region.size - region_off;
            const std::size_t take = (std::min)(kChunk, remaining);
            chunk.resize(take);
            if (!read(region.start + region_off, chunk.data(), take)) {
                region_off += take;
                continue;
            }
            for (const auto pos : pattern.find_all(chunk, 1)) {
                const auto addr = region.start + region_off + pos;
                if (alignment > 1 && (addr % alignment) != 0) {
                    continue;
                }
                hits.push_back(addr);
            }
            if (take >= remaining) {
                break;
            }
            region_off += take - overlap;
        }
    }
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
