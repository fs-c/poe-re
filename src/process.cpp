#include "poe/process.hpp"
#include "poe/offsets.hpp"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <tlhelp32.h>

namespace poe {
namespace {

constexpr DWORD kReadOnlyAccess = PROCESS_VM_READ | PROCESS_QUERY_INFORMATION;

std::wstring filename_of(const std::wstring& path) {
    const auto slash = path.find_last_of(L"\\/");
    if (slash == std::wstring::npos) {
        return path;
    }
    return path.substr(slash + 1);
}

#if defined(_MSC_VER)
bool copy_from_this_process(const void* src, void* dst, std::size_t bytes) {
    __try {
        std::memcpy(dst, src, bytes);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
#else
bool copy_from_this_process(const void* src, void* dst, std::size_t bytes) {
    std::memcpy(dst, src, bytes);
    return true;
}
#endif

} // namespace

Process::~Process() {
    close();
}

void Process::close() {
    if (handle_ != nullptr && !local_) {
        CloseHandle(handle_);
    }
    handle_ = nullptr;
    local_ = false;
    pid_ = 0;
    image_base_ = 0;
    image_size_ = 0;
    exe_name_.clear();
}

bool Process::attach_by_pid(std::uint32_t pid) {
    close();
    HANDLE handle = OpenProcess(kReadOnlyAccess, FALSE, pid);
    if (handle == nullptr) {
        return false;
    }
    return finish_attach(handle, pid);
}

bool Process::attach_self() {
    close();
    if (!finish_attach(GetCurrentProcess(), GetCurrentProcessId())) {
        return false;
    }
    local_ = true;
    return true;
}

bool Process::attach_by_name(std::wstring_view exe_name) {
    close();

    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) {
        return false;
    }

    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    bool found = false;
    std::uint32_t pid = 0;

    if (Process32FirstW(snap, &entry)) {
        do {
            if (_wcsicmp(entry.szExeFile, exe_name.data()) == 0) {
                pid = entry.th32ProcessID;
                found = true;
                break;
            }
        } while (Process32NextW(snap, &entry));
    }
    CloseHandle(snap);

    if (!found) {
        return false;
    }
    return attach_by_pid(pid);
}

bool Process::finish_attach(HANDLE handle, std::uint32_t pid) {
    handle_ = handle;
    pid_ = pid;
    if (!resolve_main_module()) {
        close();
        return false;
    }
    return true;
}

bool Process::resolve_main_module() {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, pid_);
    if (snap == INVALID_HANDLE_VALUE) {
        return false;
    }

    MODULEENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    bool ok = false;
    if (Module32FirstW(snap, &entry)) {
        image_base_ = reinterpret_cast<std::uintptr_t>(entry.modBaseAddr);
        image_size_ = entry.modBaseSize;
        exe_name_ = filename_of(entry.szModule);
        ok = image_base_ != 0 && image_size_ != 0;
    }
    CloseHandle(snap);
    return ok;
}

bool Process::read(std::uintptr_t address, void* dst, std::size_t bytes) const {
    if (handle_ == nullptr || dst == nullptr || bytes == 0) {
        return false;
    }
    if (local_) {
        return copy_from_this_process(reinterpret_cast<const void*>(address), dst, bytes);
    }
    SIZE_T got = 0;
    if (!ReadProcessMemory(handle_, reinterpret_cast<LPCVOID>(address), dst, bytes, &got)) {
        return false;
    }
    return got == bytes;
}

std::optional<std::string> Process::read_ascii(std::uintptr_t address, std::size_t max_len) const {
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

std::optional<std::wstring> Process::read_utf16(std::uintptr_t address, std::size_t max_chars) const {
    if (address == 0 || max_chars == 0) {
        return std::nullopt;
    }
    std::wstring out;
    out.reserve(max_chars);
    wchar_t chunk[16];
    while (out.size() < max_chars) {
        auto want = (std::min)(std::size_t{16}, max_chars - out.size());
        while (want > 0 &&
               !read(address + out.size() * sizeof(wchar_t), chunk, want * sizeof(wchar_t))) {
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

bool Process::pointer_in_image(std::uintptr_t p) const {
    return p >= image_base_ && p < image_base_ + image_size_;
}

std::optional<std::vector<std::uint8_t>> Process::read_module() const {
    if (image_base_ == 0 || image_size_ == 0) {
        return std::nullopt;
    }
    std::vector<std::uint8_t> bytes(image_size_);
    if (!read(image_base_, bytes.data(), bytes.size())) {
        return std::nullopt;
    }
    return bytes;
}

namespace {

bool region_readable(const MEMORY_BASIC_INFORMATION& mbi) {
    if (mbi.State != MEM_COMMIT) {
        return false;
    }
    const DWORD prot = mbi.Protect;
    if ((prot & PAGE_GUARD) != 0 || (prot & PAGE_NOACCESS) != 0) {
        return false;
    }
    return (prot & (PAGE_READONLY | PAGE_READWRITE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE |
                    PAGE_WRITECOPY | PAGE_EXECUTE_WRITECOPY)) != 0;
}

bool region_executable(const MEMORY_BASIC_INFORMATION& mbi) {
    if (mbi.State != MEM_COMMIT) {
        return false;
    }
    const DWORD prot = mbi.Protect;
    if ((prot & PAGE_GUARD) != 0 || (prot & PAGE_NOACCESS) != 0) {
        return false;
    }
    return (prot & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)) != 0;
}

template <typename Accept>
std::vector<MemoryRegion> walk_regions(HANDLE handle, Accept&& accept) {
    std::vector<MemoryRegion> regions;
    if (handle == nullptr) {
        return regions;
    }
    MEMORY_BASIC_INFORMATION mbi{};
    std::uintptr_t addr = 0;
    while (VirtualQueryEx(handle, reinterpret_cast<LPCVOID>(addr), &mbi, sizeof(mbi)) == sizeof(mbi)) {
        const auto region_size = static_cast<std::size_t>(mbi.RegionSize);
        if (accept(mbi) && region_size > 0) {
            regions.push_back({reinterpret_cast<std::uintptr_t>(mbi.BaseAddress), region_size});
        }
        const auto next = addr + region_size;
        if (next <= addr) {
            break;
        }
        addr = next;
    }
    return regions;
}

} // namespace

std::vector<MemoryRegion> Process::readable_data_regions() const {
    return walk_regions(handle_, [](const MEMORY_BASIC_INFORMATION& mbi) {
        if (!region_readable(mbi)) {
            return false;
        }
        return mbi.Type == MEM_PRIVATE || mbi.Type == MEM_MAPPED;
    });
}

std::vector<MemoryRegion> Process::readable_regions() const {
    return walk_regions(handle_, [](const MEMORY_BASIC_INFORMATION& mbi) { return region_readable(mbi); });
}

std::vector<MemoryRegion> Process::executable_image_regions() const {
    return walk_regions(handle_, [&](const MEMORY_BASIC_INFORMATION& mbi) {
        if (!region_executable(mbi) || mbi.Type != MEM_IMAGE) {
            return false;
        }
        const auto base = reinterpret_cast<std::uintptr_t>(mbi.BaseAddress);
        return base >= image_base_ && base < image_base_ + image_size_;
    });
}

std::vector<std::uintptr_t> Process::find_pattern(const BytePattern& pattern,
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
            // Alignment is on the absolute VA. Chunk-relative alignment breaks after
            // the first 2MB because the overlap (pattern.size()-1) shifts the phase.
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

std::optional<std::uintptr_t> Process::resolve_rip_rel32(std::uintptr_t insn, std::size_t disp_off,
                                                         std::size_t insn_len) const {
    const auto disp = read<std::int32_t>(insn + disp_off);
    if (!disp) {
        return std::nullopt;
    }
    return static_cast<std::uintptr_t>(static_cast<std::intptr_t>(insn) + static_cast<std::intptr_t>(insn_len) +
                                       *disp);
}

} // namespace poe
