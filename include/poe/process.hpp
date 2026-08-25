#pragma once

#include "poe/pattern.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

namespace poe {

struct MemoryRegion {
    std::uintptr_t start = 0;
    std::size_t size = 0;
};

class Process {
public:
    Process() = default;
    ~Process();

    Process(const Process&) = delete;
    Process& operator=(const Process&) = delete;

    // Read-only attach. Never requests PROCESS_VM_WRITE or VM_OPERATION.
    bool attach_by_name(std::wstring_view exe_name);
    bool attach_by_pid(std::uint32_t pid);
    // Current process: reads are direct copies, not ReadProcessMemory.
    bool attach_self();

    void close();

    [[nodiscard]] bool is_open() const { return handle_ != nullptr; }
    [[nodiscard]] bool in_process() const { return local_; }
    [[nodiscard]] std::uint32_t pid() const { return pid_; }
    [[nodiscard]] std::uintptr_t image_base() const { return image_base_; }
    [[nodiscard]] std::size_t image_size() const { return image_size_; }
    [[nodiscard]] const std::wstring& exe_name() const { return exe_name_; }

    [[nodiscard]] std::uintptr_t rva_to_va(std::uint64_t rva) const {
        return image_base_ + static_cast<std::uintptr_t>(rva);
    }

    bool read(std::uintptr_t address, void* dst, std::size_t bytes) const;

    template <typename T>
    std::optional<T> read(std::uintptr_t address) const {
        T value{};
        if (!read(address, &value, sizeof(T))) {
            return std::nullopt;
        }
        return value;
    }

    std::optional<std::string> read_ascii(std::uintptr_t address, std::size_t max_len) const;
    std::optional<std::wstring> read_utf16(std::uintptr_t address, std::size_t max_chars) const;

    [[nodiscard]] bool pointer_in_image(std::uintptr_t p) const;
    [[nodiscard]] std::optional<std::vector<std::uint8_t>> read_module() const;
    [[nodiscard]] std::vector<MemoryRegion> readable_data_regions() const;
    [[nodiscard]] std::vector<MemoryRegion> readable_regions() const;
    [[nodiscard]] std::vector<MemoryRegion> executable_image_regions() const;
    [[nodiscard]] std::vector<std::uintptr_t> find_pattern(const BytePattern& pattern,
                                                           const std::vector<MemoryRegion>& regions,
                                                           std::size_t alignment = 1) const;

    // `insn` is the start of an instruction whose signed 32-bit displacement is at
    // `disp_off`. Target = insn + insn_len + disp. Example: `cmp [rip+X], rbp`.
    [[nodiscard]] std::optional<std::uintptr_t> resolve_rip_rel32(std::uintptr_t insn, std::size_t disp_off,
                                                                 std::size_t insn_len) const;

private:
    bool finish_attach(HANDLE handle, std::uint32_t pid);
    bool resolve_main_module();

    HANDLE handle_ = nullptr;
    bool local_ = false;
    std::uint32_t pid_ = 0;
    std::uintptr_t image_base_ = 0;
    std::size_t image_size_ = 0;
    std::wstring exe_name_;
};

} // namespace poe
